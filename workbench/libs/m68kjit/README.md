# m68kjit.library

An optional 68k execution engine for `m68kemu.library`. It translates 68k
code to the code of the host processor and runs it. `m68kemu.library` uses
it when the variable `M68KEMU_CPU` asks for it and works without it: the
interpreter (Moira) stays the reference and is the default when the variable
is unset.

The library is built for the processors that have a code generator:
aarch64, x86_64 and riscv64. Each one's is in `arch/<cpu>-all/m68kjit`.

Only standalone aarch64, riscv64 and x86_64 builds install
`ENVARC:M68KEMU_CPU` containing `auto` alongside `m68kjit.library`.
Setting `M68KEMU_CPU` to `interpreter` selects the interpreter.

## What it is

The interface between the two libraries is the one `m68kemu.library` has
for an engine, version 1.2, with the 1.0 base profile, the MC68040
FPU profile and optional arithmetic FPU exception delivery:
`rom/m68kemu/m68kemu_engine.h`, specified in
`rom/m68kemu/ENGINE.md`. The library has one function, `M68KJit_GetEngine()`
at LVO -30, which returns a table of twelve operations: the nine of the
1.0 base profile and the three FPU operations of 1.1.

The engine executes 68k instructions on guest memory the host owns and
returns to the host wherever the host has to act: an A-line opcode (a
library call), a PC it cannot fetch from, an exception, an instruction it
does not execute, the end of a bounded slice. It never calls the host
except for single accesses to memory ranges the host asked to see. Library
calls, tasks, interrupts and locking stay in `m68kemu.library`.

`m68kemu.library` runs the engine under its interpreter: the loops that run
the program, a child task or an ordinary callback try an engine slice
first, and an instruction the engine stops at without executing it is one
step of the interpreter, unless the host delivers an FPU exception there
itself.
`rom/m68kemu/INTERNALS.md` describes that side.

## Files

| File | What it is |
| --- | --- |
| `m68kjit.conf` | The library: one function |
| `m68kjit_library.c` | That function |
| `m68kjit_engine.c` | The twelve operations, the memory map and the counters |
| `m68kjit_translate.c` | The translator's core: the 68k decoder, the blocks of a domain and their code memory, the slow path of guest accesses, the run loop |
| `m68kjit_intern.h` | The private interface between the engine and the core, and the test seams |
| `m68kjit_backend.h` | The interface between the core and a processor's code generator: the state translated code works on, the decoded instructions, the glue |
| `m68kjit_backend.c` | The code generator of a processor without one: it generates nothing, and the engine reports that it cannot run there |
| `m68kjit_vemit.h`, `m68kjit_vemit.c` | The portable code generator: every instruction, its accesses and their slow paths, in operations on virtual registers that a processor implements; the x86_64 and riscv64 code generators include it |
| `m68kjit_platform.h` | What the engine asks of the system it runs on: memory, code memory, a dead end |
| `m68kjit_platform.c` | The answers for AROS |

The code generators replace `m68kjit_backend.c` through
`%build_archspecific`:

| Directory | Code generator |
| --- | --- |
| `arch/aarch64-all/m68kjit` | AArch64, with emitters of its own. The 68k registers live in w0-w15. |
| `arch/riscv64-all/m68kjit` | RV64 with Zba and Zbb (the RVA22U64 profile AROS builds for), on the portable code generator. The 68k registers live in a0-a7, t0-t6 and ra; guest memory is accessed a byte at a time, as the 68040 allows any alignment. |
| `arch/x86_64-all/m68kjit` | x86-64 of the base instruction set, on the portable code generator. The 68k registers stay in the state and are memory operands. |

The checks are in `developer/debug/test/m68kjit_host` (on a host) and
`developer/debug/test/m68kjit` (a native probe).

## What it covers

The base profile is for one processor, in supervisor mode with the interrupt
stack, the mode `m68kemu.library` gives every CPU. It has no MMU and no
interrupts of its own. A domain created with the FPU profile also executes
the MC68040 FPU instructions in software (`rom/m68kemu/ENGINE.md`,
section 2), outside translated blocks.

The software service also covers `FSCALE`, `FGETEXP`, `FGETMAN`, `FMOD`
and `FREM` with integer arithmetic. `FGETEXP` and `FGETMAN` return exact
extended results without setting INEX2.
`FMOD` and `FREM` put the XOR of the operand signs in the top bit of the
FPSR quotient byte and the low seven bits of a defined quotient's
magnitude in the rest. They clear the byte for an invalid operation or
NaN propagation, including when 1.2 delivery holds OPERR or SNAN.
`FSCALE`, `FMOD` and `FREM` leave nonzero single- and double-precision
denormal results normalized in the register. A finite `FSCALE` factor
leaves an infinite destination with a zero significand.

