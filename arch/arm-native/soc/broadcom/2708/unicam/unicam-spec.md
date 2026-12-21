# BCM2835/BCM2837 Unicam CSI-2 receiver: hardware specification (Pi 3 camera connector)

## Sources studied

- Repository: github.com/raspberrypi/linux, branch `rpi-6.12.y`, commit `ab4372076bb840600e522ae776887ae2bc488fa6` (2026-11-09).
  - `drivers/media/platform/bcm2835/bcm2835-unicam.c` and `vc4-regs-unicam.h`. This is the downstream driver, and it is the one that binds to the `brcm,bcm2835-unicam` compatible used by the Pi device trees. It is the primary source for this document.
  - `drivers/media/platform/broadcom/bcm2835-unicam.c` and `bcm2835-unicam-regs.h`. This is the mainline-style driver (compatible `brcm,bcm2835-unicam-upstream`). It has the same register map and almost the same sequence. Differences are noted.
  - Device trees: `arch/arm/boot/dts/broadcom/bcm283x.dtsi`, `bcm2835-rpi.dtsi`, `bcm2837.dtsi`, `bcm2710.dtsi`, `bcm270x.dtsi`, `bcm270x-rpi.dtsi`, `bcm2710-rpi-3-b.dts`, `bcm2710-rpi-3-b-plus.dts`, `bcm283x-rpi-csi1-2lane.dtsi`, `bcm2711.dtsi` (only to cross-check the IRQ number).
  - `include/dt-bindings/power/raspberrypi-power.h`, `drivers/pmdomain/bcm/raspberrypi-power.c`, `drivers/clk/bcm/clk-raspberrypi.c`, `drivers/clk/bcm/clk-bcm2835.c`, `include/soc/bcm2835/raspberrypi-firmware.h`.
- This document contains **no source code**. Everything below is prose, tables and register/value facts. Items marked **(inference)** are deductions, not statements read from the sources.

## 1. Instance, addresses, interrupt

The Pi 3 / 3B+ camera connector is wired to **Unicam instance 1 (CSI1)**. The board DT includes the 2-lane variant for CSI1, so `brcm,num-data-lanes = 2`. On other boards the CSI1 default is 4. CSI0 is not used on the Pi 3 Model B/B+.

| Item | CSI1 (camera connector) | CSI0 (for reference) |
|---|---|---|
| Unicam register block, VideoCore bus address | 0x7E801000, size 0x800 | 0x7E800000, size 0x800 |
| Same, ARM physical on BCM2837 | 0x3F801000 | 0x3F800000 |
| "CMI" clock-gate register (one 32-bit word) | bus 0x7E802004 = ARM 0x3F802004 | bus 0x7E802000 = ARM 0x3F802000 |
| DT interrupt specifier (bcm2835-armctrl-ic, 2 cells: bank, bit) | bank 2, bit 7 | bank 2, bit 6 |
| Legacy VideoCore IRQ number (bank 2 = VC IRQ 32..63) | **39** | 38 |
| Cross-check: BCM2711 GIC SPI for the same block | SPI 103 (= 64 + 39) | |
| Firmware power domain (DT index / firmware domain id) | RPI_POWER_DOMAIN_UNICAM1 = 13 / firmware id **14** | 12 / 13 |
| "lp" clock (CPRMAN) | BCM2835_CLOCK_CAM1: CM_CAM1CTL at CPRMAN+0x048, CM_CAM1DIV at +0x04C | CAM0: +0x040 / +0x044 |
| "vpu" clock | firmware clock id 4 (CORE / VPU clock) | same |

- The peripheral window maps bus 0x7E000000 to ARM 0x3F000000 (size 16 MiB). CPRMAN is at bus 0x7E101000 (ARM 0x3F101000).
- On the Pi 3 the interrupt goes through the legacy ARM interrupt controller (bus 0x7E00B200) as GPU IRQ 39 (bit 7 of "IRQ pending 2"). The BCM2836 per-core controller at 0x40000000 then routes the GPU interrupt to a core.
- The driver requests one interrupt, level, not shared.

### DMA addressing (bus addresses written into Unicam)

