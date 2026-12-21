# VideoCore ISP over MMAL (component "ril.isp" / "vc.ril.isp"): usage specification

## Sources studied

- github.com/raspberrypi/linux, branch `rpi-6.12.y`, commit `ab4372076bb840600e522ae776887ae2bc488fa6` (2026-11-09):
  - `drivers/staging/vc04_services/bcm2835-isp/bcm2835-v4l2-isp.c`, `bcm2835-isp-fmts.h`, `bcm2835-isp-ctrls.h` (GPL-2.0)
  - `include/uapi/linux/bcm2835-isp.h`. **Dual-licensed "GPL-2.0+ WITH Linux-syscall-note OR BSD-3-Clause"**, so it may be used directly under BSD-3-Clause. It defines the parameter structures and the statistics layout.
  - `drivers/staging/vc04_services/vchiq-mmal/mmal-vchiq.c`, `mmal-parameters.h` (behaviour only)
  - `drivers/staging/vc04_services/vc-sm-cma/vc_sm.c`, `vc_sm_defs.h`, `vc_sm_cma_vchi.c` (shared-memory import, behaviour only)
- github.com/raspberrypi/userland (BSD-3-Clause), commit `a54a0dbb2b8dcf9bafdddfc9a9374fb51d97e976`: `interface/mmal/mmal_parameters_camera.h`, `mmal_parameters_common.h`, `mmal_encodings.h`. These give identifiers and structure definitions.
- libcamera (BSD-2-Clause), commit `8e97c291de9de5fefb86a434f532194ce9f419d7`: `src/libcamera/pipeline/rpi/vc4/vc4.cpp`, `src/ipa/rpi/vc4/vc4.cpp`, `src/ipa/rpi/vc4/data/imx708*.json`. These show how the controls are driven per frame and contain the tuning data.
- This document contains **no source code**. Deductions are marked **(inference)**.

## 1. Component and ports

- The driver creates one MMAL component named **"ril.isp"**. The userland MMAL API uses "vc.ril.isp"; there the "vc." prefix selects the VideoCore back-end and is not part of the firmware name. **(inference)**
- The Linux driver creates two independent instances, each with its own MMAL connection and component.
- The driver requires the component to report at least **1 input and 3 outputs**:

| MMAL port | Role | V4L2 side | Formats |
|---|---|---|---|
| input[0] | Bayer (or YUV / RGB) frame in | "output" node | Bayer and others, see section 2 |
| output[0] | Main image output, full resolution | "capture" node 0 | YUV / RGB |
| output[1] | Second ("low-res") image output | "capture" node 1 | YUV / RGB |
| output[2] | Statistics | "stats" meta node | MMAL_ENCODING_BRCM_STATS ('STAT') |

- All controls (ISP parameters) and the input crop are set **on input[0]**.
- The driver asks every port for its supported encodings with **MMAL_PARAMETER_SUPPORTED_ENCODINGS** (0x0001), allowing up to 70 entries. The input currently advertises 62. Only those encodings are offered.

## 2. Formats

Format facts the driver uses:
- Bytes-per-line alignment.
- The "size ×2" multiplier: image size = stride × height × multiplier / 2.
- 24-bit RGB is special: the GPU aligns it to a multiple of **32 pixels**, not bytes, so stride = round-up(width, 32) × 3.

| Encoding (userland identifier) | Bits/px | Stride alignment | Size multiplier | Use |
|---|---|---|---|---|
| MMAL_ENCODING_I420 | 8 | 64 | ×1.5 | output |
| MMAL_ENCODING_YV12 | 8 | 64 | ×1.5 | output |
| MMAL_ENCODING_NV12 / NV21 | 8 | 32 | ×1.5 | output |
| MMAL_ENCODING_YUYV / UYVY / YVYU / VYUY | 16 | 64 | ×1 | output |
| MMAL_ENCODING_RGB24 / BGR24 | 24 | 32 pixels | ×1 | output |
| MMAL_ENCODING_RGB16 (RGB565) | 16 | 32 | ×1 | output |
| MMAL_ENCODING_BGRA / RGBA (32-bit with unused alpha) | 32 | 64 | ×1 | output |
| MMAL_ENCODING_BAYER_S{RGGB,BGGR,GRBG,GBRG}8 | 8 | 32 | ×1 | input |
| MMAL_ENCODING_BAYER_S…10P (CSI-2 packed RAW10; e.g. SRGGB10P = 'pRAA') | 10 | 32 | ×1 | input (what Unicam produces) |
| MMAL_ENCODING_BAYER_S…12P / …14P | 12 / 14 | 32 | ×1 | input |
| MMAL_ENCODING_BAYER_S…10 / …12 / …14 / …16 (unpacked, 16-bit containers) | 16 | 32 | ×1 | input |
| MMAL_ENCODING_GREY, Y10P, Y12P, Y14P, Y16, Y10, Y12, Y14 | various | 32 | ×1 | mono |
| MMAL_ENCODING_BRCM_STATS | n/a | n/a | n/a | stats output; buffer size = the port's recommended size |

