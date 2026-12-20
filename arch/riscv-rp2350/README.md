# AROS on the RP2350

The `rp2350-riscv` target runs AROS on hart 0 of the Raspberry Pi
RP2350's Hazard3 cores (RV32IMAC with Zba/Zbb/Zbs/Zbkb/Zcb/Zcmp, no F),
in machine mode with no MMU. It brings Exec up with the kernel, task
and utility modules in the image, a polled PL011 console on UART0 and
the SIO machine timer. It uses the shared native RISC-V context switch
and trap entry, and the machine-mode code in `arch/riscv-native/mmode`.
The second hart stays in the boot ROM.

## Building the boot core

```sh
"$AROS_SRC/configure" --target=rp2350-riscv
make kernel-rp2350-riscv [RP2350_BOARD=olimex-rp2350pc]
```

The configure case sets the Hazard3 ISA without the A extension and
the `ilp32` ABI, and takes only the gnu toolchain: gcc turns atomic
operations into calls to `libriscvatomic`
(`arch/riscv-native/mmode/atomic`), which run them with interrupts off
and which the toolchain built for this target links by default. The
build produces two images in `bin/rp2350-riscv/gen/rom/boot/`:

- `core.elf` boots from flash. It carries the RISC-V `IMAGE_DEF` block
  that the boot ROM looks for, so write it to flash with `picotool` or a
  debugger.
- `core-sram.elf` is the same kernel linked into SRAM. Load it with a
  debugger and start it at `0x20000000`.

There is no loader and no device tree. The kernel's command line is
built in, set with `RP2350_CMDLINE` on the make command line. The words
`testsched testfpu testdisable testcache testpreempt` run the
machine-mode self-tests after Exec is up, and `testatomic` checks the
atomic operations; the boot then prints a PASS or FAIL line and halts.

## Boards

`board/` holds one header per board: the crystal and the pins the kernel
uses. `RP2350_BOARD` picks it, and the Olimex RP2350pc is the default
and the only board so far. The console is UART0 at 115200 8N1, on GPIO0
(TX) and GPIO1 (RX) there.

## Memory

Code and read-only data stay in flash, executed in place. Data, the boot
stack and the AROS memory pool share the 520 KB of internal SRAM.
