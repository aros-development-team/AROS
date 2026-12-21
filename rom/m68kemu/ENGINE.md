<!--
Copyright (C) 2026, The AROS Development Team. All rights reserved.
-->

# m68kemu.library: the interface of an optional execution engine, version 1

Version 1.2 of the interface, with 1.0 as the base compatibility floor.
The host side is in this directory
(`m68kemu_engine.c` and the slice in `m68kemu_moira.cpp`); section 10 here
and `INTERNALS.md` describe it.

The header `m68kemu_engine.h` beside this file declares every name used
here. The host is `m68kemu.library`; an engine is a separate, optional
library. The interpreter (Moira) stays the default when `M68KEMU_CPU` is
unset, and `RunHunk`/`RunFile` keep their LVOs, arguments and results.

## 1. Design in one paragraph

The engine executes 68k instructions on guest memory the host owns and
returns to the host at every point where the host must act: an A-line
opcode, a PC the engine cannot fetch, an exception, an instruction it does
not execute, or the end of a bounded slice. It never calls the host except
for single guest memory accesses the host has asked to see, and those calls
never call back into the engine. Library calls, nested 68k calls, child
tasks, interrupts and the program lock therefore stay entirely in
`m68kemu.library`, where they are today. The private `M68KEmuContext`
layout is not part of the interface: the engine sees a memory map, two leaf
callbacks and opaque cookies.

## 2. Discovery, versions and sizes

1. The host opens the engine library by its name, version 1 or later. NULL:
   the engine is absent. `m68kemu.library` looks for one name, the one in
   `m68kemu_engine.c`: another engine takes that place by being installed
   under that name or by a change of that line. There is no choice among
   several engines at run time.
2. It calls the library's first function after the standard vectors. In the
   library's `.conf` it is the first entry of the function list, declared
   `APTR <name>(ULONG abiMajor) (D0)`, which the build puts at LVO -30 on
   every target. The interface gives the function no name. The host passes
   `M68KENG_ABI_MAJOR` and gets a `const struct M68KEngOps *`, or NULL: no
   engine for ABI major 1.
3. It checks the returned `struct M68KEngOps`: `size_of >=
   M68KENG_V1_SIZE_OPS`, `abi_major == 1`, `abi_minor >=` the minor it
   needs (`M68KENG_ABI_MINOR_BASE`, 0, for base execution),
   `caps & M68KENG_CAP_BASE`,
   `1 <= max_block_insns <= M68KENG_MAX_BLOCK_INSNS`, `name` and each of the
   nine operations not NULL. Any failure: incompatible.
4. `domain_create` makes the engine check the host's side (section 7 gives
   the order): `host->size_of >= M68KENG_V1_SIZE_HOST`, `host->abi_major ==
   1`, `read` and `write` not NULL, `map->size_of >= M68KENG_V1_SIZE_MAP`, and
   the profile request and that `required_caps` is a subset of `caps`.

