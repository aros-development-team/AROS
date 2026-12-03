# Raspberry Pi 3 / 3B+ camera connector: platform specification

## Sources studied

- github.com/raspberrypi/linux, branch `rpi-6.12.y`, commit `ab4372076bb840600e522ae776887ae2bc488fa6` (2026-11-09):
  - Device trees:
    - `arch/arm/boot/dts/broadcom/bcm2710-rpi-3-b.dts`, `bcm2710-rpi-3-b-plus.dts`, `bcm2710.dtsi`, `bcm2837.dtsi`, `bcm283x.dtsi`, `bcm2835-common.dtsi`, `bcm2835-rpi.dtsi`, `bcm270x.dtsi`, `bcm270x-rpi.dtsi`, `bcm2708-rpi.dtsi`, `bcm2709-rpi.dtsi`
    - `bcm283x-rpi-csi1-2lane.dtsi`, `bcm283x-rpi-i2c0mux_0_44.dtsi`, `bcm283x-rpi-i2c0mux_0_28.dtsi`
    - `arch/arm/boot/dts/overlays/imx708-overlay.dts`, `imx708.dtsi`, `overlays/README`
  - `drivers/gpio/gpio-raspberrypi-exp.c` (firmware GPIO expander)
  - `drivers/i2c/busses/i2c-bcm2835.c` (BSC controller, repeated-start note only)
  - `drivers/pmdomain/bcm/raspberrypi-power.c`, `drivers/clk/bcm/clk-raspberrypi.c`, `include/soc/bcm2835/raspberrypi-firmware.h`, `include/dt-bindings/power/raspberrypi-power.h`
  - Kconfig help of `drivers/media/platform/bcm2835` and `.../broadcom`
- This document contains **no source code**. Deductions are marked **(inference)**.

## 1. Signals on the 15-pin camera connector (Pi 3 B and B+)

| Function | SoC resource | Pins / IDs | Notes |
|---|---|---|---|
| CSI-2 | Unicam 1 (CSI1), 2 data lanes + clock | dedicated D-PHY pins | See unicam-spec.md |
| Camera I2C (SDA0 / SCL0) | **BSC0** controller ("i2c0"), bus 0x7E205000 = ARM 0x3F205000, VC IRQ 53 (shared with the other BSCs) | **GPIO 44 = SDA, GPIO 45 = SCL, function ALT1** | Board GPIO names: 44 "SDA0", 45 "SCL0" |
| Power enable (CAM_GPIO0) | **Firmware-owned GPIO expander, line 5** | not an ARM GPIO | Drives the module's regulator enable. Active high. |
| CAM_GPIO1 (LED on older modules) | expander line 6 | | Not used by the IMX708 overlay |

The same BSC0 block is also routed to **GPIO 0/1 (ALT0)**, the HAT ID EEPROM pins "ID_SDA / ID_SCL". On the Pi 3, BSC0 is shared between those two pin pairs with a pin mux.

### 1.1 The I2C pin mux (no external mux chip)

- There is **no I2C multiplexer chip**. The DT models a pinctrl mux (`i2c-mux-pinctrl`, node `i2c0mux`) on BSC0 with two child buses:
  - child 0 ("i2c0"): BSC0 on GPIO 0/1 (ALT0)
  - child 1 ("i2c_csi_dsi"): BSC0 on **GPIO 44/45 (ALT1)** on Pi 3 B and B+ (from `bcm283x-rpi-i2c0mux_0_44.dtsi`). Some other boards use GPIO 28/29 ALT0 instead.
- To talk to the camera:
  1. Set GPIO 44/45 to ALT1.
  2. Set GPIO 0/1 to something other than ALT0 (input) so BSC0 does not drive both pin pairs. **(inference: the mux driver only ever selects one pinctrl state at a time.)**
- Bus speed in the DT: **100 kHz** (`i2c0if` clock-frequency 100000). The overlay README calls this bus "i2c_vc" or "i2c_csi_dsi".
- Devices on the camera bus with an IMX708 module:
  - 0x1A: sensor
  - 0x0C: DW9817 focus lens
