# m68kjit: host checks of the engine

These checks compile the engine of `workbench/libs/m68kjit`
(`m68kjit_engine.c`, `m68kjit_translate.c`) with the code generator of the
host's processor (`arch/<cpu>-all/m68kjit/m68kjit_backend.c`) for the host,
with its test seams (`M68KJIT_TEST_SEAMS`), and exercise it through the
interface of `rom/m68kemu/m68kemu_engine.h`. From `m68kjit_intern.h` they
take the table of operations, domain state, test seams and the self test of the
encoder. The checks run the code the translator generates, so the host is
one of AArch64 (macOS or Linux), x86_64 (Linux) or riscv64 (Linux), or an
emulator of one; on another processor the generic code generator runs
nothing and the checks say so. `m68kjit_platform_host.c` is the host's side of
`m68kjit_platform.h`: memory, executable memory, its write window and cache
flush.

## Running

```
make check
```

builds the checks twice, at `-O1` with the address and undefined behaviour
sanitizers and at `-O2`, both with `-std=c99 -Wall -Wextra -Werror`, and
runs both. Each run prints a line per group and a summary, and returns 0
when no check failed. Then it builds and runs the comparison with Moira
(below), for two million instructions; `make check COMPARE=n` sets another
number.

`include/exec/types.h` stands in for the AROS header of that name on the
host.

`ARCH` chooses the code generator, by default the host's (`uname -m`). A
cross build runs under qemu-user; the sanitizers do not work there, so build
`-O2` only, for example for riscv64 (the code generator uses Zba and Zbb):

```
make ARCH=riscv64 CC="riscv64-linux-gnu-gcc --sysroot=$SYSROOT -march=rv64gc_zba_zbb" \
     CXX="riscv64-linux-gnu-g++ --sysroot=$SYSROOT -march=rv64gc_zba_zbb" \
     build/o2/m68kjit_host_tests build/o2/m68kjit_moira_compare
qemu-riscv64 -cpu rv64,zba=true,zbb=true -L $SYSROOT/usr/riscv64-linux-gnu build/o2/m68kjit_host_tests
```

## FMOVE qualification

`make check-fpu-fmove` runs the focused cases in the native and
ASan/UBSan builds. It requires the host JIT backend and can run without
Moira. To use the same fixture with another engine source tree, run
`python3 regressions/run_fpu_fmove.py --source-root /path/to/aros`.
`--prepare-only` prints both build and run recipes.

The fixture enables the private FPU seam after creating a BASE domain.
Expected bits are derived from powers of two, IEEE field layout and
literal guest memory images. The cases check register and control moves,
extended payload and padding, exact binary/integer transfers, PC-relative
and memory-indirect addressing, A7 byte stride, callback order, terminal
host abort, and the difference between helper retirement and translated
instruction counts. Reserved and packed cases follow the existing
Line-F path. The qualification seam is exercised directly in both builds.

## FMOVE rounding and conversions

`make check-fpu-round` generates the reference vectors with Python 3 and
runs them with both host builds. It can run without Moira. To compare the
same fixture with a different engine source tree, run
`python3 regressions/run_fpu_round.py --source-root /path/to/aros`.
`--prepare-only` prints the recipes.

The fixture uses exact rational expectations for binary and signed integer
conversions, including halfway cases, overflow, subnormals and all four
rounding directions. It also checks FPCR precision and the FSMOVE and FDMOVE
overrides, NaN payloads, signed zero, infinity, current and accrued FPSR
fields, and the raw extended value of `1 + 2^-60` across a budget exit.
The step-path cases exercise writeback, ordered host word stores, and
effect-free decline before enabled exceptions or a host read that could
require exception delivery. These fixtures use a BASE domain with the
private FPU seam.

## FMOVEM, null and idle frames

`make check-fpu-fmovem` uses Python 3 to generate 3,072 raw extended
memory and register images, then checks them through the run and step APIs
in both host builds. It can run without Moira. The fixture also checks the
order of word callbacks and partial transfers on a host stop, and exercises
null and idle frames, the decline of other frames and user-mode decline.
FSAVE writes the null frame only while the FPU is in its reset state (a
new CPU, or after FRESTORE of a null frame) and the idle frame otherwise;
FRESTORE of an idle frame keeps the registers.

## Integer rounding and single-significand arithmetic

`make check-fpu-misc` runs Python rational reference vectors in
both host builds. The vectors check `FINT`, `FINTRZ`, `FSGLMUL` and
`FSGLDIV`, including input truncation, precision overrides, signed zero,
special values, and extended range. They also check `FSCALE`, `FGETEXP`,
`FGETMAN`, `FMOD` and `FREM`. The C fixture also checks the
prefetched step, routed operands, enabled exceptions and declines.
Its register cases check exact extraction without INEX2 and clearing
the quotient byte on invalid operations and NaN propagation. They also
check that `FSCALE`, `FMOD` and `FREM` leave nonzero single- and
double-precision denormal results normalized in the register and that
a finite `FSCALE` factor leaves an infinite destination with a zero
significand. The fixtures expect INEX2 alongside OVFL on overflow, the
engine's register-destination rules for enabled exceptions, and the
engine's default result for an enabled `FREM` underflow with 1.2
delivery. The decline cases cover undefined `FMOVECR` selectors,
extended `FGETMAN` from Dn and packed decimal `FSCALE`. This target can
run without Moira.