Size rule. Every versioned record of the interface (`struct M68KEngOps`,
`M68KEngHost`, `M68KEngMap`, `M68KEngExit` and `M68KEngStats`) starts with
`size_of`, which its writer sets to `sizeof` of the structure as it was
compiled. A plain record embedded in one of them, such as `struct M68KEngRange`
in the memory map, has no `size_of`; the size of the record that holds it
covers it. `M68KENG_V1_SIZE_*` is the
version 1.0 prefix: the byte just past the last version 1.0 member
(`M68KENG_V1_END`, `offsetof` plus the member's size), as the target's
compiler lays it out, trailing padding not included. A later minor only
appends members after that prefix and capability bits, never moves or
re-means an existing member, and so never changes a `M68KENG_V1_SIZE_*` value
for a target. Therefore:

- a `size_of` below the prefix is `M68KENG_ERR_SIZE`, for input and output
  structures alike;
- a `size_of` at or above it is accepted: the reader uses only the members
  that lie entirely within both its own definition and the other side's
  `size_of`; a member past either is absent (NULL or 0 for an input);
- an output structure (`M68KEngExit`, `M68KEngStats`) is written only in the
  members that lie entirely within both the engine's definition and the
  caller's `size_of`; `size_of` itself and every byte past those members,
  an appended tail the engine does not know included, keep what the caller
  put there.

Host and engine are built for the same AROS target; the interface does not
cross targets or pointer widths.

The ops table and `name` belong to the engine library and stay valid while
the host keeps the library open.

### ABI 1.1 FPU profile selection

`M68KEngOps.fpu_profile` identifies the engine's offered FPU profile, or
`M68KENG_FPU_PROFILE_NONE` (0). `M68KEngHost.fpu_profile` selects the
profile for a domain. `M68KENG_FPU_PROFILE_68040` identifies the integrated
MC68040 FPU. The two `M68KENG_V11_SIZE_*` prefixes end at these fields.

- For base execution the host requests `M68KENG_CAP_BASE`. Both parties
  use the 1.0 prefixes and ignore the FPU profile fields. A 1.0 host can
  use a 1.1 engine and a 1.1 host can use a 1.0 engine this way.
- A host requiring the FPU checks the engine minor against
  `M68KENG_ABI_MINOR_FPU`, then the table size against `M68KENG_V11_SIZE_OPS`,
  then `M68KENG_CAP_FPU` and the offered profile. These checks yield
  `ERR_VERSION`, `ERR_SIZE` and `ERR_CAPS` respectively on failure. Before
  requesting the profile it also checks that every required operation
  fits inside `size_of` and is non-NULL. It sets `host->fpu_profile` and
  requests `BASE | FPU` in `domain_create`.
- For a request containing `FPU`, after the base map checks the engine
  checks the host minor (`ERR_VERSION`), then `M68KENG_V11_SIZE_HOST`
  (`ERR_SIZE`), then that `BASE` was requested and the selected profile
  matches the nonzero offered profile (`ERR_CAPS`). It checks required
  capabilities before creating any domain.

The current engine offers `BASE | FPU | FPU_EXC` with the 68040 profile.
A domain requested with `FPU` executes the FPU instructions. A domain
requested with `BASE` alone keeps the LC040 Line-F stop. The current
host requests `BASE | FPU` with the 68040 profile when the engine offers
it with `fpu_get_state`, `fpu_set_state` and `fpu_step`, and base
execution otherwise. With the profile it also requests `FPU_EXC` when
the engine offers 1.2 exception delivery. FPU execution and FPU exit
records require a negotiated profile. The map and stats use the 1.0
sizes. The exit accepts the 1.0 prefix and has a 1.2 tail for frame
information.

### ABI 1.1 FPU snapshots

The optional `fpu_get_state` and `fpu_set_state` operations transfer
per-CPU FPU state between engine calls under the program lock. Check the
minor, `M68KENG_V11_SIZE_FPU_OPS` and both pointers before calling them.
They may be provided for lifecycle and diagnostics on a base domain.
Their presence leaves profile selection and instruction support to the
capability checks above.

In version 1, each pair of array entries gives an FP register's 16-bit
sign/exponent and its 64-bit significand with the explicit integer bit.
The three 32-bit control, status and instruction address registers follow.
The transfer preserves all these bits exactly. The version 1 record
carries `internal_version = M68KENG_FPU_INTERNAL_V1` and
`internal_size = 0`. Importing a snapshot clears the internal frame and
any held exception. FSAVE and FRESTORE transfer the frame bytes separately.

A fresh CPU starts with the FPU reset image and null internal state:
FP0 through FP7 are quiet NaNs with all significand bits set, and FPCR,
FPSR and FPIAR are zero. Importing a snapshot always takes the FPU out of
its reset state, so a snapshot cannot return a reused CPU to it; a guest
`FRESTORE` of a null frame does. Snapshot and restore leave the integer
registers unchanged. Integer register writes, runs, map changes and
invalidation preserve the FP bank.

Both operations check for NULL arguments (`ERR_ARG`) and a buffer
shorter than `M68KENG_FPU_V1_SIZE_STATE` (`ERR_SIZE`). Set then checks
the state and internal versions (`ERR_VERSION`) and that the payload
length is zero (`ERR_SIZE`). Both reject calls during a run in the CPU's
domain (`ERR_STATE`). Errors leave the CPU and the buffer untouched.
Get writes the versions and state, retaining `size_of` and every byte
beyond the version 1 prefix. Set reads only the known prefix.

### ABI 1.1 FPU dispatch

The optional `fpu_step` tail runs a single instruction at a boundary
selected by the interpreter. Before enabling the route, the host checks
the negotiated profile, `M68KENG_V11_SIZE_FPU_STEP_OPS` and the snapshot
and step pointers. The call uses the same engine CPU as translated
execution, under the program lock. The step record supplies PC, IRD,
IRC, all D and A registers, and the complete guest SR. The base
`get_reg`, `set_reg` and `run` SR model still applies to those operations.

On the LC040 fallback, Moira calls the Line-F delegate after selecting
the instruction and before entering the guest exception. A step that
completes the instruction writes the even continuation `next_pc` and the
committed D/A values. The host applies those values to the active
register bank. Nothing unwinds: on AROS nothing registers the
library's unwind tables, so a C++ exception would end the task. The
delegate returns, Moira enters its Line-F exception with vector 11
pointed at the host's RTE for that entry, and the driver takes the entry
back by popping the frame and restoring the stack bytes, the program's
vector, SR (only when it changed) and the pending trace. For an ordinary
successful step it then refills prefetch and polls IPL on the second word.
`ERR_UNSUPPORTED` lets Moira finish its original Line-F exception,
including delivery through the active guest vector. Other errors
terminate the run. The operation checks the record size, domain busy
state and current memory map. The run counter and retired total from
`get_stats` cover `run()`; the host accounts for interpreter dispatch
separately. Without the 1.2 delivery below, the step has no exception
result: it declines enabled FP exceptions, taken `FTRAPcc`, and branches
to an odd PC before effects. With it, the step reports the enabled
arithmetic exceptions (vectors 49 to 54) and still declines BSUN, a
taken `FTRAPcc` and a branch to an odd PC.
Without the 1.2 delivery, a load that could raise an enabled exception
on this path requires a direct RAM operand and an EA without a
memory-indirect read.

On a terminal host stop during an experimental `FMOVEM.X`, earlier
memory writes and complete FP register loads remain visible. A partial
register load leaves that register intact. The D/A values and PC stay at
the instruction boundary. Each register transfer uses six word accesses.

Experimental supervisor-mode `FSAVE` emits a pending exception frame
and clears it after a successful transfer. With no pending frame it
writes a null frame while the FPU is in its reset state and an idle
frame (`$41000000`) once it has left it. The FPU leaves the reset state
when an FP instruction other than `FSAVE` completes or takes its FP
exception, and when a snapshot is imported. `FRESTORE` of a null frame
returns to the reset state: it initializes FP0 through FP7 to quiet NaNs
and clears FPCR, FPSR and FPIAR. `FRESTORE` of an idle frame (`$4100` or
`$4000` with a zero size byte) leaves the registers as they are.
Restoring a supported exception frame reinstates its internal bytes. FP register and control values are transferred separately.
Frame recognition and any indirect pointer needed for it must be
readable from direct RAM so an unsupported header can be declined
before a host read. The prefetched step declines both instructions in
user mode.

The exception frames use the MC68040 revision `$41` short format
(`41 30`, 52 bytes) for E1 and busy format (`41 60`, 100 bytes) for E3.
The Motorola FPSP sources describe the revision, sizes, and the E1/E3,
command, operand, and writeback field locations. The engine derives
the bytes it can represent from the instruction, FP state and
intermediate result. It initializes unmodeled microsequencer fields
to zero. These images need hardware comparison before native FPSP
use. Restore accepts these two headers and preserves their full byte
images, including handler edits. Reissuing a pending exception or
resuming the hardware pipeline after restore requires further work.
On a host abort, partial stores remain visible and the frame and EA
register stay at the instruction boundary.

The experimental engine provides a software service for `FINT`,
`FINTRZ`, `FSGLMUL`, `FSGLDIV`, `FMOVECR`, `FLOG2`, `FTWOTOX`,
`FETOX`, `FETOXM1`, `FTENTOX`, `FLOGN`, `FLOG10`, `FLOGNP1`,
`FSCALE`, `FGETEXP`, `FGETMAN`, `FMOD`, `FREM`, `FSIN`, `FCOS`,
`FTAN`, `FSINCOS`, `FATAN`, `FASIN`, `FACOS`, `FATANH`, `FSINH`,
`FCOSH` and `FTANH`.
`FINT` and `FINTRZ` use extended precision. `FSGLMUL` and `FSGLDIV`
truncate both input significands to 24 bits and round their result with
24-bit precision and the extended exponent range.

Of the arithmetic forms, only packed decimal operands, the reserved
FPCR precision where used, and undefined `FMOVECR` selectors stay
outside the software service.

`FMOVECR` uses the 22 defined MC68881/MC68882 ROM selectors. It rounds
the mathematical constants once to the FPCR precision and rounding mode,
using the destination's exponent range. The result can be inexact or
overflow in a narrower format. `FLOG2` and `FTWOTOX` use the same FPCR
controls. Their instruction suffix selects the source format. They have
no separate forced-destination-precision opmodes.

`FLOG2` handles powers of two exactly, including denormal powers.
Signed zero produces negative infinity and DZ. A negative argument
other than zero or NaN produces OPERR. `FTWOTOX` computes integer
powers of two exactly before destination rounding. It returns one for
either zero and positive zero for negative infinity. Both operations
return positive infinity with a zero significand for a positive infinity
source. Both quiet signaling NaNs with SNAN.
Transcendental results use INEX2 for inexact rounding. Finite results
outside the destination range use the engine's OVFL and UNFL handling,
including UNFL for a tiny exact result and accrued underflow only when
it is also inexact. The quotient byte is preserved. With 1.2 delivery,
enabled exceptions follow the rules below. The private host test seam
reports them immediately.

The two transcendental operations use unsigned fixed point with 256
fraction bits. Argument reduction and series error bounds enclose each
inexact result in an interval of width at most 2^-245 before the final
power-of-two scaling in `FTWOTOX`. An interval whose endpoints round
identically guarantees correct rounding. If the interval crosses a
rounding boundary, rounding its midpoint limits the error to one
destination step. The service has no exhaustive proof that all inputs
avoid this fallback. The arithmetic uses neither host floating point
nor a host math library.

`FETOX`, `FETOXM1`, `FTENTOX`, `FLOGN`, `FLOG10` and `FLOGNP1`
use the FPCR precision, its exponent range and the FPCR rounding mode
through `run()` and the prefetched step. They accept FP registers,
byte, word and long integers, and single, double and extended reals,
including denormals. Packed decimal sources and the reserved FPCR
precision decline. Nonzero single and double denormal results keep
the precision's minimum exponent and a clear integer bit in the
extended register, as in `FTWOTOX`.

`FTENTOX` returns exact representable powers of ten and `FLOG10`
returns exact integer logarithms of exact powers of ten. `FLOGN` and
`FLOG10` return positive zero at one and negative infinity with DZ at
either zero. They return a default NaN with OPERR for negative nonzero
numbers and negative infinity. `FLOGNP1` preserves signed zero, returns
negative infinity with DZ at minus one, and returns a default NaN with
OPERR below minus one, including negative infinity. `FETOX` and
`FTENTOX` return one at either zero and positive zero at negative
infinity. `FETOXM1` preserves signed zero and returns minus one at
negative infinity. All six return positive infinity for positive
infinity. Their infinite results have a zero significand. They
propagate source NaNs and quiet signaling NaNs with SNAN. The FPSR
condition codes describe the result on completion.

The six operations also use unsigned fixed point with 256 fraction
bits. The main reductions use intervals up to 2^-239 wide before
final scaling for the exponentials and 2^-240 wide for the logarithms.
For `FETOXM1` and `FLOGNP1` at |x| < 1/4, the interval before
scaling is 2^-245 wide, or 2^-127 wide at |x| < 2^-128. The one-sided
bounds for `FETOX` and `FTENTOX` near one and `FETOXM1` near minus
one are 2^-66 wide. Exponential results far outside the destination
range use its overflow or underflow result for the rounding mode.
When the endpoints give different rounded results or status, rounding
the midpoint can differ from exact rounding by one destination step.

The reference run on an emulated 68040 with the FPSP active set INEX2
for exact powers from nonzero integer inputs to `FTWOTOX` and `FTENTOX`.
It also set INEX2 for `FLOG2` and `FLOG10` at powers of their respective
bases other than one. Exact tiny powers of two raised both INEX2 and
UNFL in the reference. The engine leaves INEX2 clear for exact results.
On a minority of inexact results the reference's last bits differed
from the engine's, in every rounding mode: by one unit in the last place
for most of them and by a few units for `FLOGNP1` and `FLOGN`. When a result
rounded to zero in single or double precision, the reference could keep
the precision's minimum exponent with a zero significand and Z set.
The engine stores signed zero with an exponent field of zero.
For `FETOXM1` at the positive and negative minimum normal inputs in
either precision, the reference set UNFL for the positive input only.
The engine detects tininess before rounding and sets UNFL for the
negative input only. The reference lost the sign of negative single-
and double-precision denormal sources. The engine preserves the sign
when decoding those sources. No enabled exception reached the
program's handler in the reference run. With SNAN or OPERR enabled,
the reference left the destination unchanged and set the status bits.

`FSIN`, `FCOS`, `FTAN`, `FSINCOS`, `FATAN`, `FASIN`, `FACOS`,
`FATANH`, `FSINH`, `FCOSH` and `FTANH` use the same source formats,
FPCR controls, denormal images and NaN rules through both entry points.
Trigonometric arguments are in radians. When `FSINCOS` writes results,
it stores cosine to FPc before sine to FPn, so sine remains if both
name the same register. The condition codes describe sine and exceptions
come from both results. The register-destination rules apply to both
results. These instructions preserve the FPSR quotient byte.

The odd functions preserve signed zero. Cosine and hyperbolic
cosine return one at either zero. Arccosine returns pi/2 at either
zero and exact positive zero at one. Infinite arguments give
signed pi/2 for arctangent, signed one for hyperbolic tangent,
signed infinity for hyperbolic sine and positive infinity for
hyperbolic cosine. The circular functions signal OPERR at infinity.
Arcsine and arccosine signal OPERR outside [-1, 1]. Hyperbolic
arctangent signals OPERR outside [-1, 1] and returns signed
infinity with DZ at the endpoints. An OPERR result is the default NaN.

The circular reductions use a 16832-bit fixed-point reciprocal of pi/2
to bound the angle for the exact source value across the extended range.
The ordinary sine and cosine bounds have width 2^-245. The tangent
quotient has width at most 2^-241 before scaling when the reduced
argument is at least pi/8 in magnitude. Closer to a multiple of pi/2
the width grows with the cancellation, up to 2^-145 at the certified
worst case.
The ordinary inverse bounds have width at most 2^-219, including near
the domain endpoints of arcsine and arccosine. The ordinary hyperbolic
bounds have width at most 2^-235 before scaling. Near zero, one-sided
bounds have width 2^-69 before scaling. Near saturation, `FTANH` uses
a one-sided bound of width 2^-90 below one in magnitude. `FATAN` at
large magnitude and `FACOS` near zero use bounds of width 2^-125 about
pi/2 in magnitude. Far above the overflow threshold, `FSINH` and
`FCOSH` round directly to the destination's overflow result.

The reference run on an emulated 68040 with the FPSP active used a
finite-length pi to reduce `FSIN`, `FCOS`, `FTAN` and `FSINCOS`
arguments. For the long integer 2^31 - 1 only about the upper half of
the significand agreed, and for the largest extended argument the sign
and magnitude differed. Near a multiple of pi/2, cancellation of about
60 bits left only a few correct significand bits. For example, the
reference returned `BFC2:A000000000000000` for a result that rounds to
`BFC2:9D9CCEBA3F91F197`. The engine bounds the functions at the exact
source value throughout the extended range.

Last-bit differences for inexact results occurred in every rounding
mode, usually by one unit in the last place and by as many as four.
In single precision with rounding to nearest, the reference returned
one for a `FCOSH` result just above a tie. For tiny arguments of `FATAN`,
`FASIN`, `FATANH`, `FSIN`, `FTAN`, `FSINH` and `FTANH`, directed
rounding in the reference could return the argument or its neighbor on
the wrong side. The engine rounds in the requested direction using
the known sign of the correction.

When a result rounded to zero in single or double precision, the
reference kept the precision's minimum exponent with a zero
significand and Z set. The engine stores signed zero with an exponent
field of zero. For `FTANH` at the smallest normal single or double
input of either sign, the reference omitted UNFL. The engine detects
tininess before rounding and sets UNFL because the exact result has
smaller magnitude than that input. The reference lost the sign of
negative single- and double-precision denormal sources. The engine
preserves the sign when decoding those sources.

`FSCALE`, `FGETEXP`, `FGETMAN`, `FMOD` and `FREM` run through both
`run()` and the prefetched step. They accept FP register operands and
byte, word, and long integers, as well as single, double, and extended
reals, including denormals. The instruction suffix selects the source
format. These instructions have no separate forced-destination-precision
opmodes.
`FSCALE`, `FMOD` and `FREM` round the final finite result using FPCR
precision and rounding mode. The selected precision also sets the
result's exponent range. All five decline with the reserved FPCR
precision or a packed decimal operand. The packed forms take Line-F,
vector 11.
`FSCALE`, `FMOD` and `FREM` leave nonzero single- and double-precision
denormal results normalized in the extended register.

`FSCALE` adds the source truncated toward zero to the normalized
destination exponent for a finite nonzero destination and a finite
factor of magnitude below 2^14. A factor of magnitude below one leaves
the finite destination's value unchanged before rounding. A finite
factor preserves a signed zero destination and returns an infinite
destination with its original sign and a zero significand. An infinite
scale factor causes OPERR for any non-NaN destination.
For a finite nonzero destination, a finite scale factor of magnitude
at least 2^14 forces overflow if positive and underflow if negative.

`FGETEXP` returns the unbiased exponent and `FGETMAN` returns the signed
mantissa after normalizing a finite nonzero operand, including a
denormal. The exponent is an integer and the mantissa magnitude is at
least one and less than two. Both return exact extended results in all
supported FPCR precisions and rounding modes and never set INEX2.
Both preserve signed zeros and set OPERR for infinity.

All five propagate NaNs as quiet NaNs and set SNAN if any operand is
signaling. When both operands are NaNs, `FSCALE`, `FMOD` and `FREM`
select the destination NaN.

`FMOD` truncates the quotient toward zero and `FREM` rounds it to the
nearest integer with ties to even. The exact remainder is the
destination minus the product of that integer and the source. An exact
zero remainder has the dividend's sign. An infinite divisor with a
finite dividend gives a zero-magnitude quotient and rounds the
dividend as the result. Without a NaN operand, both set OPERR for a
zero divisor or an infinite dividend.
For a defined quotient, the top bit of the FPSR quotient byte is the
XOR of the operand signs. The other seven bits hold the low seven
bits of the quotient magnitude. With 1.2 delivery, both instructions
write the byte even when an enabled exception preserves the
destination. They write zero for an invalid operation or NaN
propagation. `FSCALE`, `FGETEXP` and `FGETMAN` preserve the quotient
byte.

For these instructions the possible exceptions are SNAN and OPERR, plus
INEX2, OVFL and UNFL for `FSCALE`, `FMOD` and `FREM`. A tiny exact
result can set UNFL. Accrued underflow requires UNFL and INEX2 together.

Overflow in `FSCALE`, `FMOD` and `FREM` also sets INEX2, as the engine's
arithmetic does. The reference run on an emulated 68040 with the FPSP
active did not set INEX2 in those cases. For `FSCALE` below the extended
exponent range or with a denormal destination, the reference can omit
INEX2 on underflow and truncate where the engine rounds. With single
or double precision, the reference can return a denormal destination
scaled by zero unchanged, while the engine rounds it to the FPCR
precision. In the reference run, `FSCALE` agreed with the engine for
results within the extended range that were denormal in single or
double precision.

Enabled exceptions for these five instructions follow the
register-destination rules below. The reference run did not confirm
delivery because no enabled exception reached the program's handler.
The reference set status bits and preserved the destination for OPERR
and SNAN. With UNFL enabled and a tiny `FREM` result, the engine
writes the default result with 1.2 delivery. The reference left a
different, normalized value in the destination.

Undefined `FMOVECR` selectors still decline.
The experimental run path reports
`STOP_UNSUPPORTED` with an FPSP diagnostic before operand access. The
prefetched step returns `ERR_UNSUPPORTED` before effects. Delivery to
the FPSP requires the format-2 CPU frame and the unimplemented FPU
save frame.

### ABI 1.2 FPU exception delivery

Minor `M68KENG_ABI_MINOR_FPU_EXC` (2) adds the capability
`M68KENG_CAP_FPU_EXC` and two tails: `format` and `ea` after `text` in
`M68KEngExit` (prefix `M68KENG_V12_SIZE_EXIT`), and `vector`, `format`,
`stacked_pc` and `ea` after `next_pc` in `M68KEngFPUStep` (prefix
`M68KENG_FPU_V12_SIZE_STEP`).

- A host that takes the enabled arithmetic exceptions (vectors 49 to 54)
  checks the engine minor and `M68KENG_CAP_FPU_EXC`, requests
  `BASE | FPU | FPU_EXC`, and passes exits and steps of the 1.2 size.
  For a request containing `FPU_EXC` the engine answers `ERR_VERSION` to
  a host minor below 2 and `ERR_CAPS` without `FPU`.
- A domain without the bit keeps the 1.1 behaviour: such an instruction
  is declined before any effect. A `run()` exit shorter than the 1.2
  prefix is handled the same way. A step shorter than the 1.2 prefix is
  handled the same way. The engine writes each tail only when its
  structure's `size_of` covers the full tail. A successful step with a
  full tail and no report clears `vector`, `format`, `stacked_pc` and `ea`.
  At the next FP instruction other than FSAVE or FRESTORE, a short
  record leaves a held exception available for retry with a full record
  at the same PC and still requires the ordinary instruction words.

With the bit, the engine follows a 68040 whose FPSP completes the
instruction and enters the program's handler with the hardware frame:

- An exception whose enable bit in FPCR is clear never traps. Nothing
  traps without an enable bit.
- A move out (FMOVE from FPn to memory or Dn) traps at once. The store is
  done, FPSR is updated and FPIAR holds the instruction. `run()` reports
  `STOP_EXCEPTION` with `pc` and `opcode` at the instruction, `retired`
  counting it, `address` the next instruction, `format` 3 and `ea` the
  address written (0 for Dn). The step answers `OK` with `d` and `a`
  committed, `next_pc` and `stacked_pc` the next instruction, the
  vector, `format` 3 and `ea`.
- Any other operation (an FP register destination, FCMP, FTST)
  completes and its exception is held in the engine CPU. SNAN, OPERR and
  DZ leave the destination, OVFL and UNFL write the default result and INEX the
  rounded one. The next FP instruction other than FSAVE and FRESTORE
  takes the held exception before it runs, with a format 0 frame whose
  PC is that instruction; FPIAR still names the raising one. `run()`
  reports `STOP_EXCEPTION` at that instruction, `retired` not counting
  it, `address` equal to `pc`, `format` 0 and `ea` 0; both `run()` and
  a 1.2 step take it from the opcode alone, without needing room for a
  command word (including at `mem_size - 2`). The step answers `OK` with
  the vector, `format` 0 and `stacked_pc` the instruction, nothing done
  and `next_pc` not written. FSAVE and FRESTORE still require room for
  their effective address words. Other steps without a deliverable held
  exception still require four bytes.
- One vector per instruction, the highest priority in the table of
  section 6.
- FSAVE with an exception held saves the frame described above and
  clears it. FRESTORE clears it too and never brings one back. Taking a
  held exception clears it, so a handler that returns with only RTE does
  not trap again; the exceptional FSAVE frame remains in the engine
  until the next FSAVE, FRESTORE, `fpu_set_state` or another enabled
  exception overwrites it, so a later FSAVE after clean FP instructions
  still writes that frame and the FSAVE after it writes an idle frame.
- The held exception belongs to its engine CPU. It survives the end of
  a run for any reason, an interrupt taken between runs, a change
  between `run()` and the step, and a nested callback, which runs on its
  own CPU, and its return. `fpu_set_state` clears it, so a callback and
  a child start with nothing held.

The engine models a 68040 behind the FPSP; the 6888x coprocessors differ
(control register moves do not report a pending exception there, and a
68882 keeps an exception pending until FSAVE). The model was taken from
a reference 68040 emulation, measured with a test program behind the
FPSP. Not built: non-maskable traps, the
`FMOVE.L` result that only the FPSP gives (an out-of-range conversion to
a long integer stores the saturated value here and, with OPERR enabled,
takes OPERR at once; behind the FPSP the reference program saw no
exception and 0 stored), FRESTORE bringing an exception back, BSUN and
`FTRAPcc` through the step, denormals and packed decimal beyond 1.1, and
field-exact FSAVE frames: an FSAVE in the handler writes the engine's E1
or E3 frame. Overflow also sets INEX2, as the engine's arithmetic does;
the reference did not set it for these cases. With only INEX enabled, an
overflow or underflow on a register is held and taken as INEX at the
next FP instruction; the reference took it at once, with a format 3
frame. Not confirmed by the reference: what FRESTORE does with a held
exception, an exact overflow with only INEX enabled, and INEX on a
register whose rounded result equals its old value.

A child starts on a fresh engine CPU. Each same-task callback copies the
outer CPU's architectural FP bank and controls into a CPU reserved for
that nesting level, with fresh internal state (or starts on a fresh engine
CPU in the reset state if that outer CPU has none). A callback without a
same-task outer reuses that nesting level's CPU if present and imports an
all-zero FP register bank and controls (leaving the FPU in its idle frame,
not its reset null frame). Nested FP changes stay with the nested CPU and
are discarded on reuse.

## 3. Fixed widths

| Item | Width | Notes |
| --- | --- | --- |
| guest address, register, value | 32 bits (`ULONG`) | the header refuses a target where `ULONG` is not 4 bytes |
| SR | 16 significant bits in a `ULONG` | |
| access width | 1, 2 (host calls); 1, 2, 4 (direct) | |
| status | `LONG` | `M68KENG_OK` or `M68KENG_ERR_*` |
| budget | `ULONG`, 1 to `M68KENG_MAX_BUDGET` (0xFFFF0000) | |
| `max_block_insns` | `ULONG`, 1 to `M68KENG_MAX_BLOCK_INSNS` (0x10000) | |
| retired per run | `ULONG`, at most `budget + max_block_insns - 1`, which is at most 0xFFFFFFFF | exact, never clipped or wrapped |
| retired total | `UQUAD` | saturating |
| other counters | `ULONG` | saturating |
| cookies, map base | pointer width of the target | |

Guest arithmetic on addresses wraps at 32 bits before any check. The two
bounds above are what make every per-run count fit: the engine counts in
unsigned arithmetic of at least 32 bits and cannot wrap for an accepted
call. A counter of `struct M68KEngStats` stops at its largest value
(0xFFFFFFFF, or 0xFFFFFFFFFFFFFFFF for `retired`) instead of wrapping;
`cpus` and `code_bytes` are current values and saturate the same way.

## 4. Guest memory

`struct M68KEngMap` is host memory: `base` is guest address 0, `size`
bytes are guest memory (at least 0x1000), stored big-endian, and up to
`M68KENG_MAX_RANGES` sorted disjoint ranges `[lo, hi)` with `hi <= size`.

For a data access of width `w` at address `a`:

- it is **direct** when `a <= size - w` and no byte of `[a, a + w)` lies in
  a range whose flags cover the access (`M68KENG_RANGE_READ_HOST` for reads,
  `M68KENG_RANGE_WRITE_HOST` for writes). The engine then reads or writes
  `base` itself, big-endian, at any alignment (the 68040 allows misaligned
  data);
- otherwise it goes to the host: bytes as one call of width 1, words as one
  call of width 2 (the address may be odd), longwords as two word calls,
  the word at `a` first then `a + 2`, each routed by the same rule on its
  own; addresses outside memory included. A read-modify-write instruction
  is a read then a write, not atomic across the two. Multi-access
  instructions (MOVEM and the like) make their accesses in architectural
  order.

This is the canonical behaviour of `AROSMoira::read8/read16/write8/write16`
(the CIA and custom chip pages, the low-memory guard, the bitplane mirror,
out-of-bounds reads as 0) moved behind the map: the host's callbacks keep
those semantics.

Instruction fetch is always direct and never goes to the host. A fetch of
the word at `p` needs `p` even, `p <= size - 2` and `[p, p + 2)` outside
every `READ_HOST` range. An odd PC at the start of an instruction is
`M68KENG_STOP_EXCEPTION` with vector 3. Any other first word that cannot be
fetched is `M68KENG_STOP_PC_OUTSIDE` with `address == pc`; an extension word
that cannot be fetched is the same exit with `address` set to that word and
`pc` at the instruction. The host's return sentinels (`SENTINEL_ADDR`
0xFFDEAD00, `NEST_SENTINEL` 0xFFDEAE00) are outside memory and arrive this
way; the engine knows nothing about them. One exception:
with the FPU profile, a coprocessor 1 opcode in `$F200` to `$F2FF` whose
command or displacement word at `pc + 2` cannot be fetched gives
`M68KENG_STOP_UNSUPPORTED` instead, unless the engine first reports a held
FPU exception at the opcode.

