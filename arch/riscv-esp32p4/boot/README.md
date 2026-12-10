# ESP32-P4 flash BSP

For the Guition factory layout, generate a partition table from
`../board/jc1060p470c-bsp.csv` using ESP-IDF's partition generator with
`--offset 0x8000 --flash-size 16MB`. Use a matching factory-layout
bootloader. The CSV places the core at 0x20000 and the read-only
`arosbsp` partition at 0x120000.

Build the core and its flash-ready BSP with
`kernel-bsp-image-esp32p4-riscv`. This produces `aros-bsp.bin` under the
target's boot directory. Flash it to the `arosbsp` offset in the table.
The example contains `bootloader.resource` and `expansion.library`.
The separate `kernel-package-esp32p4-riscv` target creates the raw PKG v1
input for the image builder.

Use the core and BSP from the same trusted AROS build. BSP modules
execute with kernel privileges. The kernel checks the ESP-IDF partition
table MD5 when present and requires an unencrypted BSP partition. It checks
the SHA-256 digests of the BSP header and payload before relocating its
ELF32 modules in PSRAM and publishing their resident range to Exec.
The digests detect corruption. The factory loader trusts the separately
provisioned core. A missing or rejected BSP leaves the headless core
available.