- BCM2837 DT `dma-ranges`: bus 0xC0000000 maps to ARM physical 0x00000000, size 0x3F000000. All DMA addresses the driver writes into Unicam (image and embedded-data buffer start/end) are therefore **ARM physical address + 0xC0000000**, i.e. the VideoCore L2-uncached alias.
- Buffers come from the contiguous DMA allocator (physically contiguous, page aligned). Unicam has no scatter-gather, so each buffer must be physically contiguous. **(inference)**
- Alignment:
  - The mainline driver states that Unicam needs every line to be 16-byte aligned for its DMA.
  - Both drivers make the line stride a **multiple of 32 bytes**, because the ISP that consumes the data needs 32-byte strides. The stride register is 16 bits wide, so the largest usable stride is 65536 − 32 = 65504 bytes.
  - Buffer start addresses are page aligned in practice. 32-byte alignment is the safe minimum. **(inference)**
- The VPU must have all data written to SDRAM before the ARM reads it. The ARM reads through its own cached mapping, so it must invalidate its cache for the buffer after frame end. **(inference: standard non-coherent DMA practice. The driver uses dma-contig, which maps the buffer uncached/coherent.)**

## 2. Clocks and power (all via the VideoCore firmware mailbox, except the CPRMAN "lp" clock)

Order used by the driver at stream start:

1. **Power domain on.**
   - Runtime-PM makes the power-domain driver send mailbox property tag `0x00038030` (SET_DOMAIN_STATE) with two words: {domain = 14 (UNICAM1), state = 1}.
   - At stream stop it sends the same tag with state 0.
   - The DT power-domain index is the firmware's domain number minus one.
2. **VPU (core) clock minimum of 250 MHz.**
   - The driver sets a minimum rate of 250,000,000 Hz on firmware clock id 4. The Linux firmware-clock layer turns that into tag `0x00038002` (SET_CLOCK_RATE) with three words: {clock id = 4, rate = 250000000, skip-turbo = 0}.
   - The driver's comment says that without at least 250 MHz on the VPU clock, the Unicam input FIFOs overrun and corrupt the image.
   - At stop it drops the minimum to 0.
   - On a Pi 3 the core clock normally runs at or above this already, so the request may be a no-op. **(inference)**
3. **"lp" clock = 100 MHz.**
   - This is a CPRMAN peripheral clock (CAM1). Divider format: 4 integer bits and 8 fractional bits; standard CPRMAN password 0x5A in bits 31:24.
   - The Linux clock framework picks the parent. 100 MHz is an exact divide of PLLD_PER at 500 MHz (integer divider 5). **(inference)**
   - The clock is enabled after the rate is set.
4. **Lane clock gating ("CMI" register).** See section 4, step 1.

Stop order: sensor stream off, Unicam disable sequence (section 6), VPU clock minimum back to 0, VPU clock and lp clock disabled, power domain off.

**Firmware ownership.** The Kconfig help states that the VideoCore firmware disables all its own use of the Unicam peripheral when it finds an enabled DT node using it. The firmware's legacy camera stack (`bcm2835-camera` / MMAL `ril.camera`) and an ARM-side Unicam driver are mutually exclusive.

## 3. Register map

Offsets are from the Unicam block base. All registers are 32 bits. The table lists every register defined in the header. "Used" says how the driver uses it.