Map changes: the host changes the map only between engine calls and
increments `generation`. The engine reads it at the start of every `run()`
and must honour the current map for every access of that run. The bitplane
range, which thunks create when a program draws into a screen's planes, is
the case that makes this necessary.

## 5. Registers

`get_reg`/`set_reg` take D0-D7 as 0-7 (`M68KENG_REG_D0` + n), A0-A7 as 8-15
(`M68KENG_REG_A0` + n; `M68KENG_REG_A7` is the active stack pointer),
`M68KENG_REG_PC` and `M68KENG_REG_SR`. An index of `M68KENG_REG_COUNT` (18) or more
is `M68KENG_ERR_ARG`.

Version 1.0 has one CPU mode: supervisor, no trace, master bit clear. It is
the mode the canonical host gives every CPU: the root after reset, nested
calls and tasks start with SR 0x2000, and the host's own frames keep S set.
A program that clears S itself leaves version 1.0. `set_reg(SR, v)` with
`(v & 0xF000) != 0x2000` is `M68KENG_ERR_UNSUPPORTED` and changes nothing;
otherwise SR becomes `v & M68KENG_SR_DEFINED`, interrupt mask included. RTE,
STOP, and any instruction that would clear S or set T or M (MOVE to SR,
ANDI/EORI/ORI to SR) are `M68KENG_STOP_UNSUPPORTED` before they do anything.

