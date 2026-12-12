# ESP32-P4 A/B boot

Each ESP-IDF OTA slot contains a complete AROS application image. The
kernel and its PKG v1 BSP share the flash-mapped segment. ESP-IDF checks
the whole image with its normal checksum and SHA-256 digest before
starting it. AROS then copies the BSP into PSRAM and relocates its
modules. These checks detect corruption. Publisher authentication
requires a separately configured secure boot chain.

The Guition table in `boards/jc1060p470c/partition-table-ab.csv` uses
two 5 MiB app slots named `ota_0` and `ota_1`. Their app subtypes
match their names. The partition table is at `0x20000` and the two OTA
data sectors start at `0x28000`. The app slots must fit within the selected
chip capacity and the first 16 MiB. A 32 MiB flash can hold data above
16 MiB. The optional `recovery` data volume sits outside the OTA slots,
from the end of slot B to the end of the 16 MiB flash.

## External code

`esp-idf-6.1.1-ab-image.diff` is a patch to Espressif's ESP-IDF v6.1.1
(`components/bootloader_support/src/bootloader_utility.c`). ESP-IDF is
licensed under the Apache License 2.0, and the patched file stays under
that licence. Everything else in this directory is AROS code.

## Build and provision

1. Apply `esp-idf-6.1.1-ab-image.diff` to an ESP-IDF v6.1.1 tree. The
   patch supports the single AROS flash-mapped segment and requires the
   app image to carry the standard ESP-IDF digest. It is active only when
   `CONFIG_AROS_AB_IMAGE` is set, which
   `project/bootloader_components/aros_ab_image/Kconfig.projbuild`
   defines and `ab-sdkconfig.defaults` enables; other projects built
   from the patched tree keep the stock rules.
2. Configure a copy of `project/` for ESP32-P4 using
   `boards/jc1060p470c/ab-sdkconfig.defaults` as its SDKCONFIG_DEFAULTS.
   Run `idf.py bootloader`. For boards with different flash sizes, select
   the matching `CONFIG_ESPTOOLPY_FLASHSIZE_<size>MB`.
3. Generate the partition binary with ESP-IDF's `gen_esp32part.py`, using
   `--offset 0x20000`, the matching `--flash-size`, and the A/B CSV.
4. Configure an AROS build directory and build `kernel-esp32p4-riscv`
   with `P4_FLASH_LAYOUT=ab` and `P4_BOARD_FLASH_MIB=8`, `16` (default),
   or `32`. The build embeds its BSP package automatically and produces
   `aros-esp32p4.bin`. For a custom layout, set `P4_AB_IMAGE_LIMIT` to
   the smaller app slot size.
5. For initial provisioning of the supplied 16 MiB layout, install the
   bootloader at `0x2000`, the table at `0x20000`, and the app image at
   `0x40000` (slot A). Start with erased OTA data so ESP-IDF can select
   and record the initial slot. Subsequent updates write one complete
   app image to the inactive slot and schedule that slot for a trial
   using ESP-IDF's OTA data format.

For custom 8 MiB layouts, use smaller app slots, adjust their offsets
and the data partitions to fit, and set `P4_AB_IMAGE_LIMIT` accordingly.
A 32 MiB layout can keep the entire supplied table and add a data
partition above 16 MiB.

Converting an existing split kernel/BSP layout requires provisioning
the new bootloader, partition table, initial image and OTA data together.
ESP-IDF's partition generator warns about the label `recovery` because it
also names a bootloader subtype. The AROS volume uses type `0x41` and subtype `0x00`.

## Trial confirmation

AROS derives the running slot from the XIP mapping. Erased OTA data
and an UNDEFINED OTA record allow normal boot without a trial. In a
layout without a factory slot, ESP-IDF writes a VALID record for the
initial slot when OTA data is erased. A pending slot needs a valid
fallback in the other sector.

The core confirms a trial after cold start, when the BSP has published
`bootloader.resource` and `expansion.library` and both harts have
completed timer canary requests. A pre-erase failure defers confirmation
to the next canary interval. An erase, write or readback failure stops
the trial and preserves the previous confirmed sector. A BSP
initialization or canary failure is reported on the boot console and
also stops the trial.

Outside a trial, a failure before exec starts (OTA data or slot not
recognised, missing PSRAM, rejected BSP) is reported on the boot console
and the core continues headless with the boot watchdog off, as the factory
layout does: a reset would only start the same slot again. During a trial
the same failures stop the core, and the watchdog reset rolls back.

The core gives the trial up to 60 seconds from OTA record discovery,
then stops feeding the six-second main watchdog. The bootloader arms
its 120-second low-power watchdog before checking the image, so time
spent in the bootloader counts against the outer limit. A reset before
confirmation, including a deliberate cold reboot, makes the ESP-IDF
bootloader roll back the pending update. Startup scripts and network
services run independently of confirmation.