`rom/m68kemu/ENGINE.md`, section 2, lists where a run on an emulated
68040 with the FPSP active differs from these expectations.

## Exponentials and logarithms

`make check-fpu-trans` checks `FETOX`, `FETOXM1`, `FTENTOX`, `FLOGN`,
`FLOG10` and `FLOGNP1` in both host builds and can run without Moira.
The vectors also cover `FLOG2` and `FTWOTOX`, with cases for special
values, exact results, FPCR rounding modes, denormals and range
limits. The C fixture also checks scalar sources, the prefetched
step, routed operands, exception masks and declines.

## Trigonometric, inverse and hyperbolic functions

`make check-fpu-trig` checks the trigonometric, inverse and hyperbolic
instructions in both host builds and can run without Moira. It reads
arithmetic-format vectors with the cosine sign/exponent and significand
appended for `FSINCOS`. The C fixture checks special values, FPCR
rounding modes, range limits, register aliasing, scalar and routed
operands, the prefetched step, held exceptions, exception masks and
declines.

## Enabled exceptions

`make check-fpu-exc` runs in both host builds and can run without Moira.
The private seam makes `run()` report the arithmetic exceptions with
their internal frames. A domain with the FPU alone, as the profile gives
it, declines those instructions before any effect and still reports BSUN
and a taken `FTRAPcc`; the `fpu-profile-declines` group checks that.
The `fpu-delivery-*` groups cover negotiation, move-out and held reports
through `run()` and `fpu_step()`, old or short records and retries, per-CPU
state, opcode-only delivery and the frame FSAVE sees after RTE.

## What is checked

A stub host owns the 68k memory (1 MiB in most groups, 16 or
32 MiB where a check needs it), answers the accesses
the engine sends it as `m68kemu.library` does for its ranges (CIA and
custom chip pages, the low-memory guard, the bitplane mirror, reads outside
memory as 0), and dispatches the few library calls the test programs make.

| Group | What it checks |
| --- | --- |
| `discovery`, `size-and-version` | the table of operations, and every size and version check of the interface |
| `lifecycle-and-leaks`, `allocation-failure` | creation and destruction in every order the interface allows, with every allocation made to fail once, and nothing left allocated |
| `registers` | reading and writing every register, and the values the status register may hold |
| `fpu-profile`, `fpu-profile-domain`, `fpu-state`, `fpu-dispatch`, `fpu-exact`, `fpu-bus`, `fpu-control` | profile negotiation and selection, per-CPU state, FPU dispatch and command fetch, exact FMOVE results, bus accesses and control register moves |
| `program`, `a-line`, `budget`, `block-limits` | 68k programs with known results (a checksum, a sort); the exits at A-line opcodes; slices and their instruction counts |
| `sentinels-and-fetch`, `faults`, `exceptions-and-unsupported` | a PC outside memory, an odd PC, and the instructions the engine reports without executing them |
| `memory-routing`, `custom-page`, `endian`, `map-change-fetch` | which accesses go to the host and which do not, at every width and alignment, and a changed map |
| `mmio-write-yield` | MMIO write yields, C-host IRQ patch/resume (no 68k handler), CCR, EA, FPU |
| `invalidation`, `code-changes`, `code-reset` | changed code after `invalidate`, and more blocks than the engine's code memory keeps, with a nested call on a second CPU |
| `immediate-patch`, `patch-stores`, `patch-extension` | patches without a flush between runs and within one run, odd and crossing stores, a page holding only an extension word |
| `patch-running`, `patch-cpus`, `patch-wrap` | changes to the running block on the same pass, shared translations and generation wrap during a store |
| `patch-helpers`, `shared-data` | FPU and host writes, a read callback, stores beside code without calling C, saved byte comparisons and page flags after reset |
| `growth` | the code memory, the block table and the guest bytes doubling up to their largest sizes and no further, with each allocation of the next size made to fail once; no growth for a program that only translates the same code again |
| `word-division`, `long-division`, `zero-divisor-state`, `div-host-read` | the word and the long divisions against an oracle worked out in the checks, their overflows among them; a zero divisor; and a divisor the engine would have to read through the host |
| `dbcc-targets`, `full-index`, `encoder`, `output-buffers-and-counters` | DBcc and its branch targets, the full index addressing modes, the self test of the AArch64 encoder, the exit and counter buffers |

## The comparison with Moira

`m68kjit_moira_compare` runs one instruction at a time on the engine and on
Moira, the interpreter of `m68kemu.library`, set up as that library sets it
up (68LC040), and compares D0-D7, A0-A7, the PC, the status register and
every byte of memory. In random mode each case has a random opcode with random
extension words, registers, flags and memory. Half of the opcodes
are drawn from all 65536 words, half from the groups whose results are
easy to get wrong: shifts and rotates, bit fields, ADDX, SUBX and NEGX, CAS
and CAS2, the long and the word multiplications and divisions, MOVEP, the
decimal instructions, the bit instructions, MOVEM, CHK and CMP2, Scc and
DBcc.