| Offset | Name | Used | Purpose (driver usage) |
|---|---|---|---|
| 0x000 | CTRL | yes | Global control |
| 0x004 | STA | yes | Receiver status / error flags; write-1-to-clear |
| 0x008 | ANA | yes | Analogue (D-PHY) control |
| 0x00C | PRI | yes | AXI priority / QoS |
| 0x010 | CLK | yes | Clock lane control |
| 0x014 | CLT | yes | Clock lane timing |
| 0x018 | DAT0 | yes | Data lane 0 control |
| 0x01C | DAT1 | yes | Data lane 1 control |
| 0x020 | DAT2 | only on 4-lane instances | Data lane 2 control |
| 0x024 | DAT3 | only on 4-lane instances | Data lane 3 control |
| 0x028 | DLT | yes | Data lane timing |
| 0x02C | CMP0 | yes | Packet compare 0 |
| 0x030 | CMP1 | no | Packet compare 1 |
| 0x034 | CAP0 | no | Captured packet 0 (inference: header captured on a compare match) |
| 0x038 | CAP1 | no | Captured packet 1 |
| 0x100 | ICTL | yes | Image control / interrupt enables |
| 0x104 | ISTA | yes | Image interrupt status; write-1-to-clear |
| 0x108 | IDI0 | yes | Image data identifier 0 (VC + DT filter) |
| 0x10C | IPIPE | yes | Image pipeline (unpack / pack) |
| 0x110 | IBSA0 | yes | Image buffer 0 start address |
| 0x114 | IBEA0 | yes | Image buffer 0 end address |
| 0x118 | IBLS | yes | Image buffer line stride (bytes) |
| 0x11C | IBWP | read | Image buffer current write pointer |
| 0x120 | IHWIN | written 0 | Horizontal window (0 = off) |
| 0x124 | IHSTA | no | Horizontal window status |
| 0x128 | IVWIN | written 0 | Vertical window (0 = off) |
| 0x12C | IVSTA | no | Vertical window status |
| 0x130 | ICC | no | Image compression control (DPCM) (inference from field names) |
| 0x134 | ICS | no | Image compression status |
| 0x138 | IDC | no | Image differential compression (inference) |
| 0x13C | IDPO | no | Image DPCM predictor offset (inference) |
| 0x140 | IDCA | no | |
| 0x144 | IDCD | no | |
| 0x148 | IDS | no | |
| 0x200 | DCS | yes | Data (embedded-data) control / status |
| 0x204 | DBSA0 | yes | Data buffer 0 start address |
| 0x208 | DBEA0 | yes | Data buffer 0 end address |
| 0x20C | DBWP | no | Data buffer write pointer |
| 0x300 | DBCTL | no | Double-buffer control (hardware ping-pong, unused) |
| 0x304 | IBSA1 | no | Image buffer 1 start (for DBCTL mode) |
| 0x308 | IBEA1 | no | Image buffer 1 end |
| 0x30C | IDI1 | no | Image data identifier 1 |
| 0x310 | DBSA1 | no | Data buffer 1 start |
| 0x314 | DBEA1 | no | Data buffer 1 end |
| 0x400 | MISC | yes | Miscellaneous |

### 3.1 Bit fields

The header defines the names below. "Meaning" is the driver's usage or comment, and is marked **(inference)** where only the mnemonic suggests it.

**CTRL (0x000)**

| Bits | Name | Meaning / driver use |
|---|---|---|
| 0 | CPE | Peripheral enable |
| 1 | MEM | Driver writes CTRL = MEM alone as the "basic init" step. Inference: selects output to memory. |
| 2 | CPR | Peripheral reset (pulse 1 then 0) |
| 3 | CPM | Protocol: 0 = CSI-2, 1 = CCP2 |
| 4 | SOE | Stop output engine (1 = stop); cleared to 0 during setup |
| 5 | DCM | Clock mode, CCP2 only: 0 = data/strobe, 1 = data/clock. 0 for CSI-2. |
| 6 | SLS | Not used (inference: "single lane select"?) |
| 11:8 | PFT | Packet framer timeout. Driver writes 0xF. |
| 20:12 | OET | Output engine timeout. Driver writes 128. |

**STA (0x004)**: written back with the value read, to clear.

| Bit | Name | Bit | Name |
|---|---|---|---|
| 0 | SYN | 13 | PS |
| 1 | CS | 14 | IS (image status; the ISR returns early unless IS or PI0 is set) |
| 2 | SBE | 15 | PI0 (packet-compare 0 hit; treated as frame end) |
| 3 | PBE | 16 | PI1 |
| 4 | HOE | 17 | FSI_S |
| 5 | PLE | 18 | FEI_S |
| 6 | SSC | 19 | LCI_S |
| 7 | CRCE | 20 | BUF0_RDY |
| 8 | OES | 21 | BUF0_NO |
| 9 | IFO | 22 | BUF1_RDY |
| 10 | OFO | 23 | BUF1_NO |
| 11 | BFO | 24 | DI |
| 12 | DL | | |