Image sizes run from 64 to 16384 pixels in each dimension.

**Port format programming** (for every image port):
- encoding = the MMAL fourcc
- video width = **stride in bytes × 8 / bits per pixel**, so the stride is given to the firmware as a width in pixels
- video height = image height
- crop = (0, 0, real width, real height)
- colour space as below

After the format is committed (MMAL port-format-commit), the driver checks that its computed buffer size is at least the port's reported minimum buffer size.

**Colour space** (es.video.color_space):

| Image colour space | MMAL value |
|---|---|
| JPEG / full-range | MMAL_COLOR_SPACE_JPEG_JFIF |
| BT.601 (SMPTE170M) | ITUR_BT601 |
| BT.709 | ITUR_BT709 |
| SMPTE240M | SMPTE240M |
| BT470 M / BG | BT470_2_M / BT470_2_BG |
| sRGB and default | MMAL_COLOR_SPACE_UNKNOWN; per the driver, the firmware handles sRGB correctly when given "unknown" |

- When both outputs are used, give them the same colour space. The ISP generates sRGB on output 0 and the YCbCr variant on output 1.
- For the IMX708 input: 2304 × 1296 RAW10 packed has stride 2880 bytes. The port width becomes 2880 × 8 / 10 = 2304, height 1296, crop 2304 × 1296. The encoding follows the Bayer order (BGGR10P with both flips on, see imx708-spec.md).

**Input crop:**
- MMAL_PARAMETER_CROP (0x10055) on input[0], with a rectangle {x, y, width, height}.
- The driver clamps the rectangle to the input size and to at least 64 × 64.
- libcamera uses it to fix the aspect ratio and for digital zoom.

## 3. Parameters the driver sets

All are MMAL port parameter-set calls on **input[0]**. The driver states that the firmware applies them on a frame boundary, so they may be sent at any time.

The IDs below are computed from the BSD userland enumeration (camera group base 0x10000). The payload structures match the BSD userland structures named, and also the BSD-licensed `bcm2835-isp.h` structures, which are laid out to match.

| Function | Parameter (userland name) | ID | Payload |
|---|---|---|---|
| Zero-copy buffers (every port) | MMAL_PARAMETER_ZERO_COPY | 0x0004 | boolean 1 |
| Supported encodings (get, every port) | MMAL_PARAMETER_SUPPORTED_ENCODINGS | 0x0001 | array of fourccs |
| White-balance gains | MMAL_PARAMETER_CUSTOM_AWB_GAINS | 0x10044 | r_gain and b_gain as rationals; driver uses denominator 1000 (value 1000 = ×1.0) |
| Digital gain | MMAL_PARAMETER_DIGITAL_GAIN | 0x1005A | rational, denominator 1000 |
| Colour correction matrix | MMAL_PARAMETER_CUSTOM_CCM | 0x10058 | enabled flag; 3×3 rationals (signed numerator, unsigned denominator); 3 signed offsets |
| Lens shading | MMAL_PARAMETER_LENS_SHADING_OVERRIDE | 0x10052 | V2 layout (MMAL_PARAMETER_LENS_SHADING_V2_T): enabled, grid cell size (16/32/64/128/256), grid width, grid stride, grid height, **VideoCore memory handle of the table**, ref transform (0), corner-sampled flag, gain format (enum, e.g. u4.10) |
| Black level | MMAL_PARAMETER_BLACK_LEVEL | 0x10053 | enabled, 16-bit black level for R, G, B, 2 bytes padding |
| Green equalisation | MMAL_PARAMETER_GREEN_EQ (kernel name "GEQ") | 0x1005D | enabled, offset, slope (rational) |
| Gamma | MMAL_PARAMETER_GAMMA | 0x1005F | enabled, 33 X points, 33 Y points, all 16-bit scaled |
| Denoise (Bayer) | MMAL_PARAMETER_DENOISE | 0x1005B | enabled, constant, slope (rational), strength (rational 0…1) |
| Colour denoise | MMAL_PARAMETER_CDN | 0x10060 | enabled, mode (0 fast, 1 high quality) |
| Sharpen | MMAL_PARAMETER_SHARPEN | 0x1005C | enabled, threshold, strength, limit (rationals) |
| Defective pixel correction | MMAL_PARAMETER_DPC | 0x1005E | enabled, strength (0 off, 1 normal, 2 strong) |
| Input crop | MMAL_PARAMETER_CROP | 0x10055 | rectangle |