`cpu_create` leaves D0-D7 and A0-A7 at 0, PC at 0 and SR at
`M68KENG_SR_AT_CREATE` (0x2700). The engine has no reset vectors and no
prefetch state visible to the host: the next `run()` starts at the PC last
set.

Materialization: whenever `run()` has returned, every register holds the
architectural value at the instruction boundary given by the exit, and a
`set_reg` takes effect at the next `run()`. Native calls happen only
between runs, so a thunk sees current registers and its writes, including
D0, CCR and PC, are what the guest resumes with. During a host `read` or
`write` callback the registers are not available (`M68KENG_ERR_STATE`).

## 6. Execution

`run(cpu, budget, exit)` checks, in this order: `cpu` or `exit` NULL is
`M68KENG_ERR_ARG`; `exit->size_of < M68KENG_V1_SIZE_EXIT` is `M68KENG_ERR_SIZE`;
`budget` 0 or above `M68KENG_MAX_BUDGET` is `M68KENG_ERR_ARG`; a call while
another `run()` of the domain is active is `M68KENG_ERR_STATE`. On any error
no instruction is executed, the CPU and the domain are unchanged and `exit`
is untouched. Otherwise it returns `M68KENG_OK` with `exit` written as section
2 says. It retires at most `budget + max_block_insns - 1` instructions:
it may stop at any instruction boundary, it never starts a block once
`budget` instructions have retired, and a block retires at most
`max_block_insns`. `exit->retired` is exact for every resumable reason and
at most the true count for the two terminal ones. An engine that runs code
it has generated makes sure, before it enters that code in each run, that
the processor executes it as published (on AArch64, an
instruction-synchronization barrier; on RISC-V, a `fence.i`), also when
it was published from another core.

