# Sony IMX708 (Raspberry Pi Camera Module 3): sensor programming specification

## Sources

- **Bus traces**: the I2C traffic of a Camera Module 3 Wide, recorded on a Raspberry Pi running Raspberry Pi OS, one trace per mode. Appendix C says how they were taken. Taken from the traces:
  - the register/value tables in appendices A and B
  - the PDAF gain blocks and the order of writes in section 3
  - the 450 MHz values in section 3.3
- **The firmware's device tree**: the `imx708` overlay shipped with the Raspberry Pi firmware and the board DTBs, decompiled. Supplies, clock, link frequency and mounting come from there.
- **The AROS driver on hardware**: a Camera Module 3 Wide on a Pi 3B+ and a Pi 4. The ID reads, control limits, timings and lens handling in sections 1, 2, 4 and 6 are what that driver does. It gives correct pictures and focuses.
- libcamera (BSD-2-Clause, may be read directly by the implementer), gitlab.freedesktop.org/camera/libcamera, commit `8e97c291de9de5fefb86a434f532194ce9f419d7`:
  - `src/ipa/rpi/cam_helper/cam_helper_imx708.cpp` (gain formula, embedded data, PDAF and AE-histogram parsing)
  - `src/ipa/rpi/vc4/data/imx708*.json` (tuning)
- This document contains **no source code**. Register meanings marked "(CCS)" come from the public MIPI CCS / SMIA register convention and are **inference**. Other deductions are marked **(inference)**.

## 1. Bus, identity, module variants

- **I2C 7-bit address 0x1A.** This is the only address used in the DT.
- **Register addresses are 16 bits**, sent most significant byte first.
  - To write: send the 2 address bytes, then 1–4 data bytes, MSB first. The sensor auto-increments, so a 16-bit value is one 4-byte I2C write.
  - To read: write the 2 address bytes, then read N bytes. A STOP between the two is accepted; the AROS BSC driver has no repeated start.
  - In the traces every table entry is its own 3-byte write.
- **Chip ID:** 16-bit read at 0x0016 must return **0x0708**.
- **Module ID:** 16-bit read at 0x0000.
  - Bit 1 (0x02) set means wide-angle lens (Camera Module 3 Wide).
  - Bit 7 (0x80) set means NoIR (no IR filter).
  - The four combinations select the libcamera tuning file: imx708, imx708_wide, imx708_noir, imx708_wide_noir.
- Pixel array:
  - Native 4640 × 2658.
  - Active (crop bounds) 4608 × 2592 starting at (16, 24).

## 2. Power, clock, reset

From the DT for the standard camera connector:

- **Input clock (INCK): 24 MHz.**
  - It is a fixed clock in the DT (`cam1_clk`, 24,000,000 Hz). The oscillator is on the camera module, so the host has nothing to enable. **(inference from "fixed-clock")**
  - Register 0x0136/0x0137 = 0x18/0x00 tells the sensor the INCK is 24.00 MHz (CCS: EXCK frequency, integer.fraction MHz).
- **Supplies:**
  - vana1 (2.8 V) is the switched camera regulator, `cam1_reg`. The DT gives it 2.7 V nominal, startup delay **70 ms**, off-on delay **30 ms**.
  - vana2 (1.8 V), vdig (1.1 V) and vddl (1.8 V) are dummy regulators. They are generated on the module.
  - So **one enable line powers the whole module**. That line also powers the lens driver. Section 9 and the platform spec cover who drives it.
- **Reset / XCLR GPIO:** optional (`reset-gpios`) and **absent** in the Pi 3 overlay. XCLR is handled on the module by the same power enable. **(inference)**