Notes:
- **Black level** for IMX708 in the libcamera tuning is 4096 on a 16-bit scale, i.e. 64 at 10 bits.
- **Lens shading table memory:**
  - The table is a separate buffer in ARM memory. It must be given to the VPU as a VideoCore memory handle (section 5).
  - The handle goes in the parameter. The firmware keeps a reference to it.
  - When the ISP is stopped, the driver sends the parameter again with every field zero except grid cell size 16 (the firmware rejects an invalid cell size), which releases the firmware's reference.
  - The table layout (channel order, sizes) is defined by libcamera's vc4 IPA (`applyLS` in `src/ipa/rpi/vc4/vc4.cpp`, BSD).
- **libcamera notes (BSD; inference about required usage):**
  - Fast colour denoise (CDN mode 0) needs output[1] enabled as YUV420 at a quarter of output[0]'s size, at most 1200 pixels on the long side. libcamera configures output[1] internally when the application does not use it.
  - output[0] must always be enabled for statistics to be produced; libcamera enables it at a small size if nobody asked for it.
  - libcamera applies the full set of controls each frame from its IPA: AWB gains, digital gain, CCM, gamma, black level, GEQ, denoise, CDN, sharpen, DPC, lens shading. Tuning values for IMX708 are in `src/ipa/rpi/vc4/data/imx708.json`.
- The ISP does **no auto-exposure and no AWB by itself**. The host computes gains from the statistics and writes them to the sensor (exposure, analogue gain) and to the ISP (AWB gains, digital gain). **(inference from the design: the driver only passes parameters through.)**

## 4. Statistics buffer layout (output[2])

The layout comes from `bcm2835-isp.h` (BSD-3 alternative licence). All fields are little-endian. The firmware maps its hardware statistics into this structure; it is not the raw hardware format.

| Field | Type | Count | Notes |
|---|---|---|---|
| version | u32 | 1 | structure version |
| size | u32 | 1 | structure size in bytes |
| hist | histogram block | 2 | each block: R, G (combined greens) and B arrays of 128 × u32 bins |
| awb_stats | region | 16 × 12 = 192 | AWB grid |
| floating_stats | region | 16 | regions placed by the host (inference: placement is firmware-default unless configured; no parameter for it is set by the driver) |
| agc_stats | region | 16 | AGC regions |
| focus_stats | focus | 12 | contrast autofocus regions |

- **Region** record: counted (u32, number of 2×2 Bayer quads used), not-counted (u32), then r_sum, g_sum, b_sum (u64 each). 32 bytes.
- **Focus** record: contrast values as a 2×2 array of u64 (first index: below / above a preset threshold; second index: filter 1 / filter 2), then a matching 2×2 array of u32 pixel counts.
- Size check **(inference, assuming natural alignment)**:
  - 8 (version + size) + 2 × 1536 (histograms) + 224 × 32 (regions) + 12 × 48 (focus) = 10,824 bytes.
  - The port's recommended buffer size is authoritative.

## 5. Buffers and zero-copy (what the MMAL client must support)

