# AROS on the RP2350

The `rp2350-riscv` target runs AROS on hart 0 of the Raspberry Pi
RP2350's Hazard3 cores (RV32IMAC with Zba/Zbb/Zbs/Zbkb/Zcb/Zcmp, no F),
in machine mode with no MMU, with clk_sys at 150 MHz from PLL_SYS. It
brings Exec up with the kernel, task and utility modules in the image, a
PL011 console on UART0 that receives from its interrupt, and the SIO
machine timer. It uses the shared native RISC-V context switch and trap
entry, and the machine-mode code in `arch/riscv-native/mmode`.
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
atomic operations, in the SRAM and again in a PSRAM block; the boot
then prints a PASS or FAIL line and halts. Two more run before them:
`testpsram` allocates a block only the PSRAM can
hold, runs an address pattern through it and frees it, and
`psramfirst` raises the PSRAM's header above the SRAM's, so that the
other tests run with their tasks and stacks in the PSRAM. Without
PSRAM these two and `testatomic` fail.

`testirq` tests the interrupt controller on the spare lines 46-51, and
`testuartrx` the console's receive path. `testuartrx` needs the other
end of UART0 to answer: for each `[uartrx] send <T> <n>` line it prints,
send n bytes, byte i being `0x21 + ((i + T) % 94)` with T the letter's
code.

## Interrupts

External interrupts go through Hazard3's Xh3irq controller, all 52
lines, by kernel.resource's `KrnAddIRQHandler()` and
`KrnRemIRQHandler()`; the line numbers are the datasheet's (UART0 is
33). Every line has priority 0 and none preempts another: handlers run
with interrupts masked, and the soft interrupts they `Cause()` run on
the way out of the trap. A line served more than 65536 times in one
trap is reported on the console and disabled until the first tick at
least one tick period later; a line that keeps storming still takes
most of the CPU.

UART0's receive interrupt fills a 256-byte ring, which the console
reads first and the FIFO after it, so input also works with interrupts
off. Bytes that arrive while the ring is full are counted and dropped.

Limitations: `KrnModifyIRQA()` does nothing, and the console transmits
by polling. A console handler on top would still poll for input:
econsole's read loop spins on `RawMayGetChar()`.

## Boards

`board/` holds one header per board: the crystal and the pins the kernel
uses, including the PSRAM's chip-select if the board has one.
`RP2350_BOARD` picks it, and the Olimex RP2350pc is the default and only
board. The console is UART0 at 115200 8N1, on GPIO0 (TX) and
GPIO1 (RX) there; its 8 MB APS6404L PSRAM is on QMI chip-select 1
(GPIO8).

## Memory

Code and read-only data stay in flash, executed in place. Data, the boot
stack and the first AROS memory header, "System Memory" at priority 0,
share the 520 KB of internal SRAM. Code that must run while QMI direct
mode is on (the PSRAM bring-up) is `RP2350_SRAMCODE` and goes to SRAM
with the data; `check-sramtext.sh` fails the link if it refers back to
the XIP window.

On a board with PSRAM the kernel brings it up, checks it through the
uncached alias and gives it to Exec as "External Memory" at priority -20
(cached alias `0x11000000`), as the esp32p4 port does with its PSRAM:
untyped allocations fill the SRAM first and spill into the PSRAM. If the
part doesn't answer or fails the check, the boot says so and goes on
with SRAM alone.

The PSRAM takes no hardware atomics: an AMO there raises an access
fault, and an LR/SC sequence never succeeds. This is why the target is
built without the A extension: atomic operations are calls to
`libriscvatomic`, which work on any memory.