- The driver's clear-all mask (written once during setup) is: DL, SBE, PBE, HOE, PLE, SSC, CRCE, IFO, OFO, PS, PI0, PI1. That is bits 2,3,4,5,6,7,9,10,12,13,15,16, or 0x0001B6FC.
- Likely meanings **(inference from mnemonics, not stated in the source)**:
  - SBE / PBE: single-bit / packet-bit ECC errors
  - HOE: header ECC overflow / uncorrectable
  - PLE: packet length error
  - SSC: short-packet / sync code
  - CRCE: payload CRC error
  - IFO / OFO: input / output FIFO overflow
  - BFO: buffer overflow
  - DL: data lost
  - CS: clock status
  - SYN: synchronised

**ANA (0x008)**

| Bits | Name | Driver use |
|---|---|---|
| 0 | APD | Not touched (inference: analogue power-down A) |
| 1 | BPD | Not touched (inference: power-down B) |
| 2 | AR | Analogue reset (1 = held in reset) |
| 3 | DDL | Disable data lanes (1 = disabled). Cleared to 0 to run, set to 1 to stop. |
| 7:4 | CTATADJ | Set to 7 (inference: bias / CTAT trim) |
| 11:8 | PTATADJ | Set to 7 (inference: PTAT trim) |

**PRI (0x00C)**: the driver calls this "AXI bus access QoS setup".

| Bits | Name | Value written |
|---|---|---|
| 0 | PE | 1 |
| 2:1 | PT | 2 |
| 7:4 | NP | 8 |
| 11:8 | PP | 0xE |
| 15:12 | BS | 0 |
| 17:16 | BL | 0 |

Mnemonics **(inference)**: PE priority enable, PT panic threshold, NP normal priority, PP panic priority, BS burst spacing, BL burst length. The register is read-modify-written; other bits are kept.

**CLK (0x010)**: clock lane.

| Bit | Name | Meaning |
|---|---|---|
| 0 | CLE | Clock lane enable |
| 1 | CLPD | Clock lane power-down (not set) |
| 2 | CLLPE | Low-power receiver enable |
| 3 | CLHSE | High-speed receiver enable |
| 4 | CLTRE | Termination enable |
| 8:5 | CLAC | Not used (inference: activity counter) |
| 29 | CLSTE | Not used (inference: stop-state / error) |

**CLT (0x014)**: CLT1 = bits 7:0 ("tclk_term_en"), CLT2 = bits 15:8 ("tclk_settle").

**DAT0..DAT3 (0x018..0x024)**: data lanes.

| Bit | Name | Meaning |
|---|---|---|
| 0 | DLE | Lane enable |
| 1 | DLPD | Power-down |
| 2 | DLLPE | LP receiver enable |
| 3 | DLHSE | HS receiver enable |
| 4 | DLTRE | Termination enable |
| 5 | DLSM | Not used (inference: lane sync match) |
| 28 | DLFO | Data lane FIFO overflow (inference) |
| 29 | DLSTE | Stop-state error (inference) |

**DLT (0x028)**: DLT1 = bits 7:0 ("td_term_en"), DLT2 = bits 15:8 ("ths_settle"), DLT3 = bits 23:16 ("trx_enable").

**CMP0 / CMP1 (0x02C / 0x030)**

| Bits | Name | Meaning |
|---|---|---|
| 31 | PCE | Packet compare enable |
| 9 | GI | Generate interrupt on match |
| 8 | CPH | Capture packet header |
| 7:6 | PCVC | Virtual channel to match |
| 5:0 | PCDT | Data type to match |

**ICTL (0x100)**

| Bits | Name | Meaning |
|---|---|---|
| 0 | FSIE | Frame-start interrupt enable |
| 1 | FEIE | Frame-end interrupt enable |
| 2 | IBOB | Set to 1 by the driver for the image buffer. Inference: buffer-overflow behaviour, i.e. wrap to start vs. stop at end. See the open questions. |
| 3 | FCM | Not used (inference: frame capture mode) |
| 4 | TFC | Trigger frame capture. Only the mainline driver sets it, once after loading the pointers, so that capture starts in step with the sensor's next frame start. |
| 6:5 | LIP | Load image pointers. Writing 1 latches IBSA0/IBEA0 immediately. |
| 28:16 | LCIE | Line-count interrupt: interrupt after this many lines; 0 = off |