Overflow in `FSCALE`, `FMOD` and `FREM` also sets INEX2. The emulated
68040 reference with the FPSP active omitted INEX2 on these overflows.
For `FSCALE` below the extended exponent range or with a denormal
destination, the reference can omit INEX2 on underflow and truncate
where the engine rounds. In single or double precision, the reference
can leave a denormal destination scaled by zero unchanged, while the
engine rounds it to the FPCR precision. With 1.2 delivery the five
operations follow the engine's register-destination rules for enabled
exceptions. No enabled exception reached the program's handler in the
reference run. With UNFL enabled and a tiny `FREM` result, the engine
writes the default result and the reference left a different,
normalized value in the destination.

Packed decimal operands and the reserved FPCR precision still decline
for these five operations. Undefined `FMOVECR` selectors still decline.

The service also completes `FETOX`, `FETOXM1`, `FTENTOX`, `FLOGN`,
`FLOG10` and `FLOGNP1` through `run()` and the prefetched step. These
operations accept FP registers and binary scalar sources, including
denormals, and use the FPCR precision, its exponent range and the
FPCR rounding mode. Inexact results set INEX2. Packed decimal sources
and the reserved FPCR precision decline. Nonzero single- and
double-precision denormal results keep the precision's minimum exponent
and a clear integer bit. Infinite results have a zero significand.
See `rom/m68kemu/ENGINE.md`, section 2, for rounding limits and
differences from the emulated 68040 reference with the FPSP active.

The service also completes `FSIN`, `FCOS`, `FTAN`, `FSINCOS`,
`FATAN`, `FASIN`, `FACOS`, `FATANH`, `FSINH`, `FCOSH` and
`FTANH` through both FPU entry points with the same FPCR and
exception rules. The circular reduction bounds the angle for the
exact source value throughout the extended range. When `FSINCOS`
writes results, it writes cosine before sine. It takes the condition
codes from sine and combines exceptions from both results. See
`rom/m68kemu/ENGINE.md`, section 2, for the bounds and the differences
from the emulated 68040 with the FPSP active.

Of the arithmetic forms, only packed decimal operands, the reserved
FPCR precision where used, and undefined `FMOVECR` selectors stay
outside the software service.

A move out with 1.2 delivery and a full output record reports an enabled
arithmetic FP exception after the store. Other enabled arithmetic exceptions
are held until the next FP instruction other than FSAVE or FRESTORE.
Without delivery or with a short record, the engine declines the trapping
instruction before effects.
BSUN and a taken FTRAPcc end the run for the host. A domain without the
profile stops at every FPU instruction with the LC040 Line-F exception. An instruction outside what it translates
ends the run before anything of it is done, and the host executes it.

The engine declines a division whose divisor it would have to read through
the host (a divisor in a range the host asked to see, in whole or in part,
or outside guest memory): DIVU and DIVS, word and long, with the divisor at
`(An)`, `(An)+`, `-(An)`, `d16(An)`, `d8(An,Xn)`, an absolute long address
or `d16(PC)`. The host executes such a division.