| reason | state | host may resume |
| --- | --- | --- |
| `STOP_BUDGET` | after the last retired instruction | yes, unchanged |
| `STOP_ALINE` | PC at the A-line opcode (`opcode`), nothing of it done | yes, after setting PC |
| `STOP_PC_OUTSIDE` | PC at the instruction whose fetch failed (`address`) | yes, after changing PC |
| `STOP_EXCEPTION` | PC at the instruction; it raises `vector`; see below for FP status | yes, after emulating or changing state |
| `STOP_UNSUPPORTED` | PC at the instruction (`opcode`); nothing done; `text` says why | yes, after emulating it |
| `STOP_HOST` | a host access returned 1; some boundary at or after the start of that instruction | no: read registers, then destroy or set every register |
| `STOP_FAULT` | engine failure (`text`) | no, as `STOP_HOST` |

For the base profile, `STOP_EXCEPTION` reports a determined exception of
the 68040 integer unit: illegal opcodes and
ILLEGAL (4), F-line opcodes that are not integer-unit instructions on the
LC040 model (11), TRAP #n (32 + n), TRAPV with V set (7), CHK/CHK2 out of
bounds (6), division by zero (5), odd PC (3). The engine never delivers
an exception itself in version 1.0. For any instruction it does not
execute it may answer `STOP_UNSUPPORTED`; that is always a legal answer.
A-line opcodes always end the run with `STOP_ALINE`, inside or outside the
host's library tables.