**ISTA (0x104)**: bit 0 FSI (frame start), bit 1 FEI (frame end), bit 2 LCI (line count reached). Write back to clear.

**IDI0 / IDI1 (0x108 / 0x30C)**:
- Four 8-bit identifier slots: ID0 = bits 7:0, ID1 = 15:8, ID2 = 23:16, ID3 = 31:24.
- For CSI-2 each slot is (virtual channel << 6) | data type.
- The driver writes only slot 0. In CCP2 mode it ORs 0x80 into slot 0.

**IPIPE (0x10C)**

| Bits | Name | Values |
|---|---|---|
| 2:0 | PUM (unpack mode) | 0 none, 1 unpack 6-bit, 2 unpack 7, 3 unpack 8, 4 unpack 10, 5 unpack 12, 6 unpack 14, 7 unpack 16 |
| 6:3 | DDM | Not used (inference: DPCM decode mode) |
| 9:7 | PPM (pack mode) | 0 none, 1 pack 8, 2 pack 10, 3 pack 12, 4 pack 14, 5 pack 16 |
| 11:10 | DEM | Not used (inference: DPCM encode mode) |
| 14:12 | DEBL | Not used (inference: DPCM encode block length) |
| 16:15 | ICM | Not used |
| 17 | IDM | Not used |

**ICC (0x130)**: ICFL 4:0, ICFH 9:5, ICST 12:10, ICLT 15:13, ICLL 31:16. Not used.

**DCS (0x200)**: data / embedded-data path.

| Bits | Name | Meaning |
|---|---|---|
| 0 | DIE | Not set (inference: data interrupt enable) |
| 1 | DIM | Not set (inference: data interrupt mode) |
| 3 | DBOB | Driver writes 0; its comment explains that 0 stops the embedded buffer from wrapping at the end |
| 4 | FDE | Not set (inference: force data enable) |
| 5 | LDP | Load data pointers. Writing 1 latches DBSA0/DBEA0. |
| 15:8 | EDL | Number of embedded-data lines. Driver writes 2. |

**DBCTL (0x300)**: bit 0 DBEN (double-buffer enable), bit 1 BUF0_IE, bit 2 BUF1_IE. Not used.

**MISC (0x400)**: bit 6 FL0, bit 9 FL1. The driver sets both to 1 (read-modify-write) during setup. The meaning is not stated (inference: possibly flush / "frame-length" related).

**CMI clock-gate word (separate block: 0x7E802004 for CSI1)**:
- Written with the CPRMAN-style password 0x5A000000 ORed with a lane-enable pattern.
- The pattern starts as 1 and, for each active data lane, is shifted left by 2 and ORed with 1. One lane gives 0x5, two lanes give **0x15**, four give 0x155. So the clock lane is bit 0 and each data lane adds the next bit pair.
- Writing the password with 0 gates all lane clocks.
- The driver never reads this register.

## 4. Start sequence (exact order used by the downstream driver)

Preconditions:
- Power domain on, VPU clock at least 250 MHz, lp clock 100 MHz enabled.
- First capture buffer chosen. Its bus address is in A, its size in bytes is S = stride × height.
- Stride = bytes per line rounded up to 32. For RAW10 packed, bytes per line = width × 10 / 8.

Steps:

1. **Lane clocks:** write the CMI word = 0x5A000000 | 0x15 (2 data lanes).
2. **CTRL = MEM** (bit 1 only). This is the basic init.
3. **ANA:** write AR = 1, CTATADJ = 7, PTATADJ = 7, everything else 0 (value 0x00000774). Wait 1–2 ms.
4. **ANA.AR = 0:** take the analogue block out of reset (read-modify-write).
5. **Peripheral reset:** CTRL.CPR = 1, then CTRL.CPR = 0. The start path has no delay between them. The stop path waits 50–100 µs.
6. **CTRL.CPE = 0.**
7. **Read CTRL and set:** CPM = 0 (CSI-2), DCM = 0, PFT = 0xF, OET = 128. Write it back.
8. **Windows off:** IHWIN = 0, IVWIN = 0.
9. **PRI read-modify-write:** BL = 0, BS = 0, PP = 0xE, NP = 8, PT = 2, PE = 1.
10. **ANA.DDL = 0:** enable the data lanes.
11. **Write ICTL** = FSIE | FEIE | IBOB | (LCIE = max(height / 4, 128)). LIP is 0 at this point. For a 1296-line frame LCIE = 324.
12. **Clear status:** write STA = 0x0001B6FC (the clear-all mask) and ISTA = 0x7 (FSI | FEI | LCI).
13. **D-PHY timing** (each a read-modify-write of one field):
    - CLT.CLT1 = 2 (tclk_term_en), CLT.CLT2 = 6 (tclk_settle)
    - DLT.DLT1 = 2 (td_term_en), DLT.DLT2 = 6 (ths_settle), DLT.DLT3 = 0 (trx_enable)
    - Units are not stated. **(inference)** They are probably cycles of the 100 MHz lp clock, so settle ≈ 60 ns.
14. **CTRL.SOE = 0.**
15. **CMP0** = PCE | GI | CPH | PCVC 0 | PCDT 1, i.e. 0x80000301.
    - DT 1 is the CSI-2 Frame End short packet.
    - The driver's comment says this compare is required to avoid missing frame ends. The resulting PI0 status bit is treated as a frame-end event.
16. **CLK register:**
    - Non-continuous clock (the IMX708 overlay sets `clock-noncontinuous`): CLE | CLLPE only = 0x05.
    - Continuous clock: additionally CLTRE | CLHSE = 0x1D.
17. **Data lanes:**
    - DAT0 = DAT1 = DLE | DLLPE = 0x05 for non-continuous clock. For continuous clock it is DLE | DLLPE | DLTRE | DLHSE = 0x1D.
    - Active lanes all get the same value; inactive lanes get 0.
    - DAT2 and DAT3 are written only when the instance has more than 2 lanes. On the Pi 3 CSI1 they are not touched.
18. **IBLS** = stride in bytes.
19. **IBSA0 = A, IBEA0 = A + S** (end is exclusive: start plus size).
20. **IPIPE:** see section 5 (0 for packed RAW10 straight to memory).
21. **IDI0** = (VC 0 << 6) | data type. RAW10 = 0x2B, RAW8 = 0x2A, RAW12 = 0x2C. Only VC 0 is supported by the driver.
22. **MISC:** set FL0 and FL1 (read-modify-write).
23. If the embedded-data node is in use:
    - DCS read-modify-write: EDL = 2, DBOB = 0.
    - DBSA0 = embedded buffer address, DBEA0 = address + embedded buffer size.
24. **CTRL.CPE = 1:** enable the peripheral.
25. **ICTL.LIP = 1:** load the image pointers. The mainline driver then also sets ICTL.TFC = 1.
26. If embedded data is in use: **DCS.LDP = 1.**
27. Only now is the sensor told to start streaming.

The second buffer is not programmed before streaming starts. The driver starts with "current = next = first buffer" and schedules the real next buffer from the first interrupt (section 7).

## 5. Memory format of RAW10 and the unpack options

- **Packed (default, PUM = 0, PPM = 0):**
  - Unicam stores the CSI-2 payload bytes unchanged. This is the CSI-2 RAW10 packing: each group of 4 pixels takes 5 bytes. Bytes 0–3 hold bits 9:2 of pixels 0–3. Byte 4 holds the low 2 bits of each pixel: pixel 0 in bits 1:0, pixel 1 in 3:2, pixel 2 in 5:4, pixel 3 in 7:6.
  - Line length in bytes = width × 5 / 4, padded to the stride (multiple of 32).
  - Examples: 4608 px → 5760 bytes; 2304 px → 2880; 1536 px → 1920.