When an instruction that performs a store overlapping a host range with both
`M68KENG_RANGE_READ_HOST` and `M68KENG_RANGE_WRITE_HOST` (custom chip and CIA
ranges in `m68kemu`, including ignored custom writes, CIA-page backing
writes, and partial transfers straddling memory's end) completes without a
host abort, `run()` ends at that instruction's boundary, after committing
condition codes and any postincrement or `LINK` register updates. Direct RAM
writes, write-only host ranges, and transfers wholly outside memory do not
request this stop. Exit precedence separates the generated slow stub from the
C loop checks: a mid-block store followed by an ordinary instruction exits in
the slow stub with `STOP_BUDGET`; a mid-block store followed immediately in
the same block by a decoded A-line or fault skips the stub yield check and
takes that exit (`STOP_ALINE`, `STOP_EXCEPTION`, `STOP_UNSUPPORTED`, or
`STOP_PC_OUTSIDE`, or `STOP_BUDGET` for a cached Line-F FPU candidate) even
when the store reaches `budget`; a block-end store or non-trapping FPU store
checks `retired >= budget` first (`STOP_BUDGET`) and then yield (`STOP_ALINE`
if PC holds an A-line opcode, otherwise `STOP_BUDGET`); a trapping FPU
move-out reports its synchronous `STOP_EXCEPTION` ahead of both budget and
yield. If one instruction writes both MMIO and a translated word, the
engine discards the decoded exit and applies the block-end rules.
Generated yield checks are out of line, so direct RAM single- and
multi-store paths (`MOVEM`, `MOVEP`, modifying bit fields) have no inline
yield check. With budget left, C also tests the yield word after a successful
FPU step, at a normal block exit, and at a cached Line-F FPU candidate.
`MOVE`, `CLR`, `NOT`, logical RMW stores (`AND`/`OR`/`EOR`,
`ANDI`/`ORI`/`EORI`), and arithmetic RMW stores (`ADD`/`SUB`, `ADDI`/`SUBI`,
`ADDQ`/`SUBQ`, `NEG`, `ADDX`/`SUBX`/`NEGX`) defer flags not live later in the
block to the slow stub on a code or MMIO yield, rather than forcing dead
flags live on direct RAM. When any output flag of `ADDX`/`SUBX`/`NEGX` is live, all five
flags are computed inline; on AArch64, ordinary arithmetic stores compute
NZVC together when any of NZVC is live while still handling `X` separately;
at a block end or before a decoded A-line or fault, all five flags are live
and computed inline even on direct RAM. An earlier instruction still
materializes any flags a store preserves (`X` for logical stores) or reads
(`X` and `Z` for `ADDX`/`SUBX`/`NEGX`). Memory shifts and rotates, modifying
bit and bit-field operations, `TAS`, and compare-and-swap (`CAS`) compute the
flags they define even when those flags would otherwise be dead on direct RAM.
Flag-preserving stores (`PEA`, `LINK`, `MOVEM`, `MOVEP`, `Scc`, `MOVE` from
`SR`/`CCR`) keep earlier flags live for the store boundary.

Code that a program stores into memory it already ran, without a cache
call (`CacheClearU()`, `CacheClearE()`, `CacheControl()`, CINV, CPUSH), is
seen on the next entry to that code. A store that hits a translated word
in the bitmap advances the generation and ends the block after the storing
instruction. A change to a later instruction takes effect on the same pass.
The slow stub finishes the instruction as for an MMIO write. With budget
left and no host stop, lookup resumes at the continuation PC, including
the target of a call. A cached block there must match the current bytes.

The engine reads current memory even where Moira has already fetched
a word before the store. For `MOVE.W D1,(A0)` Moira keeps the next opcode
and reads the following word after the store. For `MOVE.W D1,-(A0)` it
keeps both words. See `rom/m68kemu/ENGINE.md`, section 10.

If something other than the program's own
stores, cache calls or library calls changes code during a run, the engine
may see the change only on its next entry.

A store to data on the same 4 KiB page as translated code takes an extra
check and is a little slower.

## Memory

A domain (one for each program) starts with about 1.5 MiB: 1 MiB of code
memory, a table for 2048 blocks (112 KiB), 256 KiB for the guest bytes of
the translated blocks, and about 105 KiB of fixed buffers. When the code
memory, the block table or the guest bytes are full, all three double and
the translations made so far are dropped (a code reset). They double four
times at most, to 16 MiB of code, 32768 blocks and 4 MiB of guest bytes:
about 22 MiB. While they double, the old and the new ones are held
together. They double only when at least half of the blocks are still in
use: a program that changes a little code again and again fills them with
translations nothing finds any more, and for it they are only emptied. If
there is no memory for the next size, the engine also keeps the size it
has and only drops the translations.

The engine allocates this memory when the domain is created and frees it
when the domain is destroyed. Only the doubling allocates and frees inside
`run()`. A host calls
`run()` from a task, as `m68kemu.library` does under its program lock, not
from an interrupt.

A domain also uses five bytes per 4 KiB page of program memory.
A CPU takes about 440 bytes and one byte for each 4 KiB page of program
memory.

## Checks

- **On a host.** `developer/debug/test/m68kjit_host` compiles the
  engine with the host processor's code generator and test seams and runs
  checks through the interface, including profile negotiation. In the
  earlier 28-group suite each code generator gave 71636 checks, 0 failed:
  AArch64 on an AArch64 Mac
  (Apple clang 21.0.0) at `-O1` with the address and undefined behaviour
  sanitizers and at `-O2`, and under qemu-aarch64 (GCC 14, `-O2`); x86_64
  natively (GCC 14), sanitized and at `-O2`; riscv64 under qemu-riscv64
  (GCC 14, `-O2`, `-march=rv64gc_zba_zbb`).
- **Against Moira.** The same directory compares the engine with Moira,
  the interpreter of `m68kemu.library`, one instruction at a time. Both
  random mode and the first-word sweep (`make check-sweep`) compare
  registers, flags and memory. Two million cases in `make check`, and
  fifty million more with other seeds, for AArch64: none differs. x86_64
  and riscv64 give the same counts as AArch64 for the same seed, and none
  differs either (x86_64: fifty-two million cases; riscv64 under
  qemu: six million). Its README says what
  the engine declines and where the reference is the manual.
- **Native probe.** `developer/debug/test/m68kjit/m68kjitprobe` opens
  the library and runs small 68k programs through the interface, without
  `m68kemu.library`: 23 checks.
- **With m68kemu.library.** See `rom/m68kemu/INTERNALS.md`, The Optional
  Engine.

Not covered: more than one processor, physical hardware, applications, and
any measurement of speed beyond one loop.