- **Repeated start on BSC.**
  - The IMX708 driver reads registers with a write-then-read in one transfer.
  - The BCM2835 BSC has no explicit repeated-start command. The Linux driver makes one by:
    1. starting the write without pre-filling the FIFO;
    2. waiting until the controller reports the transfer active (TA, or the TXW interrupt);
    3. at that point, programming the read and setting START again.
  - The BCM2835 peripherals datasheet describes this technique for 10-bit addressing.
  - A plain STOP between the address write and the read is very likely also accepted by the sensor. **(inference)**

## 2. Camera power control on the Pi 3 (the important part)

- The camera supply enable is **not an ARM GPIO** on the Pi 3 or Pi 3B+. It is line **5 of the firmware GPIO expander** (named "CAM_GPIO0" in the DT), and it is controlled only through VideoCore mailbox property tags.
  - The board DT points the `cam1_reg` fixed regulator's enable at `expgpio 5`, active high.
  - The overlay gives the regulator a startup delay of **70 ms** and a minimum off-to-on time of **30 ms**.
- The expander is driven with the mailbox property channel (channel 8). Expander line *n* is addressed as GPIO number **128 + n**, so CAM_GPIO0 = **133**.

| Operation | Tag | Request words | Response |
|---|---|---|---|
| Set output state | 0x00038041 SET_GPIO_STATE | {gpio = 133, state = 0 or 1} | first word becomes 0 on success |
| Get state | 0x00030041 GET_GPIO_STATE | {gpio = 133, state (ignored)} | {0, state} |
| Configure as output | 0x00038043 SET_GPIO_CONFIG | {gpio = 133, direction = 1 (out), polarity, term_en = 0, term_pull_up = 0, initial state} | first word 0 on success |
| Read configuration | 0x00030043 GET_GPIO_CONFIG | {gpio = 133, …} | {0, direction, polarity, term_en, term_pull_up} |

- The Linux expander driver reads the current polarity with GET_GPIO_CONFIG first and keeps it when setting direction. A non-zero first word in the response means failure.
- The Linux fixed-regulator driver uses the line as an active-high enable: 1 = camera powered.
- Because the regulator core enforces the delays, the camera is fully powered **70 ms** after the enable goes high. The IMX708 then needs another **8 ms** before it may leave standby. Its I2C ID register is readable after about 600 µs.
- The base DT keeps the regulator node always enabled, because the DT comment says taking it away at runtime is unsafe. It is enabled and disabled through use counts as the sensor and lens power up and down.
- **Who else drives the line:**
  - With the firmware camera stack disabled (the normal libcamera setup), the firmware does not toggle CAM_GPIO0 by itself. **(inference)**
  - The firmware does probe the camera at boot when `camera_auto_detect=1`, and it may power the module for that probe. The state left at hand-over is unknown (see the open questions).

## 3. Clocks and power domains for capture (summary; details in unicam-spec.md)

| Resource | How | Value |
|---|---|---|
| Unicam1 power domain | mailbox tag 0x00038030 SET_DOMAIN_STATE {domain 14, state} | on before use, off after |
| VPU / core clock | mailbox tag 0x00038002 SET_CLOCK_RATE {id 4, rate, 0} | at least 250 MHz while capturing |
| Unicam lp clock | CPRMAN CM_CAM1CTL / CM_CAM1DIV (bus 0x7E101048 / 0x7E10104C) | 100 MHz |
| Sensor INCK | crystal on the camera module | 24 MHz, nothing to do |

## 4. config.txt for an ARM-driven camera

From the overlay and README:

- `camera_auto_detect=1`
  - The firmware detects the module and applies the matching overlay (`imx708` for Camera Module 3).
  - Equivalent manual setting: `camera_auto_detect=0` plus `dtoverlay=imx708`.
  - Overlay parameters:
    - `rotation` (default 180)
    - `orientation` (default 2, external)
    - `vcm` (default on; `vcm=off` drops the lens node)
    - `media-controller` (default on; off selects the legacy, non-MC Linux driver, irrelevant to AROS)
    - `link-frequency` (450000000 default, or 447000000 / 453000000)
    - `cam0` (only for Compute Modules)