- **Unpacked to 16 bits (PUM = 4 "unpack 10", PPM = 5 "pack 16"):**
  - Each pixel becomes a little-endian 16-bit word with the value in bits 9:0 and the upper bits 0. The mainline driver states that repacking leaves the bit position unchanged (no left-shift to 16 bits).
  - Line length = width × 2, padded to the 32-byte stride.
  - The driver chooses this when the client asks for the unpacked fourcc. The same mechanism handles 8/12/14/16-bit sources (PUM = matching unpack mode, PPM always pack-16).
- The DPCM (DDM / DEM) and windowing (IHWIN / IVWIN) features exist but are not used.
- Image size limits used by the driver:
  - Width 16..16376 (65504 / 4) and height 16..16376. The height limit is arbitrary.
  - Width must be a multiple of 2.
  - Size of image buffer = stride × height.

## 6. Stop / disable sequence

1. Tell the sensor to stop streaming first.
2. ANA.DDL = 1 (disable data lanes).
3. CTRL.SOE = 1 (stop output engine).
4. DAT0 = 0, DAT1 = 0 (DAT2 / DAT3 = 0 only on 4-lane instances).
5. CTRL.CPR = 1, wait 50–100 µs, CTRL.CPR = 0.
6. CTRL.CPE = 0.
7. DCS = 0 (clear embedded-data setup).
8. CMI word = 0x5A000000 (all lane clocks off).
9. Release the clocks and the power domain (section 2).

If only the embedded-data consumer stops while the image keeps running, the driver points DBSA0 / DBEA0 at the dummy buffer with size 0 (end = start) instead of disabling anything.

## 7. Interrupt handling, buffer switching and recovery

### 7.1 How buffer switching works