For the experimental FPU execution path, a taken `FTRAPcc` reports
`STOP_EXCEPTION` with vector 7 and keeps `pc` and `opcode` at the
instruction. `address` holds the continuation after the entire instruction,
including any optional operand. The host uses it as the saved next PC and
uses `pc` as the instruction address in a format 2 frame. `retired`
excludes the trapping instruction. The engine may have set masked BSUN
status in FPSR. The host owns delivery of the CPU exception frame.
A full 1.2 exit reports `format = 2` for a taken `FTRAPcc` and `format = 0`
for BSUN, with `ea = 0` for both, even with the FPU profile alone.

Without the 1.2 delivery of section 2, an instruction that raises an
enabled arithmetic FP exception (vectors 49 to 54) is declined by `run()`
before any effect, as by the prefetched step: `STOP_EXCEPTION` with
vector 11, nothing retired, no host access made for its operand. With
it, `run()` reports these exceptions as section 2 describes. The
immediate exit described in the rest of this section is reached only
through the host test seam of the engine. There, enabled FP exceptions in
`run()` also report `STOP_EXCEPTION`. The engine reports the
highest-priority bit set in both the current exception and enable bytes.

| Priority (highest first) | Vector |
| --- | --- |
| BSUN | 48 |
| SNAN | 54 |
| OPERR | 52 |
| OVFL | 53 |
| UNFL | 51 |
| DZ | 50 |
| INEX2, then INEX1 | 49 |

`pc` and `opcode` identify the raising instruction and the engine PC
stays there. `address` holds the PC to stack. For BSUN this is the
instruction to retry. For the arithmetic and conversion traps it is
the continuation after all extension words. The engine has updated
FPSR and FPIAR, which identifies the raising instruction. Source
memory reads and their completed address updates are visible.

BSUN stops before any condition-dependent effect. For a register
operation, SNAN, OPERR, DZ, OVFL, and UNFL preserve the FP destination
and its condition-code byte. An inexact trap leaves the rounded
result and its condition codes. `FMOD` and `FREM` update the FPSR
quotient byte even when the immediate trap preserves the destination
and its condition codes. A move out commits the existing
deterministic conversion result and preserves the FPSR condition
codes. This uses the subset's conversion rules where bare hardware
may write unspecified bits. Only completed conversion stores and
inexact register results contribute to `retired` at this exit. A host
must deliver the event without replaying those instructions.

At this seam the engine posts E3 outcomes in the same `run()` that
encounters the arithmetic instruction. The deferred delivery, the
frame format and the effective address of a move out are those of the
1.2 delivery in section 2. INEX1 participates in selection and
accrual. Binary arithmetic and conversions currently generate INEX2.
A decimal producer and the vector 55 unsupported-data path require
their own FPSP work. The engine advertises the 68040 FPU profile beside
BASE.

## 7. Calls, ownership and concurrency

| Operation | Allowed when | Effect and failure |
| --- | --- | --- |
| `domain_create(host, host_domain, map, required_caps, &domain)` | before any guest instruction of the domain | `OK`: a domain with no CPU; else `NULL` stored (when `domain` is not NULL) and nothing allocated. First failing check wins: `host`, `map` or `domain` NULL `ERR_ARG`; `host->size_of` `ERR_SIZE`; `host->abi_major` `ERR_VERSION`; `read` or `write` NULL `ERR_ARG`; `map->size_of` `ERR_SIZE`; invalid map contents `ERR_ARG`; FPU request checks (section 2); `required_caps` `ERR_CAPS`; no usable machine `ERR_NOHOST`; allocation `ERR_NOMEM` |
| `cpu_create(domain, host_cpu, &cpu)` | no `run()` of the domain active | `OK`; else `NULL` stored (when `cpu` is not NULL) and nothing allocated. Checks in order: `domain` or `cpu` NULL `ERR_ARG`; a `run()` active `ERR_STATE`; allocation `ERR_NOMEM` |
| `set_reg`, `get_reg` | the CPU is not inside `run()` | as section 5 |
| `fpu_get_state`, `fpu_set_state` | no `run()` of the domain active | as section 2 |
| `run(cpu, budget, exit)` | no other `run()` of the domain active, not from a host callback | as section 6, check order included |
| `invalidate(domain, addr, size)` | no `run()` of the domain active | `OK`; afterwards no CPU of the domain executes code derived from the old bytes of `[addr, addr + size)`; `size` 0 changes nothing; a range past 0xFFFFFFFF ends at the top of the address space, it does not wrap; `addr` 0 with `M68KENG_INVALIDATE_ALL` is all memory; the engine may drop more |
| `cpu_destroy(cpu)` | the CPU is not inside `run()` | `OK`; everything the engine held for that CPU is released |
| `get_stats(domain, stats)` | no `run()` of the domain active | checks in order: `domain` or `stats` NULL `ERR_ARG`; `stats->size_of < M68KENG_V1_SIZE_STATS` `ERR_SIZE`; a `run()` active `ERR_STATE`; on error `stats` untouched; on `OK` written as section 2 says |
| `domain_destroy(domain)` | every CPU of the domain destroyed | `OK`: the engine holds nothing of the domain any more (memory, executable code, references into guest memory); `ERR_STATE` with CPUs alive, nothing freed |

`ERR_STATE` is a host defect, never a normal outcome.

Ownership:

- The host owns guest memory, the map, the host services, the cookies, the
  exit, stats and FPU snapshot buffers and the library reference. Map and services stay
  valid until `domain_destroy` returns.
- The engine owns domains, CPUs, its counters and what it makes of the
  program's code. An engine that generates code allocates the memory for it
  itself (on native AROS `AllocMem(MEMF_PUBLIC | MEMF_EXECUTABLE)`,
  published with `CacheClearE(..., CACRF_ClearD | CACRF_ClearI)` before it
  runs) and frees all of it by `domain_destroy` at the latest. It never
  frees host memory and keeps pointers into guest memory only while the
  domain exists. Whether translations are shared by the CPUs of a domain
  is the engine's choice; the host sees no difference.
- The engine has no mutable global state outside its domains, or protects
  it with a semaphore: two programs run two domains on two tasks, and AROS
  preempts them.

Concurrency: the host makes at most one engine call per domain at a time.
In `m68kemu.library` this is the program lock: "a CPU runs 68k code only
while its task holds `ctx->gil`" (`INTERNALS.md`,
The Program Lock). Every
engine call on a domain while a CPU of it exists is made under that lock;
`domain_create` comes before the first CPU and `domain_destroy` after the
last, when no other call on the domain can happen. Calls on different
domains may run at the same time. A thunk that releases the lock to wait
leaves its CPU between runs, and another task of the program may run its
own CPU meanwhile; that is allowed.

Nesting: a native call that runs 68k code (`M68KEmu_Call68k`, the CIA
timer and `Cause()` paths, hooks) uses another CPU of the same domain and
runs it to its sentinel while the outer CPU waits between runs. The engine
is never reentered; the depth limit stays the host's (`M68KEMU_MAX_NEST`).

## 8. Invalidation

One generation per domain. `invalidate` is cheap for the caller and takes
effect for every CPU of the domain before its next instruction. The host
calls it after it writes guest code once a CPU of the domain exists: its
loaders (`M68KEmu_LoadHunks`, `M68KEmu_LoadHunksFromMemory`,
`M68KEmu_LoadM68KLibrary`), `CacheClearU`, `CacheClearE` with
`CACRF_ClearI`, a `CacheControl` change of the instruction cache bits, and
any stub it writes after the first `cpu_create`.