Before the random cases or the sweep, Moira executes a `MOVES.W` that the
engine declines and that patches code. The next run of the engine must see
the patch without a cache call. Both engines also run a loop that
rewrites the immediate of a later `ADD.W` on each pass, with and without
a `MOVEQ` between the store and the addition. Moira starts with one
prefetch and runs continuously to the end of the loop.

- Where Moira completes the instruction, the engine either completes it
  with the same result or declines it with nothing changed, which the
  interface allows: the host then executes it.
- Where Moira takes an exception or stops, the engine must not have
  executed anything.
- **The divisions are the exception.** Moira, built as `m68kemu.library`
  builds it (`MOIRA_MIMIC_MUSASHI`), departs from the 68040 there: after
  DIVU.W and DIVS.W it sets Z when the quotient is not zero, on the
  overflow of any division it leaves C as it was, and it does not report
  the overflow of 0x80000000 / -1. The engine follows the manual. For the
  divisions the program works the expected flags out itself, from the
  quotient Moira gives; its source says how, and its output counts them.

`m68kjit_moira_compare [cases [seed [examples [names]]]]` prints the counts
and returns 0 when no case differs. It links Moira from
`rom/m68kemu/Moira`, so it needs that submodule.

`make check-sweep` runs the same program at `-O2` with `--sweep`, separately
from `make check`. Use `make check-sweep SWEEP=n` or
`build/o2/m68kjit_moira_compare --sweep n` for a positive decimal number of
cases per first word. The word and one-based case number seed the entire
image, extension words and registers. Increasing the count preserves earlier
inputs. The first cases of `80C1` and `4C41` exercise a zero word quotient
and signed long overflow respectively.

The sweep visits every first word. It samples operands and extensions and
checks one instruction at a time, so it cannot establish coverage of every
encoding or of instruction sequences. A-line words bypass Moira and must
stop the engine at that word with nothing changed. They appear separately
within the exceptions and stops total. A decline checks for unchanged state.
The sweep cases do not replay the handoff to the interpreter.

The table groups equal translations and declines by the high nibble.
The sweep counts differences between Moira and the division expectations
separately and still checks the engine against those expectations. An engine
difference takes priority as `DIFFERENT` and makes the run fail. The program
prints the first such differences with input bytes and both values for each
changed register, flag or memory byte. Unstable probes and ambiguous division
results are discarded.

Moira divides in C. Its DIVS.L of 0x8000000000000000 by -1 overflows the C
division, which x86 stops with SIGFPE; on such a host that case gives Moira
no result, and the comparison counts it as not usable instead of stopping.

## On a Mac: x18

The AArch64 code generator keeps a temporary in x18, an ordinary caller-saved register
in the AROS ABI. Darwin does not keep x18 across a context switch: on the
Mac of these runs a value left in x18 was found changed 2451 times in 8
seconds of a loop that was preempted. So on a Mac the Makefile builds the
code generator from a copy with that one temporary in x23, a register the
trampolines save and the code generator does not use. Elsewhere it builds
the file as it is. What a Mac cannot show, the native probe does: its
callbacks change x16, x17 and x18.

## Result

On an AArch64 Mac with Apple clang 21.0.0, 21 November 2026:

- the checks: 71636 checks, 0 failed, in each of the two builds;
- the comparison, two million cases with its own seed: 1196645 the same,
  325637 declined by the engine with nothing changed, 477558 exceptions or
  stops that the engine did not execute either, 160 not usable, 0 differ.
  50957 divisions had their flags from the manual;
- the comparison, ten million cases with each of the seeds 11 to 15: 0
  differ.

The comparison was first run on the engine as it was before it: it found
the missing overflow of DIVS.L and the C flag left set on the overflow of
a long division, about 500 cases in each million, and nothing else.

With the x86_64 and riscv64 code generators, on Linux (Debian 13, GCC 14),
28 November 2026:

- x86_64, natively: the checks, 71636 checks, 0 failed, in each of the two
  builds; the comparison, two million cases with its own seed, the same
  counts as AArch64 above, 0 differ; ten million cases with each of the
  seeds 0x12d687, 0x89abcdef, 0x5eed5eed, 0xbadf00d and 0x2026: 0 differ;
- riscv64, built `-O2 -march=rv64gc_zba_zbb` and run under qemu-riscv64
  10.0: the checks, 71636 checks, 0 failed; the comparison, two million
  cases with its own seed and with each of the seeds 1234567 and 89, the
  same counts as AArch64 for its own seed, 0 differ;
- AArch64 under qemu-aarch64 10.0, `-O2`: the checks, 71636 checks, 0
  failed; the comparison, 200000 cases, 0 differ.

Not shown by these checks: a build without the test seams, another
compiler, the engine on AROS (the native probe in
`developer/debug/test/m68kjit` does that), and `m68kemu.library`
using the engine.