- The driver turns on **MMAL_PARAMETER_ZERO_COPY** on every port before setting the format.
- In zero-copy mode the buffer-header "data" field in each buffer-from-host message is a **VideoCore memory handle**, not an ARM address. No VCHIQ bulk transfer of pixel data happens.
- The handle is obtained from the VideoCore shared-memory service:
  - VCHIQ service fourcc **'SMEM'**, protocol version 2.
  - Message **IMPORT** (type index 8 in the service's enumeration), carrying:
    - memory type: non-cached = 1
    - the buffer's **bus address**, which the driver forces into the uncached alias 0xC0000000 | phys. Addresses already in the 0x8… alias are also accepted.
    - size
    - a 32-bit host cookie ("kernel id")
    - an allocator id
    - a 32-byte name
  - The reply carries a transaction id and a **resource handle**. That handle is what goes into the MMAL buffer header.
- With protocol version 2, the VPU later sends a **RELEASED** message (with address, size, cookie, handle) when it has dropped its last reference. The host must not free the memory before that.
  - The client announces version 2 with a CLIENT_VERSION message (type index 9).
  - Version 2 clients must also answer VC_MEM_REQUEST messages.
  - Version 0/1 needs neither. **(inference: a minimal client might announce version 1 and keep buffers until the component is torn down.)**
- Freeing a handle: message FREE (type index 4) with {handle, memory}.
- Every message to the service starts with a header of {type, transaction id}. The host keeps bit 31 of its transaction ids clear. Messages from the VPU with bit 31 set in the transaction-id word are asynchronous VPU commands (RELEASED, VC_MEM_REQUEST), not replies.
- Buffers must be physically contiguous. Use ARM memory below 1 GB, so it can be expressed as a 0xC0000000 bus alias.
- The lens-shading table needs the same import, even if image buffers are passed differently.
- Non-zero-copy operation (data carried in the VCHIQ bulk channel) is the MMAL default. The ISP driver never uses it. Whether ril.isp works with it is not stated (see the open questions).

## 6. Life cycle and per-frame flow (driver behaviour, in order)

**Set-up:**
1. Initialise MMAL and create component "ril.isp".
2. For each port: set ZERO_COPY = 1, set the format (section 2) and commit it, read the minimum / recommended buffer count and size.
   - The number of buffers is raised to at least the port's minimum count.
   - The current buffer size and count are set on the port before enabling it.
3. Set any parameters (section 3) on input[0]. The driver sets them when the controls are first applied and again whenever they change.

**Start** (per port, as each stream starts):
1. **Enable the component**. Repeated enables are harmless; the driver calls it for every port.
2. **Enable the port** with its buffer callback.

**Per frame:**
1. Submit empty buffers to output[0], output[1] (if used) and output[2] (stats).
2. Set the frame's parameters on input[0]. libcamera sends them as one batch just before queuing the input.
3. Submit the Bayer buffer to input[0]:
   - flags always include **FRAME_END** (each buffer holds exactly one frame)
   - length = bytes used
   - PTS = capture timestamp in **microseconds**
   - DTS = unknown
   - A zero length, or a "last buffer" mark from the user, adds the **EOS** flag.
4. The firmware processes the frame. It returns:
   - the input buffer (consumed)
   - each output buffer, with its length and with the input's PTS copied
5. A callback with non-zero status means an error for that buffer. A buffer header that carries a command (event) on these ports is unexpected and only logged.

**Stop** (per port):
1. Disable the port; the firmware returns all of the port's buffers.
2. Wait (up to 2 s each time) until no buffers are still held by the VPU.
3. When the last port stops:
   - send the null lens-shading parameter (section 3)
   - disable the component
4. Release the zero-copy handles (FREE) when buffers are cleaned up.

## 7. Notes for an AROS MMAL client (inference)

- The existing AROS MMAL client must support:
  - zero-copy buffer headers carrying SMEM handles
  - the SMEM import service
  - parameter set and get on ports, including variable-length get (SUPPORTED_ENCODINGS) and the ENOSPC status when the array is too small
- Unicam writes RAW10 packed with a 32-byte-aligned stride. That buffer can be imported and given straight to ril.isp input[0] with no copy, using the matching Bayer 10P encoding and width = stride × 8 / 10.

## Open questions

1. **Non-zero-copy operation.** Does ril.isp accept bulk-transfer (non-zero-copy) buffers? The driver never tries it. If the AROS MMAL client lacks SMEM import, this decides whether a 3–28 MB-per-frame bulk copy is needed.
2. **SMEM protocol version.** Can a client announce protocol version 1 and skip RELEASED / VC_MEM_REQUEST handling safely with ril.isp? The lens-shading handle reference is the case to watch.
3. **The stats structure** on the firmware in use. Read version / size from the buffer and compare with section 4 before trusting the offsets.
4. **Floating regions and AGC / AWB region geometry.** The driver sets no parameters for them, so they are firmware defaults (16 × 12 AWB grid). How to change them, if possible, is not covered.
5. **Output size limits.** Are output[1] limits (relative to output[0]), and the down-scaling ratio from input to outputs, enforced by the firmware? Not stated in the driver. libcamera keeps output[1] at most half of output[0] in each dimension.
6. **Lens-shading table format** (gain format, cell size and layout for each of the 4 Bayer channels): defined in libcamera's vc4 IPA (BSD), not in the kernel driver.
7. **Component instances.** The driver opens two instances. Whether the Pi 3 firmware allows more than one concurrent ril.isp, and what memory each needs (gpu_mem), is not stated.