- **Do not set `start_x=1`.** That selects the firmware's legacy camera stack, which owns Unicam, I2C0 and the camera GPIOs. The Kconfig help states that the firmware camera stack and an ARM Unicam driver are mutually exclusive: the firmware disables its own use of Unicam when it sees an enabled DT node for it. **(inference: start_x / the legacy stack is what must stay off.)**
- **Do not set `dtparam=i2c_vc=on`, and do not use `dtoverlay=i2c0`.** The README warns that i2c_vc interferes with the camera, and that the i2c0 overlay disables the camera/display I2C mux.
- `gpu_mem`: no value is stated in the sources.
  - The ISP (vc.ril.isp) runs on the VPU and needs working memory from the GPU heap.
  - The camera image buffers are ARM memory imported into the VPU, so they do not come from gpu_mem.
  - Raspberry Pi OS defaults work with libcamera on a Pi 3. The exact minimum is not in these sources. **(inference)**
- What the overlay changes in the firmware DT:
  - csi1 status okay, with a port endpoint: clock lane 0, data lanes 1–2, non-continuous clock.
  - i2c0if and i2c0mux status okay.
  - cam1_clk 24 MHz; cam1_reg 2.7 V, delays as above.
  - Nodes for the sensor (0x1A) and the lens (0x0C) on the i2c_csi_dsi bus.
- **What the firmware must not be doing at the same time:**
  - running the legacy camera stack (MMAL `ril.camera`), which needs start_x
  - using BSC0 on GPIO 44/45: the firmware uses this bus for camera detection at boot and for the legacy stack
  - toggling CAM_GPIO0
  - using Unicam1
  - The ISP component (`ril.isp`) is fine to use; it does not touch Unicam.

## 5. CSI-2 link constraints on the Pi 3

- Only **2 data lanes** reach the camera connector on the Pi 3 B/B+. The DT sets CSI1 to 2 lanes for this board; CSI1 on other boards defaults to 4.
- The IMX708 driver supports only 2 lanes and fixed link frequencies of 447 / 450 / 453 MHz (894–906 Mbit/s per lane, about 1.8 Gbit/s total).
- No upper link-rate limit for the Pi 3 Unicam appears in these sources.
- The only Unicam-side rate requirement in the sources is the VPU clock of at least 250 MHz, which avoids input FIFO overflow.
- Image line stride is limited to 65504 bytes. All IMX708 modes are far below that: at most 5760 bytes per line packed.

## 6. Bring-up checklist (derived; inference where not stated above)

1. Firmware hand-off: config.txt has `camera_auto_detect=1` (or `dtoverlay=imx708`) and no `start_x`.
2. Mailbox: expander GPIO 133 configured as output and set to 1. Wait at least 78 ms.
3. GPIO 44/45 to ALT1; GPIO 0/1 not ALT0. BSC0 at 100 kHz.
4. Read sensor 0x0016 (expect 0x0708) and 0x0000 (module variant). Activate the lens at 0x0C (CTL = 0).
5. Power domain 14 on; VPU clock minimum 250 MHz; CAM1 clock 100 MHz.
6. Allocate capture buffers from ARM RAM below 1 GB, physically contiguous, stride a multiple of 32. Program them as phys | 0xC0000000.
7. Unicam start sequence, then the sensor stream-on sequence.

## Open questions

1. **Hand-over state of CAM_GPIO0.** After the firmware's `camera_auto_detect` probe, is the camera left powered or off? An implementer should explicitly drive 133 low for at least 30 ms, then high, to get a clean power cycle.
2. **Does the firmware keep using BSC0 after boot** (e.g. for its HAT EEPROM or display detection) when the camera overlay is active? The README warns about contention with i2c_vc. Whether the firmware touches the bus after hand-over is not stated.
3. **Firmware hands-off without the DT.** The firmware decides based on the DT it loads. If AROS ignores the DT, the firmware's view is unchanged, but this relies on config.txt alone. Not verified.
4. **gpu_mem minimum for vc.ril.isp** at 4608 × 2592 input is not in the sources.
5. **Pi 3B vs 3B+ differences.** Camera signals are identical per the DTs (both use the GPIO 44/45 mux and expander line 5). The expander's other lines differ (LEDs, HDMI HPD), but none of that matters for the camera.
6. **Expander GPIO base 128.** This is the firmware convention used by the Linux driver; firmware versions without it are not considered.