- The driver uses **only buffer slot 0** (IBSA0 / IBEA0 and DBSA0 / DBEA0). It does not use DBCTL ping-pong.
- A newly written start/end pair is not used immediately. The hardware picks it up at the next **frame start** (inference from the driver's handling: on a second FS with no FE in between, the driver assumes the hardware has already moved to the new buffer).
- The only way to force an immediate load is the LIP bit (image) or LDP bit (data), used once at start.
- The driver comments that a buffer **cannot** be swapped at frame end. It races with the hardware if the next frame has already started.

### 7.2 Driver state

Per stream (image, embedded) the driver keeps:
- **cur**: the buffer being filled now
- **next**: the buffer written into the address registers, which the hardware will take at the next FS
- a queue of free buffers

### 7.3 ISR order

1. Read IBWP (current write pointer) to work out lines done, used for debugging only: (IBWP − start of cur) / stride.
2. Read STA and write the same value back. Read ISTA and write the same value back.
3. If neither STA.IS nor STA.PI0 is set, return.
4. **Frame end** = ISTA.FEI or STA.PI0. Handle it first, because FE and FS can arrive in the same interrupt. For each active stream:
   - If cur exists and cur ≠ next:
     - If cur has no timestamp, no FS was seen for it. Drop it (keep it; do not complete it).
     - Otherwise complete cur and set cur = next, next = none.
   - If cur = next, there was no chance to swap (several events coalesced): set cur = next and do not complete anything.
   - Increment the frame sequence number if an FS had been seen, or if a buffer was completed here.
5. **Frame start** (ISTA.FSI). Timestamp now. For each active stream:
   - Stamp cur with the time. If there is no cur, the frame is being dropped.
   - If next is none or next = cur: program the **dummy buffer** (address of a one-page scratch buffer, programmed with size 0, i.e. end = start) and set next = none.
   - Otherwise (a second FS with no FE in between): the hardware has already moved to next, so cur has no valid data. Return cur to the free queue and set cur = next, next = none.
   - Then mark "frame started".
6. If (FSI or LCI) is set **and this interrupt was not a frame end**: for each stream with a free buffer and no next, take the first free buffer and write its start/end into IBSA0/IBEA0 (or DBSA0/DBEA0). It becomes next and is latched at the following FS.
   - The line-count interrupt (every max(height/4, 128) lines) is a second chance to queue a buffer that arrived after FS.

### 7.4 Dummy buffer

- The driver documents a hardware bug: in circular-buffer operation the hardware sometimes overruns a buffer, under conditions not fully understood.
- So the dummy allocation is one page, but the hardware is programmed with a size of 0, i.e. end equals start. Frames that arrive with no free buffer are written into the dummy and thrown away.

### 7.5 Errors

- The driver does not act on any STA error bit (CRC, ECC, FIFO overflow, etc.). It clears them and carries on.
- Recovery from a missing buffer is the dummy buffer. Recovery from missed events is the FE/FS bookkeeping above.
- A hard error means the user stops and restarts the stream, which runs the full disable and start sequences.

### 7.6 Sync GPIO

An optional sync GPIO from the DT is driven high at FS and low at FE. It is not present on the Pi 3 camera DT unless an override sets it.

## 8. Embedded data (sensor metadata)

- When the sensor exposes a second (metadata) pad, the driver registers a metadata node and captures embedded data into a separate buffer (DBSA0 / DBEA0) with DCS.EDL = 2.
- The buffer size is the sensor's metadata width × height in bytes. For IMX708 that is 5 × 5760 × 1 = 28800 bytes. Without a sensor metadata pad the default is 16384 bytes.
- No data-type filter is programmed for the embedded path; IDI0 holds only the image DT. How Unicam separates embedded lines from image lines, by line count (EDL) or by non-matching DT, is not stated (see the open questions).
- The metadata buffer is completed alongside the image buffer, on the same FE/FS logic.
- The metadata stream must be started before the image stream if it is wanted at all. The driver only starts the hardware when every opened node is streaming.

## 9. Lane configuration summary for the Pi 3 camera connector

- Clock lane 0, data lanes 1 and 2 (DT `clock-lanes = 0`, `data-lanes = 1 2`), non-continuous clock.
- The number of active lanes comes from the sensor (`get_mbus_config`). If the sensor does not report it, the DT maximum (2) is used. Asking for more lanes than the DT maximum is an error.
- With 2 lanes: CMI = 0x5A000015, DAT0 = DAT1 = 0x05, CLK = 0x05. DAT2 / DAT3 are not written.

## Open questions

1. **IBOB / DBOB semantics.** The image path sets IBOB = 1 and the embedded path sets DBOB = 0 ("do not wrap"). Does IBOB = 1 mean "wrap (circular) at the end address", and is that the circular-buffer operation with the overrun bug? Size-0 dummy programming suggests the hardware wraps to start when it reaches the end. Verify on hardware by watching IBWP with a too-small buffer.
2. **Exact moment the address registers are latched.** The driver relies on new IBSA0/IBEA0 values taking effect at the next FS. Whether a write that lands just after FS applies to the current or the next frame is not documented. The driver's FE/FS bookkeeping exists because of this race.
3. **How embedded data is separated.** DCS.EDL = 2, yet IMX708 sends 5 metadata lines (2 embedded + 1 PDAF + 2 AE histogram) with DT 0x12. Does Unicam route all non-IDI0 packets to the data buffer, or only the first EDL lines? This matters for PDAF / HDR histogram parsing.
4. **D-PHY timing units.** CLT / DLT values (2 / 6 / 0) are not given in physical units. Assumed lp-clock (100 MHz) cycles. They work for IMX708 at 450 MHz link frequency according to the driver; other link rates are unverified.
5. **MISC FL0 / FL1** and **CTRL.MEM** meanings are not given.
6. **The STA error bits** are named only. Their exact meaning, and whether any of them stop capture, is unknown. The driver ignores them.
7. **Firmware hands-off.** The Kconfig text says the firmware stops touching Unicam when the DT has an enabled node using it. If AROS boots with the firmware DT and `dtoverlay=imx708` in config.txt, CSI1 is marked okay and the firmware should leave it alone. Whether the firmware also stops touching it when AROS ignores the DT is not covered by the sources.
8. **TFC.** The mainline driver sets ICTL.TFC after LIP. The downstream one does not. Which behaviour is needed for a clean first frame is unknown.
9. **Cache maintenance.** dma-contig gives Linux an uncached mapping. An AROS implementation using cached memory must invalidate after FE. Whether the Pi 3 VPU writes are coherent with the ARM L2 is not covered here (inference: they are not).