Power-on as the AROS driver does it:
1. Hold the supply enable low for at least 30 ms (the DT's off-on delay).
2. Raise it and wait **100 ms** before the first I2C access. This covers the DT's 70 ms regulator delay.
3. Read the chip ID and the module ID (section 1).

Power-off: lower the supply enable. The common registers (section 3.1) must be rewritten on the next power-on.

## 3. Stream-on procedure (exact order)

On every stream-on:

1. **Common registers (section 3.1), once per power cycle.** Write all 49 entries in order. The first entry is 0x0100 = 0x00 (standby).
2. **PDAF pixel-correction gains, once per power cycle, conditional.**
   - Read the 8-bit register 0x7B10.
   - Only if it reads **0x40**: write 54 bytes starting at 0x7B10 (addresses 0x7B10–0x7B45), and 54 bytes starting at 0x7C00 (0x7C00–0x7C35).
   - Each block is a 9-entry pattern repeated 6 times:
     - Left block (0x7B10…): 0x4C, 0x4C, 0x4C, 0x46, 0x3E, 0x39, 0x36, 0x36, 0x36, repeated.
     - Right block (0x7C00…): 0x36, 0x36, 0x36, 0x39, 0x3E, 0x46, 0x4C, 0x4C, 0x4C, repeated.
   - **(inference)** 0x40 is the uncalibrated default, and these are default gains for modules without OTP values.
3. **Mode registers**: the mode table (section 3.2), in order.
4. **Link-frequency registers** (section 3.3).
5. **Quad-Bayer re-mosaic line correction:**
   - In the full-resolution mode: write 0xC429 = 0x02 (strength), then 0xC428 = 0x00 (enable).
   - In all other modes: write 0xC428 = 0x01 (disable).
6. **Apply all control values** (section 4):
   - analogue gain, exposure, digital gain
   - flips (0x0101)
   - frame length (0x0340/0x0341 and long-exposure shift 0x3100), computed from the requested vertical blanking; this overrides the frame length in the mode table
   - test pattern registers
   - colour-balance notify registers
7. **0x0100 = 0x01**: start streaming.

Stream-off: **0x0100 = 0x00** (software standby).

All controls except flips and mode are written live.

### 3.1 Common registers (written first, in this order)

See the table "Common registers" in the appendix (49 writes).

Entries with a known CCS meaning (inference):

| Register | Value | Meaning |
|---|---|---|
| 0x0100 | 0x00 | mode_select = standby |
| 0x0136/0x0137 | 0x18/0x00 | EXCK = 24.00 MHz |
| 0x0112/0x0113 | 0x0A/0x0A | CSI data format: 10-bit in, 10-bit out (RAW10) |
| 0x0114 | 0x01 | CSI lane mode = 2 lanes (value is lanes − 1) |
| 0x0138 | 0x01 | Temperature sensor enable. libcamera reads the temperature from 0x013A in the embedded data, clamped to −20…80 °C. |
| 0x0B8E/0x0B8F, 0x0B94/0x0B95 | 0x01/0x00 each | 16-bit 1.0 (0x0100), likely default colour gains (same format as 0x0B90/0x0B92 below) |

All other common entries (0x33F0–0xF03F, 0x3400, 0x3478/0x3479, 0x3091/0x3092, 0x3419, 0xBCF1, 0x3094/0x3095, 0x3362–0x3365, 0x3220) are manufacturer-specific with no documented meaning.

### 3.2 Modes

All modes are **RAW10, 2 CSI-2 data lanes** (0x0114 = 0x01), so they fit the Pi 3 and Pi 4 camera connector. The vblank and exposure columns are the limits the AROS driver uses.

| Mode | Output | Analogue crop (on the native array) | Binning | Line length (pixel clocks) | Pixel rate (Hz) | Min vblank | Default vblank | Max fps | Default fps | Exposure min / step (lines) |
|---|---|---|---|---|---|---|---|---|---|---|
| Full | 4608 × 2592 | (16, 24) 4608 × 2592 | none; re-mosaic on | 15648 (0x3D20) | 595,200,000 | 58 | 58 | 14.35 | 14.35 | 8 / 1 |
| 2×2 binned | 2304 × 1296 | (16, 24) 4608 × 2592 | 2×2 | 7824 (0x1E90) | 585,600,000 | 40 | 1198 | 56.02 | 30.01 | 4 / 2 |
| 720p-ish | 1536 × 864 | (784, 456) 3072 × 1728 | 2×2 | 5216 (0x1460) | 566,400,000 | 40 | 2755 | 120.12 | 30.01 | 4 / 2 |
| HDR (optional) | 2304 × 1296 | (16, 24) 4608 × 2592 | 2×2 equivalent, sensor HDR merge | 5216 (0x1460) | 777,600,000 | 3673 | 3673 | 30.00 | 30.00 | 128 / 32 |

Notes:
- Frame time = line_length × (height + vblank) / pixel_rate.
  - Line time: full 26.29 µs, binned 13.36 µs, 720p 9.21 µs, HDR 6.71 µs.
  - Horizontal blanking is fixed per mode: line_length − width.
- **Vertical blanking range:** mode minimum up to (128 × 65535) − height. The top of the range is reached through the long-exposure shift (section 4.3).
- The **HDR mode** trace was taken with `rpicam-hello --hdr sensor` (appendix C).
  - The sensor takes long, medium and short exposures with a fixed **ratio of 4** (long:medium = medium:short = 4) and merges them internally into one 10-bit output.
  - Register 0x0222 = 0x04 sets the ratio. In normal modes 0x0222 = 0x01.
  - libcamera drops the first frame after entering HDR mode.
- Link frequency: 450 MHz (the overlay's default), 900 Mbit/s per lane. Data rate check **(inference)**:
  - full mode ≈ 4608 × 2592 × 10 × 14.35 ≈ 1.71 Gbit/s
  - binned at 56 fps ≈ 1.67 Gbit/s
  - 720p at 120 fps ≈ 1.59 Gbit/s
  - All are under the 1.8 Gbit/s of 2 lanes × 900 Mbit/s.
- **PLL (inference from CCS register names and the pixel-rate values).** In every mode:
  - pre-PLL divider 0x0305 = 2 (24 → 12 MHz)
  - vt_sys_clk_div 0x0303 = 2, vt_pix_clk_div 0x0301 = 5
  - PLL multiplier 0x0306/0x0307 = 124 / 122 / 118 / 162 for the four modes
  - The pixel rate in the table equals **4.8 MHz × multiplier** in all four modes: 124 → 595.2, 122 → 585.6, 118 → 566.4, 162 → 777.6.
  - Output PLL: 0x030D = 4 (24 → 6 MHz); multiplier 0x030E/0x030F (section 3.3); op_sys_clk_div 0x030B = 2; 0x0310 = 1 (PLL mode: dual / separate VT and OP PLLs).
- Mode table entries with CCS meanings (inference):

| Register(s) | Meaning |
|---|---|
| 0x0342/0x0343 | line_length_pck |
| 0x0340/0x0341 | frame_length_lines (initial; overwritten by the VBLANK control) |
| 0x0344–0x034B | x_addr_start, y_addr_start, x_addr_end, y_addr_end (analogue crop) |
| 0x0900 | binning enable |
| 0x0901 | binning type: 0x11 = none, 0x22 = 2×2 |
| 0x0902 | binning weighting |
| 0x0408–0x040F | digital crop: x offset, y offset, width, height |
| 0x034C–0x034F | x_output_size, y_output_size |
| 0x0202/0x0203 | coarse integration time (initial) |
| 0x0224/0x0225 | short exposure (HDR); written as 0x01F4 = 500 in normal modes |
| 0x3116/0x3117 | medium exposure (HDR) |
| 0x0204/0x0205 | analogue gain (initial) |
| 0x0216/0x0217 | short analogue gain (HDR) |
| 0x3118/0x3119 | medium analogue gain (HDR) |
| 0x020E/0x020F | digital gain = 1.0 |
| 0x0218/0x0219, 0x311A/0x311B | further gains = 1.0, 0x0100 (inference: short/medium digital gain) |
| 0x0220 | HDR mode control: 0x62 normal, 0x01 HDR |
| 0x0222 | HDR exposure ratio |

  Entries 0x3200/0x3201, 0x32D5–0x32DF, 0x350C/0x350D, 0x3CA0–0x3CBF, 0x341A–0x3421 and 0x3360–0x3369 are manufacturer-specific.
- The full mode table appears in the appendix as one table with a column per mode. Write the rows in the order given.
  - In the three normal modes 0x3360 and 0x3361 are **not written**. They appear only in the HDR table.
  - Every other register is written in every mode.

### 3.3 Link frequency registers (written after the mode table)

| Link frequency (DT `link-frequencies`) | 0x030E | 0x030F | OP PLL multiplier |
|---|---|---|---|
| 450 MHz (default) | 0x01 | 0x2C | 300 |

- Link frequency = 1.5 MHz × multiplier: 6 MHz (after 0x030D = 4) × multiplier / 2 (0x030B) gives the bit rate, and the DDR clock is half of that. **(inference)**
- The overlay can select other link frequencies; only 450 MHz was captured.

## 4. Runtime controls

### 4.1 Exposure (coarse integration time)

- Register **0x0202** (16-bit, MSB at 0x0202), in **lines**.
- The value is clamped up to the mode minimum, rounded down to a multiple of the mode step (section 3.2), then shifted right by the current long-exposure shift before writing (section 4.3).
- **Limit:** exposure ≤ frame_length − **48** lines, that is height + vblank − 48.
- In HDR mode this register is the **long** exposure. The sensor derives medium = long/4 and short = long/16 itself.

### 4.2 Frame length / frame rate

- Frame length (VTS) = height + vblank, written to **0x0340** (16-bit), maximum 0xFFFF.
- Frame rate = pixel_rate / (line_length × frame_length).
- Line length (HTS, 0x0342) is fixed per mode and not changed after the mode table.

### 4.3 Long exposures

- If height + vblank exceeds 0xFFFF, it is halved repeatedly until it fits, counting the halvings as **shift** (0…7).
- It writes the halved value to 0x0340 and the shift to **0x3100** (8-bit).
- The exposure register is also written shifted right by the same amount. The sensor multiplies both by 2^shift. **(inference from the matching shifts)**
- libcamera uses 0xFFDC as its ceiling before shifting.
- The longest frame is about 128 × 65535 lines, e.g. ≈ 110 s per frame in the binned mode.

### 4.4 Analogue gain

- Register **0x0204** (16-bit). The value written is the raw gain code.
- Range **112 … 960**, step 1, default 112.
- Gain formula (from libcamera's BSD helper):
  - **gain = 1024 / (1024 − code)**
  - **code = 1024 − 1024 / gain**
  - Code 112 ≈ 1.12×, code 960 = 16×. 1.0× would be code 0, but the lowest code used is 112.
- In HDR mode this is the long-exposure gain. By default the sensor uses the same gain for all three exposures.

### 4.5 Digital gain

Register **0x020E** (16-bit), fixed point with 0x0100 = 1.0. Range 0x0100 … 0xFFFF, default 0x0100.

### 4.6 White-balance hint to the sensor ("notify gains")

- Blue gain → **0x0B92** (16-bit); red gain → **0x0B90** (16-bit).
- 0x0100 = 1.0, range 1 … 0xFFFF.
- The host's AWB tells the sensor its current colour gains. **(inference)** The sensor's on-chip quad-Bayer re-mosaic, used in the full-resolution mode, uses them.

### 4.7 Flips and Bayer order

- Register **0x0101**: bit 0 = horizontal mirror, bit 1 = vertical flip.
- Resulting Bayer order of the output:

| hflip | vflip | 0x0101 | Bayer order |
|---|---|---|---|
| 0 | 0 | 0x00 | RGGB |
| 1 | 0 | 0x01 | GRBG |
| 0 | 1 | 0x02 | GBRG |
| 1 | 1 | 0x03 | BGGR |

- The DT declares the module as mounted with **rotation 180** and orientation 2 ("external").
- libcamera compensates a 180° mounting by turning on both flips, so a normal upright picture is taken with 0x0101 = 0x03 and **BGGR** order. **(inference about libcamera's behaviour)**

### 4.8 Test patterns

- Register **0x0600** (16-bit):

| Value | Pattern |
|---|---|
| 0 | off |
| 1 | solid colour |
| 2 | colour bars |
| 3 | grey colour bars |
| 4 | PN9 |

- Solid-colour components (16-bit each, range 0…0x0FFF, default 0x0FFF = white):
  - 0x0602 = red
  - 0x0604 = green on red rows
  - 0x0606 = blue
  - 0x0608 = green on blue rows

## 5. Embedded data, PDAF and AE histogram

- The sensor sends metadata on the CSI-2 virtual channel / data type of the embedded format: **DT 0x12**, "embedded 8-bit non-image".
- Following libcamera's IMX708 helper, the metadata lines are, in order:
  - 2 lines of standard embedded data (register dump)
  - 1 line of PDAF data
  - 2 lines of AE histogram (valid only in HDR mode; empty otherwise)
  - Each line is up to 5760 bytes, which is 4608 pixels at 10 bits. In practice a line is mode width × 10 / 8 bytes; libcamera uses this.
- **Embedded data lines** use the standard SMIA/CCS tagged format: a register address followed by values, with tag bytes. libcamera's BSD parser `md_parser_smia.cpp` describes it.
  - libcamera reads exposure (0x0202/0x0203), analogue gain (0x0204/0x0205), line length (0x0342/0x0343), frame length (0x0340/0x0341) and temperature (0x013A) from it.
- **PDAF line** (the third line):
  - A 12-row × 16-column grid of entries. Each entry is 2.5 bytes wide in RAW10 packing (step = bits per pixel / 2 bytes).
  - Each entry holds an 11-bit confidence and a signed 10-bit phase.
  - Exact bit extraction: see libcamera `parsePdafData` (BSD).
- **AE histogram** (fourth line onward, HDR only): a 128-bin linear histogram plus a log histogram, each bin carrying a 0x55 marker byte. See libcamera `parseAEHist`.
- None of this is needed to get a picture. It is only needed for autofocus (PDAF) and HDR AE.

## 6. Autofocus lens (VCM) on Camera Module 3

- **Chip: Dongwoon DW9817.** DT compatible "dongwoon,dw9817-vcm".
- **I2C 7-bit address 0x0C**, on the same bus as the sensor.
- **Power:** VDD comes from the same switched camera regulator (`cam1_reg`). The lens is powered whenever the sensor is.
  - The AROS driver activates the lens together with the sensor, after the 100 ms power-up wait.
  - The overlay parameter `vcm=off` disables the lens node.
- **Registers** (8-bit address, 8-bit data):

| Address | Name | Use |
|---|---|---|
| 0x02 | CTL | Write 0x00 = active (power on); 0x01 = standby (power down) |
| 0x03 | MSB | Position bits 9:8 (only the low 2 bits used) |
| 0x04 | LSB | Position bits 7:0 |
| 0x05 | STATUS | Read; non-zero = busy |
| 0x06 | MODE | Not used |
| 0x07 | RESONANCE | Not used |

- **Writing a position:**
  1. Poll STATUS: send the 1-byte address 0x05, then read 1 byte, every 1 ms for up to 10 tries, until it reads 0.
  2. Send one 3-byte write: 0x03, position >> 8 (masked to 2 bits), position & 0xFF. Auto-increment into 0x04.
- **Range:** 0 … 1023 (10-bit current DAC).
  - DW9817 settings: **idle position 512** (the lens rests at about mid-current when unpowered), **default position 480**.
  - Higher values move focus nearer. **(inference; libcamera's tuning maps lens position in dioptres to this range)**
- **Smooth movement:** the lens is moved in steps of 16 codes, each one a position write (so STATUS is idle before it), ending exactly on the target.
- **Activate** (after the power-on delay):
  1. CTL = 0x00.
  2. Ramp from the idle position (512) to the current target (initially 480).
  3. The first focus command after activation ramps from the current value.
- **Standby** (before the regulator goes off):
  1. If the current position is more than 16 away from idle, ramp back to 512.
  2. CTL = 0x01.
- libcamera's `imx708*.json` tuning (BSD) has the "rpi.af" mapping from dioptres to this hardware range.

## 7. HDR summary (optional)

HDR is a separate mode table. Its main differences from the binned mode:
- 0x0220 = 0x01, 0x0222 = 0x04
- pixel clock: PLL multiplier 162
- line length 0x1460
- 0x3360/0x3361 = 0x01, and 0x3366–0x3369 set
- exposure limits ×16

The output is 2304 × 1296 RAW10 at a fixed 30 fps (vblank 3673). Exposure and gain registers address the long exposure; the sensor scales the others.

## Appendix A: Mode register tables (write top to bottom)

Values are 8-bit writes. "(not written)" means the register is absent from that mode list. Write the full mode list after the common list and before the link-frequency registers.

| # | Register | 4608x2592 | 2304x1296 | 1536x864 | HDR 2304x1296 |
|---|---|---|---|---|---|
| 1 | 0x0342 | 0x3D | 0x1E | 0x14 | 0x14 |
| 2 | 0x0343 | 0x20 | 0x90 | 0x60 | 0x60 |
| 3 | 0x0340 | 0x0A | 0x05 | 0x04 | 0x0A |
| 4 | 0x0341 | 0x59 | 0x38 | 0xB6 | 0x5B |
| 5 | 0x0344 | 0x00 | 0x00 | 0x03 | 0x00 |
| 6 | 0x0345 | 0x00 | 0x00 | 0x00 | 0x00 |
| 7 | 0x0346 | 0x00 | 0x00 | 0x01 | 0x00 |
| 8 | 0x0347 | 0x00 | 0x00 | 0xB0 | 0x00 |
| 9 | 0x0348 | 0x11 | 0x11 | 0x0E | 0x11 |
| 10 | 0x0349 | 0xFF | 0xFF | 0xFF | 0xFF |
| 11 | 0x034A | 0x0A | 0x0A | 0x08 | 0x0A |
| 12 | 0x034B | 0x1F | 0x1F | 0x6F | 0x1F |
| 13 | 0x0220 | 0x62 | 0x62 | 0x62 | 0x01 |
| 14 | 0x0222 | 0x01 | 0x01 | 0x01 | 0x04 |
| 15 | 0x0900 | 0x00 | 0x01 | 0x01 | 0x00 |
| 16 | 0x0901 | 0x11 | 0x22 | 0x22 | 0x11 |
| 17 | 0x0902 | 0x0A | 0x08 | 0x08 | 0x0A |
| 18 | 0x3200 | 0x01 | 0x41 | 0x41 | 0x01 |
| 19 | 0x3201 | 0x01 | 0x41 | 0x41 | 0x01 |
| 20 | 0x32D5 | 0x01 | 0x00 | 0x00 | 0x00 |
| 21 | 0x32D6 | 0x00 | 0x00 | 0x00 | 0x00 |
| 22 | 0x32DB | 0x01 | 0x01 | 0x01 | 0x01 |
| 23 | 0x32DF | 0x00 | 0x00 | 0x01 | 0x00 |
| 24 | 0x350C | 0x00 | 0x00 | 0x00 | 0x00 |
| 25 | 0x350D | 0x00 | 0x00 | 0x00 | 0x00 |
| 26 | 0x0408 | 0x00 | 0x00 | 0x00 | 0x00 |
| 27 | 0x0409 | 0x00 | 0x00 | 0x00 | 0x00 |
| 28 | 0x040A | 0x00 | 0x00 | 0x00 | 0x00 |
| 29 | 0x040B | 0x00 | 0x00 | 0x00 | 0x00 |
| 30 | 0x040C | 0x12 | 0x09 | 0x06 | 0x09 |
| 31 | 0x040D | 0x00 | 0x00 | 0x00 | 0x00 |
| 32 | 0x040E | 0x0A | 0x05 | 0x03 | 0x05 |
| 33 | 0x040F | 0x20 | 0x10 | 0x60 | 0x10 |
| 34 | 0x034C | 0x12 | 0x09 | 0x06 | 0x09 |
| 35 | 0x034D | 0x00 | 0x00 | 0x00 | 0x00 |
| 36 | 0x034E | 0x0A | 0x05 | 0x03 | 0x05 |
| 37 | 0x034F | 0x20 | 0x10 | 0x60 | 0x10 |
| 38 | 0x0301 | 0x05 | 0x05 | 0x05 | 0x05 |
| 39 | 0x0303 | 0x02 | 0x02 | 0x02 | 0x02 |
| 40 | 0x0305 | 0x02 | 0x02 | 0x02 | 0x02 |
| 41 | 0x0306 | 0x00 | 0x00 | 0x00 | 0x00 |
| 42 | 0x0307 | 0x7C | 0x7A | 0x76 | 0xA2 |
| 43 | 0x030B | 0x02 | 0x02 | 0x02 | 0x02 |
| 44 | 0x030D | 0x04 | 0x04 | 0x04 | 0x04 |
| 45 | 0x0310 | 0x01 | 0x01 | 0x01 | 0x01 |
| 46 | 0x3CA0 | 0x00 | 0x00 | 0x00 | 0x00 |
| 47 | 0x3CA1 | 0x64 | 0x3C | 0x3C | 0x00 |
| 48 | 0x3CA4 | 0x00 | 0x00 | 0x01 | 0x00 |
| 49 | 0x3CA5 | 0x00 | 0x3C | 0x5E | 0x00 |
| 50 | 0x3CA6 | 0x00 | 0x00 | 0x00 | 0x00 |
| 51 | 0x3CA7 | 0x00 | 0x00 | 0x00 | 0x28 |
| 52 | 0x3CAA | 0x00 | 0x00 | 0x00 | 0x00 |
| 53 | 0x3CAB | 0x00 | 0x00 | 0x00 | 0x00 |
| 54 | 0x3CB8 | 0x00 | 0x00 | 0x00 | 0x00 |
| 55 | 0x3CB9 | 0x08 | 0x1C | 0x0C | 0x30 |
| 56 | 0x3CBA | 0x00 | 0x00 | 0x00 | 0x00 |
| 57 | 0x3CBB | 0x00 | 0x08 | 0x04 | 0x00 |
| 58 | 0x3CBC | 0x00 | 0x00 | 0x00 | 0x00 |
| 59 | 0x3CBD | 0x3C | 0x1E | 0x1E | 0x32 |
| 60 | 0x3CBE | 0x00 | 0x00 | 0x00 | 0x00 |
| 61 | 0x3CBF | 0x00 | 0x0A | 0x05 | 0x00 |
| 62 | 0x0202 | 0x0A | 0x05 | 0x04 | 0x0A |
| 63 | 0x0203 | 0x29 | 0x08 | 0x86 | 0x2B |
| 64 | 0x0224 | 0x01 | 0x01 | 0x01 | 0x0A |
| 65 | 0x0225 | 0xF4 | 0xF4 | 0xF4 | 0x2B |
| 66 | 0x3116 | 0x01 | 0x01 | 0x01 | 0x0A |
| 67 | 0x3117 | 0xF4 | 0xF4 | 0xF4 | 0x2B |
| 68 | 0x0204 | 0x00 | 0x00 | 0x00 | 0x00 |
| 69 | 0x0205 | 0x00 | 0x70 | 0x70 | 0x00 |
| 70 | 0x0216 | 0x00 | 0x00 | 0x00 | 0x00 |
| 71 | 0x0217 | 0x00 | 0x70 | 0x70 | 0x00 |
| 72 | 0x0218 | 0x01 | 0x01 | 0x01 | 0x01 |
| 73 | 0x0219 | 0x00 | 0x00 | 0x00 | 0x00 |
| 74 | 0x020E | 0x01 | 0x01 | 0x01 | 0x01 |
| 75 | 0x020F | 0x00 | 0x00 | 0x00 | 0x00 |
| 76 | 0x3118 | 0x00 | 0x00 | 0x00 | 0x00 |
| 77 | 0x3119 | 0x00 | 0x70 | 0x70 | 0x00 |
| 78 | 0x311A | 0x01 | 0x01 | 0x01 | 0x01 |
| 79 | 0x311B | 0x00 | 0x00 | 0x00 | 0x00 |
| 80 | 0x341A | 0x00 | 0x00 | 0x00 | 0x00 |
| 81 | 0x341B | 0x00 | 0x00 | 0x00 | 0x00 |
| 82 | 0x341C | 0x00 | 0x00 | 0x00 | 0x00 |
| 83 | 0x341D | 0x00 | 0x00 | 0x00 | 0x00 |
| 84 | 0x341E | 0x01 | 0x00 | 0x00 | 0x00 |
| 85 | 0x341F | 0x20 | 0x90 | 0x60 | 0x90 |
| 86 | 0x3420 | 0x00 | 0x00 | 0x00 | 0x00 |
| 87 | 0x3421 | 0xD8 | 0x6C | 0x48 | 0x6C |
| 88 | 0x3360 | (not written) | (not written) | (not written) | 0x01 |
| 89 | 0x3361 | (not written) | (not written) | (not written) | 0x01 |
| 90 | 0x3366 | 0x00 | 0x00 | 0x00 | 0x09 |
| 91 | 0x3367 | 0x00 | 0x00 | 0x00 | 0x00 |
| 92 | 0x3368 | 0x00 | 0x00 | 0x00 | 0x05 |
| 93 | 0x3369 | 0x00 | 0x00 | 0x00 | 0x10 |

## Appendix B: Common registers (write top to bottom, once per power-up)

| # | Register | Value |
|---|---|---|
| 1 | 0x0100 | 0x00 |
| 2 | 0x0136 | 0x18 |
| 3 | 0x0137 | 0x00 |
| 4 | 0x33F0 | 0x02 |
| 5 | 0x33F1 | 0x05 |
| 6 | 0x3062 | 0x00 |
| 7 | 0x3063 | 0x12 |
| 8 | 0x3068 | 0x00 |
| 9 | 0x3069 | 0x12 |
| 10 | 0x306A | 0x00 |
| 11 | 0x306B | 0x30 |
| 12 | 0x3076 | 0x00 |
| 13 | 0x3077 | 0x30 |
| 14 | 0x3078 | 0x00 |
| 15 | 0x3079 | 0x30 |
| 16 | 0x5E54 | 0x0C |
| 17 | 0x6E44 | 0x00 |
| 18 | 0xB0B6 | 0x01 |
| 19 | 0xE829 | 0x00 |
| 20 | 0xF001 | 0x08 |
| 21 | 0xF003 | 0x08 |
| 22 | 0xF00D | 0x10 |
| 23 | 0xF00F | 0x10 |
| 24 | 0xF031 | 0x08 |
| 25 | 0xF033 | 0x08 |
| 26 | 0xF03D | 0x10 |
| 27 | 0xF03F | 0x10 |
| 28 | 0x0112 | 0x0A |
| 29 | 0x0113 | 0x0A |
| 30 | 0x0114 | 0x01 |
| 31 | 0x0B8E | 0x01 |
| 32 | 0x0B8F | 0x00 |
| 33 | 0x0B94 | 0x01 |
| 34 | 0x0B95 | 0x00 |
| 35 | 0x3400 | 0x01 |
| 36 | 0x3478 | 0x01 |
| 37 | 0x3479 | 0x1C |
| 38 | 0x3091 | 0x01 |
| 39 | 0x3092 | 0x00 |
| 40 | 0x3419 | 0x00 |
| 41 | 0xBCF1 | 0x02 |
| 42 | 0x3094 | 0x01 |
| 43 | 0x3095 | 0x01 |
| 44 | 0x3362 | 0x00 |
| 45 | 0x3363 | 0x00 |
| 46 | 0x3364 | 0x00 |
| 47 | 0x3365 | 0x00 |
| 48 | 0x0138 | 0x01 |
| 49 | 0x3220 | 0x01 |

## Appendix C: How the bus traces were taken

- **When and with what:** 2026-11-27, Camera Module 3 Wide, Raspberry Pi OS with kernel 6.18.34+rpt-rpi-v8 (aarch64), rpicam-apps v1.12.0, libcamera v0.7.1+rpt20260609.
- **Method:** the kernel's I2C trace events (tracefs, `events/i2c`), filtered to the camera bus with `adapter_nr==10`. No extra hardware is needed.
- **One trace per mode.** The trace buffer was cleared, tracing turned on, the camera run for 2 s, and the buffer saved:

| Mode | Command | Sensor format libcamera reported |
|---|---|---|
| 4608x2592 | `rpicam-hello -n -t 2000 --viewfinder-mode 4608:2592` | 4608x2592-SBGGR10_1X10 |
| 2304x1296 | `rpicam-hello -n -t 2000 --mode 2304:1296` | 2304x1296-SBGGR10_1X10 |
| 1536x864 | `rpicam-hello -n -t 2000 --viewfinder-mode 1536:864` | 1536x864-SBGGR10_1X10 |
| HDR 2304x1296 | `rpicam-hello -n -t 2000 --hdr sensor` | 2304x1296-SBGGR10_1X10 |

- **What a trace holds.** Each write to address 0x1A is one line with the two address bytes and the data. Up to stream start the order is the same in all four traces:
  1. the 49 common writes of appendix B
  2. a read of 0x7B10, which returned 0x40 in the first trace after power-up and 0x4C in the later ones; the 108 PDAF gain writes followed only in the first
  3. the mode writes of appendix A (91 rows, 93 for HDR)
  4. 0x030E/0x030F = 0x01/0x2C
  5. 0xC428 = 0x01, or 0xC429 = 0x02 then 0xC428 = 0x00 in the 4608x2592 trace
  6. the controls of section 4, then 0x0100 = 0x01
- **Not captured:** the ID reads at power-up, and link frequencies other than 450 MHz.

## Open questions

1. **Power enable path on the Pi 3.** The sensor and the VCM share one supply, `cam1_reg`, which is firmware expander GPIO 5 (CAM_GPIO0) on the Pi 3. There is no separate XCLR. Timing: hold the line low for at least 30 ms, raise it, and wait 100 ms before I2C (section 2). See the platform spec.
2. **PDAF gain condition.** In the traces the PDAF gains are written only when 0x7B10 reads 0x40. Whether other values mean factory-calibrated OTP gains is not stated.
3. **Register semantics** of the manufacturer-specific entries (0x3xxx, 0xBxxx, 0xExxx, 0xFxxx) are unknown. Treat them as opaque.
4. **Notify-gains format.** 0x0B90/0x0B92 take 0x0100 = 1.0 (U8.8 assumed). Whether the sensor needs them before stream start in full-resolution mode, or only for re-mosaic quality, is unknown.
5. **Embedded data on Pi 3 Unicam.** Unicam is set up for 2 embedded lines (EDL = 2). Whether the PDAF and AE-histogram lines (lines 3–5) actually reach memory is open. See the Unicam spec.
6. **Frame-length entry in the mode tables.** The tables carry an initial 0x0340/0x0341 (e.g. 0x0538 for binned), but it is always written again with height + vblank from the controls (appendix C, step 6). A minimal implementation can simply write its own frame length after the table.
7. **Exposure step in binned modes** is 2 lines (4 lines minimum). The AROS driver rounds odd values down; the sensor's behaviour with odd values is unknown.