`m68kjit` advances the generation on each accepted `run()`, nonempty
`invalidate`, host memory callback and store to a translated word. On a
block's first lookup in a new generation it compares all saved bytes,
including extension words, and translates again if they differ. This
covers program stores without a cache call and native or interpreter
writes between runs.

A store to a translated word ends the block after the whole instruction,
including any remaining stores, register updates and condition codes.
With budget left and no host stop, the engine looks up the continuation
PC in the new generation. For a call this is the call target. A changed
instruction later in the block therefore takes effect on the same pass.
Even a decoded A-line or fault at the continuation must be checked again.

## 9. Teardown order

For one program run:

1. A child or AddTask runner's CPU is destroyed when its code has returned
   or stopped, before the runner drops its task state and leaves
   (`child_entry`, `exec_task_entry`). If another engine call is active,
   the Moira wrapper is destroyed then and its backend CPU is put on
   `eng_retired` for destruction at `engLeave()`. If `RemTask()` returns
   while the stopped runner is in native I/O, its CPU and task state
   stay alive until the call unwinds.
2. A task's nested CPUs are destroyed when the task is done with the
   program (`m68k_ts_drop`, `M68KEmu_FreeNestCpus`).
3. The root CPU is destroyed after its last run, before `m68k_ts_drop` of
   the root task returns.
4. Children and native programs may outlive the root's run; the context
   lives until the last of them releases it (`ctx->alive`,
   `INTERNALS.md`, Context Lifetime), possibly after
   `RunHunk` has returned. The last
   release calls `M68KEmu_DestroyContext`, which already frees every CPU and
   task state left: those CPUs are destroyed first, then `domain_destroy`
   is called and must return `M68KENG_OK`.
5. The host frees the program's memory after engine cleanup only if neither
   the engine nor a device request still holds the arena.
6. The host closes the engine library after `domain_destroy` and after it
   drops its pointer to the ops table.

A CPU whose run ended with `STOP_HOST` or `STOP_FAULT` is destroyed by the
same rule. Nothing of the engine survives step 6 for that run.

## 10. Selection and outcomes (host behaviour)

This section describes the host side (`m68kemu_engine.c`,
`m68kemu_moira.cpp`). It is the host's choice and not part of the interface.

**The engine runs under the interpreter.** Every CPU of a run stays an
interpreter CPU (`AROSMoira`): it keeps the registers the thunks read and
write, takes every exception and interrupt and makes every library call as
it does without an engine. With the engine selected, each of those objects
can also attach an engine CPU (eagerly for the root, lazily on first engine
slice or FPU instruction for child tasks and callbacks), and each of the
host's three execution loops (the program, a process of the program, a call
from native code into 68k code) tries an engine slice before it interprets an
instruction. If an optional create fails, the same CPU tries again when it
needs the FPU. When a same-task caller has no engine CPU, its callback
starts with a fresh engine CPU in the reset FPU state with a null frame.
A callback without a same-task caller reuses its slot's engine CPU if
present and imports an all-zero register bank and controls.

- The engine takes over only at a plain instruction boundary: nothing
  pending in the interpreter core (stopped, trace, an interrupt to check),
  no interrupt level asserted or raised and not yet taken, SR inside the
  model of section 5,
  PC even, at or above 0x1000 and inside memory. Below 0x1000 are the
  vectors and the host's own stubs.
- D0-D7, A0-A7, SR and PC go to the engine with `set_reg`, it runs with a
  budget of 1024, and they come back with `get_reg`. The PC comes back
  through the interpreter's own prefetch reads, so a run that ends at one
  of the return sentinels ends the loop exactly as it does without the
  engine.
- The instruction a run stopped at without executing it is one step of the
  interpreter. An A-line opcode is a library call through the existing
  dispatcher, with its exception frame and its RTE. An A-line word the
  dispatcher does not claim takes vector 10 with the opcode PC stacked; an
  empty slot or the startup RTE leads to the fault stub. Except for the FPU exits
  below, `STOP_EXCEPTION`, `STOP_UNSUPPORTED` and `STOP_PC_OUTSIDE` are
  handled the same way: the interpreter does what it does without an engine,
  which for an odd PC is to execute from it, not to raise vector 3. So
  `Supervisor()`, ordinary RTE, MOVEC, CINV, CPUSH, MOVE16, PFLUSH, PTEST and the
  vertical blank and CIA interrupts are the interpreter's code, unchanged.
  Both paths use the same 50 Hz vertical blank boundaries. A late clock
  poll latches one request and skips any missed periods without shifting
  the next boundary.
- With the FPU profile, a `STOP_EXCEPTION` with vector 11 for a coprocessor
  1 opcode is an instruction the engine declined, and goes to the
  interpreter like any other. With vector 7 or 48 to 54 it is not given to
  the interpreter: the engine may have committed part of the instruction,
  and Line-F would replay it and reach the program as vector 11. The host
  enters the program's handler itself: a taken `FTRAPcc`
  (vector 7) with a format 2 frame holding `address` as the PC and `pc` as
  the instruction address, BSUN (vector 48) with a format 0 frame holding
  `address`, the instruction to retry. With the 1.2 delivery (section 2),
  vectors 49 to 54 carry format 3 for a completed move out, with the PC
  after it and the address written, or format 0 for an exception held
  from an earlier instruction. The host dispatches the exception before
  prefetching at the stopped PC. For an opcode-only exit at `$DFEFFE`,
  for example, it does not read the custom register at `pc + 2`.
  The host enters the handler with supervisor SR and trace cleared, the
  frame on the supervisor stack and the PC from the existing
  `vectorSlot()` lookup. An unset vector reaches the host's fault stub,
  where vectors 7 and 48 to 54 can enter the running task's `tc_TrapCode`.
  `AddTask()` fills a zero `tc_TrapCode` from the current 68k ExecBase
  `TaskTrapCode` and preserves any nonzero value. Dispatch checks the
  address before using it.
  With the default task handler, dispatch reports the original exception
  before the stub executes, with the CPU frame already on the stack.
  For this fallback the host checks stack room for the delivered frame
  format, the vector longword and an immediate chain to the saved fault stub.
  An odd handler address faults the program for a runner still executing.
  A stopped AddTask runner can finish an interpreter exception entry with
  its fault report suppressed and unwind at the next instruction boundary.
  A pending trace at the trapping instruction is lost. An arithmetic report needs the
  delivery capability, format 0 or 3 and an even stacked PC. The host
  stops the program if any of these checks fail.
- The host delivers a step report (section 2) the same way after taking
  back the interpreter's Line-F entry. A format 0 report counts no
  executed instruction on either route. Any other vector from the step
  stops the program at the instruction.
- The interpreter treats the RTE of a format 3 frame as a format error.
  Inside the Line-F fallback of a domain made with the 1.2 delivery the
  host takes that entry back and returns as the 68040 does: SR and PC
  from the frame, the effective address dropped. This requires supervisor
  mode and all 12 bytes of the frame in program memory. A task handler
  drops the vector longword with `addq.l #4,sp` before RTE. The host temporarily
  points vector 14 at its RTE using the existing `vectorSlot()` and
  `pokeVectorSlot()` helpers. The format error stays if the slot cannot
  be borrowed, outside this fallback or without delivery. An odd PC in
  the frame stops the program as a fault.
- `M68KEmu_EngineRead()` and `M68KEmu_EngineWrite()` return 1 when a program
  has faulted or the CPU's AddTask runner was removed, including after a
  host access that released the lock. A backend can return normally. The
  slice and FPU wrappers discard its result after `engLeave()` on fault or
  removal. An unexpected `STOP_HOST`, `STOP_FAULT`, or a failed `run()`
  faults a live program whose runner is still eligible to execute.
  The enclosing run returns 20
  for an engine fault. The diagnostic gives the PC and opcode, with
  backend exit text for an unexpected stop when the backend supplies it.
- Both `run()` and `fpu_step()` are marked active on the context while a call
  is out (`eng_active`, `eng_caller`). A host MMIO write to Paula audio
  registers may release the program lock while waiting on native audio I/O;
  other tasks stay on the interpreter during that window, and any peer that
  needs an engine call (`cpu_create`, `fpu_get_state`, `fpu_set_state`,
  `fpu_step`) or enters or restores `Forbid()`/`Disable()` waits on the
  engine's waiter list until the active call leaves, drains retired CPUs,
  flushes deferred invalidation, and moves those waiters onto `ctx->gil`.
  The caller yields at its next boundary where it may yield. A callback,
  `Forbid()`, `Disable()`, an interrupt the task serves, or a nested hold of
  the lock can delay that boundary. The waiters then get the lock in
  arrival order behind any task already queued. The caller queues behind
  all of them. A pending interrupt waits for the active call to return,
  and that return wakes the tasks that wait on the chipset. Removing an
  AddTask runner waiting for the engine moves it to the program lock queue
  so it can unwind before the active call returns. Stopped waiters join
  in removal order. The remover suppresses its saved Forbid and Disable
  nesting between polls and waits for an idle engine before restoring it
  if that nesting is still needed. Detaching the runner inside an active
  MMIO call leaves `eng_active` and `eng_caller` set until `engLeave()`.
  The remover can continue on the interpreter while the call is blocked.

The map (section 4) has the first page as a range written through the host
(the low-memory guard and the host's stubs), the CIA and custom chip pages
as ranges read and written through the host, and the bitplane range as a
range written through the host while a program draws into a screen's
planes. `generation` is incremented when a thunk changes that last range.
The host's `read` and `write` call the interpreter's own access functions
on the CPU that makes the access. When an instruction that performs a store
overlapping a range with both `M68KENG_RANGE_READ_HOST` and
`M68KENG_RANGE_WRITE_HOST` completes without a host abort, `run()` ends at
that instruction's boundary. This range-overlap rule is conservative: ignored
custom writes, CIA-page backing-RAM writes, and partial transfers that
straddle memory's end while overlapping a read/write host range yield too;
direct RAM writes, write-only host ranges (first page and bitplanes), and
transfers wholly outside memory do not. Exit precedence depends on the
boundary: for a mid-block store followed by another ordinary instruction, the
generated slow stub exits with `STOP_BUDGET`; if the next decoded instruction
in the same block is an A-line or fault, the stub skips its yield check and
the block takes that exit (`STOP_ALINE`, `STOP_EXCEPTION`,
`STOP_UNSUPPORTED`, or `STOP_PC_OUTSIDE`, or `STOP_BUDGET` for a cached
Line-F FPU candidate) even when the store reaches the slice budget; for a
block-end store or a non-trapping FPU store, C checks budget exhaustion first
(`STOP_BUDGET`) and then yield (`STOP_ALINE` if PC holds an A-line opcode,
otherwise `STOP_BUDGET`); a trapping FPU move-out reports its synchronous
`STOP_EXCEPTION` (format 3) ahead of both budget and yield, and `m68kemu`
delivers that synchronous FPU exception before returning to the outer loop's
next chipset interrupt poll. In every other non-terminal outcome the outer
loop polls pending chipset interrupts before the next 68k instruction
executes.

If the same instruction writes both MMIO and a translated word, the
engine discards any decoded exit at the continuation. After a successful
store it checks the budget first and then checks memory for an A-line,
as at a block end.

Selection. The environment variable `M68KEMU_CPU` is read once per
`RunHunk`/`RunFile` call, before the program is loaded (local variable
first, then global):

| value | run |
| --- | --- |
| unset, empty | the interpreter, exactly as without this code, and no diagnostic |
| `interpreter` | the interpreter; one line says so |
| `jit` | the engine under the interpreter. If the library is absent, its function gives no table of interface 1.0, `domain_create` fails or the engine CPU of the program cannot be made, the call returns -1 with a diagnostic and no guest instruction runs |
| `auto` | as `jit` when all of that works, otherwise the interpreter, with the reason in the line |
| anything else, or a value too long for the host's buffer | the call returns -1 with a diagnostic |

Only standalone aarch64, riscv64 and x86_64 builds install
`ENVARC:M68KEMU_CPU` containing `auto` alongside `m68kjit.library`.
Setting `M68KEMU_CPU` to `interpreter` selects the interpreter.

With the variable set, one line per run says what runs the program: the
engine's `name` and interface version, with the MC68040 FPU when the
profile was selected (section 2), or the interpreter and why. With the
profile, FPU instructions run on the engine in its slices and through
`fpu_step` from the interpreter's Line-F; without it they are Line-F
exceptions, as on an LC040. Once root CPU selection is final and before
the first instruction, the host sets the 68k ExecBase `AttnFlags` to 0x007F
with the active FPU profile or 0x000F otherwise, including `auto` fallback.
The extra bits are `AFF_68881`, `AFF_68882` and `AFF_FPU40`. They do not
require 1.2 exception delivery. Child tasks and callbacks share this word
for the whole run. The dedicated input handler CPU still has no FPU. After a
run with the engine a second line gives its counters (`get_stats`) and the
number of instructions the interpreter ran, so that a run is never reported
as more of the engine's than it was. An engine CPU that cannot be made for
a later process or nested call leaves that CPU with the interpreter, with
one line.

The start and counters lines are recorded as Information in `log.resource`.

Invalidation (section 8) is called for all memory at the three loaders,
`M68KEmu_SetupLibBase`, `M68KEmu_SetupDeviceOrResource`, the two stubs that
thunks write into the heap, the
exec calls `CacheClearU`, `CacheClearE` and `CacheControl`, and at CINV or
CPUSH.

Teardown follows section 9. An engine CPU is destroyed with its interpreter
CPU, the program's own before `m68k_ts_drop`. `M68KEmu_DestroyContext`
destroys the domain after the last CPU and before it frees the program's
memory, then closes the library.

A task that ends in a chipset interrupt handler releases the levels it was
serving and wakes tasks waiting on the chipset.

Limits of this host side:

- The interpreter stays linked and needed.
- The instruction ring of `M68KEMU_TRACE` has one entry per engine slice.
- An asynchronous interrupt can be late by one slice, or until a peer's
  engine call returns if it released the program lock; when an instruction
  whose store overlaps the CIA or custom chip ranges completes without
  aborting, the slice ends at that instruction's boundary (a synchronous FPU
  move-out exception takes precedence over the next interrupt poll).
- `m68kjit` reads the continuation from current memory (section 8).
  In uninterrupted interpreter execution, a word already fetched before
  a store keeps its old value in Moira's queue. For `MOVE.W D1,(A0)`
  this can affect the next opcode. For `MOVE.W D1,-(A0)` it can also
  affect the word after it. A move from memory to an absolute long
  address fetches both words after writing.
- If code changes during a run through something other than the program's
  own stores, cache calls or library calls, `m68kjit` may see the change
  only on the next entry into the engine.

## 11. Scope

Version 1.0 is for one processor. It claims no SMP, MMU, FPU,
full 68040 coverage, PPC, mid-run backend switching, serialized CPU state or
live migration of a run. Capability bits for some of these are reserved
only. Unsupported instructions are reported truthfully, never skipped.
