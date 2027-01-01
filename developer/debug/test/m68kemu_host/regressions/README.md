# Focused host regressions

Run from the repository root:

```sh
make -C developer/debug/test/m68kemu_host test-memory-bounds
make -C developer/debug/test/m68kemu_host test-memory-bounds-sanitize
```

The ordinary bounds regression also runs with the host Makefile's `test`
target. The sanitizer target is optional. `PYTHON` and `CXX` select the
interpreter and compiler; `MEMORY_BOUNDS_ARGS` passes runner options, such as
`--build-dir /tmp/m68kemu-memory-bounds`, to either target. The runner can
also be invoked directly as `python3 regressions/run_memory_bounds.py` from
the host test directory.

These tests require Python 3.9+ and a C++17 compiler, with ASan/UBSan for
`--sanitize`. `--cxx` selects the compiler; `--source-root` tests another
AROS source tree. By default, generated files and executables use a temporary
directory that is removed afterwards; `--build-dir` retains them for inspection.

The runner compiles four accessors from `m68kemu_intern.h` and four memory
callbacks from `m68kemu_moira.cpp`, extracted verbatim. The fixture supplies
only the context fields they use, CPU method declarations and recording
custom-register/guard collaborators. It does not copy their implementations.
Guest `ULONG` addresses are explicitly 32-bit; the range oracle uses a
64-bit sum independently of the production checks.

The corpus covers zero/tiny arenas, the last complete word/longword,
partial accesses, the arena end and wrapping addresses near `UINT32_MAX`.
Rejected writes must leave all bytes unchanged. Special-address controls
preserve custom-register dispatch, return sentinels and, where present,
the low-vector guard and nested callback sentinel.

No AROS SDK, NDK, application binary or Moira submodule is needed for these
function-level host tests. They do not constitute a full library build,
CPU instruction test or AROS target acceptance. Leak detection is disabled
by default for sanitized runs; it can be configured with `ASAN_OPTIONS`.

## Classic private MemHeader regression

Run from the repository root:

```sh
make -C developer/debug/test/m68kemu_host test-memheader
make -C developer/debug/test/m68kemu_host test-memheader-sanitize
```

The ordinary regression is also a prerequisite of the host Makefile's
`test` target. It needs Python 3.9+ and a C99 compiler; the optional sanitizer
target needs ASan/UBSan. `PYTHON` and `CC` select those tools, and
`MEMHEADER_ARGS` passes runner options such as `--build-dir /tmp/memheader`.

The existing absolute source/include paths also allow focused targets to run
from another directory with `make -f /path/to/m68kemu_host/Makefile`.
A passing focused regression is separate from a passing complete host
suite: these fixtures do not supply the general native API/CPU stub set
used by the three older C++ binaries.

The runner extracts the complete classic `Allocate()`/`Deallocate()` handler
block, the 32-bit accessors and shared low-write policy verbatim from production sources. It obtains
the classic field offsets from `m68kemu_offsets.h`. The C fixture supplies
only the context fields, guest registers and low-write trap collaborator
those functions use. No SDK, CPU core, application binary or C++ runtime
is required. Guest `ULONG` values are explicitly 32-bit.

The tests cover first-fit allocation, rounding, exact removal and splits,
ordinary failure, coalescence on both sides and outward rounding of unaligned
frees. Malformed inputs include partial or wrapped headers and spans,
misaligned chunks, zero or invalid sizes, cycles, descending or overlapping
lists, double frees, understated `mh_Free`, late corruption after an early
fit, and protected low-vector metadata writes. Every refusal must preserve
the complete arena without even attempting a discarded low-vector write.
A caller may overstate `mh_Free`, including on an empty list. Successful
operations retain that surplus; an understated count or overflow on free
is refused. Allocation and free find and retain their neighbours during
one complete validation scan, so neither searches the list a second time.
The scan still costs O(n), even for an early fit: checking a possibly
corrupt tail before mutation is intentional. This is not a timing claim.
A fragmented 1,024-node fixture records production 32-bit reads and bounds
them to two per node plus constant overhead, for both calls.
The memory-bounds regression independently checks the shared write rule
at every start address around the protected low-memory region.

An independent bitmap/interval oracle checks 12,000 deterministic randomized
operations. A valid list with more than one million chunks verifies that
traversal is bounded by arena capacity rather than an arbitrary node limit.

The native Exec private-pool example in `rom/exec/allocate.c` initializes
`mh_First` and `mh_Free` without initializing `mh_Lower` or `mh_Upper`.
The handlers therefore validate the complete actual chunk spans in the
guest arena and a free-byte sum no larger than `mh_Free`, without requiring those bound
fields, node type or attributes. They preserve the classic eight-byte
chunk alignment and `Deallocate()`'s outward rounding documented in
`rom/exec/deallocate.c` and implemented by `stdAlloc()`/`stdDealloc()` in
`rom/exec/memory.c`. Adjacent input chunks are accepted. The bridge can
reject overlap with an existing free chunk, but a private caller remains
responsible for freeing only memory it owns; this change adds no allocation
ownership ledger. All metadata is validated before committing any write.

To test a frozen earlier implementation without changing the checkout:

```sh
python3 developer/debug/test/m68kemu_host/regressions/run_memheader.py \
  --thunks /path/to/earlier/m68kemu_thunks.c
```

## Guest Exec heap alignment

```sh
make -C developer/debug/test/m68kemu_host test-heap-alignment
make -C developer/debug/test/m68kemu_host test-heap-alignment-sanitize
```

The host `test` target uses the ordinary fixture. The MemHeader runner's
heap mode also extracts the global heap functions and Exec allocation
thunks. The fixture checks eight-byte alignment for `AllocMem`, `AllocVec`
and `AllocPooled`, and calls `Allocate` on a private `MemHeader` built
inside an `AllocMem(0x4000)` block after a four-byte allocation. It checks
that `AllocAbs` returns the requested address, preserves a leading
eight-byte chunk, and restores the free list and `AvailMem` counts on free.
`HEAP_ALIGNMENT_ARGS` accepts runner options such as `--source-root` for a
baseline or `--prepare-only --build-dir /tmp/heap-alignment` for extraction.

To run the exact C fixture on another target, prepare its production includes
without compiling or executing a host binary:

```sh
python3 developer/debug/test/m68kemu_host/regressions/run_memheader.py \
  --prepare-only --build-dir /tmp/memheader-target
```

Compile `regressions/test_memheader.c` with that directory on the target C
compiler's include path. It uses only the C library and needs about 17 MB
for its largest case. These function-level checks are separate from a full
library build, instruction emulation and application or AROS acceptance.
Sanitized runs default to disabling leak detection; `ASAN_OPTIONS` can
override that choice.


## Thunk tables

Run from the repository root:

```sh
make -C developer/debug/test/m68kemu_host test-thunk-tables
```

The check is also a prerequisite of the host Makefile's `test` target. It
needs Python 3.9+ and no compiler; `PYTHON` selects the interpreter, and
`--source-root` checks another AROS source tree when the runner is invoked
directly.

A 68k program calls a library function by its offset, and the thunk tables
of `m68kemu.library` map each offset to the code that converts the call. The
runner reads every `M68KThunkEntry` table in `rom/m68kemu` and requires each
offset to be a positive multiple of 6. For the hand-written dos.library
table it also requires, at each offset, the function that `rom/dos/dos.conf`
has there, and it lets each thunk read only the registers that function
takes (A6 and A7 aside). `dos.conf` follows the AmigaOS dos.library layout,
the one 68k programs are built for. Before it reads the tree, the runner
checks itself on a small table with one fault of each kind.

The register check reads the body of each thunk, not the helpers it calls,
and the name and register checks cover the dos.library table only: the
`.conf` files of some other libraries do not follow the AmigaOS offsets for
every function. A pass says nothing about what a thunk does with the values
it reads.

## GELS calls

```sh
make -C developer/debug/test/m68kemu_host test-gels-program
make -C developer/debug/test/m68kemu_host test-gels-program-sanitize
```

The fixture checks what `InitGels` writes and refuses, that `GetGBuffers`
returns FALSE, and that no GELS vector calls native graphics.
`GELS_PROGRAM_ARGS` passes options such as `--source-root PATH`.

## Requested root-stack reservation

Run from the repository root:

```sh
make -C developer/debug/test/m68kemu_host test-requested-stack
make -C developer/debug/test/m68kemu_host test-requested-stack-sanitize
```

The ordinary fixture is part of the host Makefile's `test` target. It needs
Python 3.9+ and a C99 compiler; ASan/UBSan are optional. `PYTHON` and `CC`
select those tools. `REQUESTED_STACK_ARGS` passes runner options such as
`--source-root /path/to/AROS` and `--build-dir /tmp/requested-stack`.
Use a fresh build directory; the default temporary directory is removed.

The runner extracts the actual context constructors, eight global heap
functions, memory accessors and task-shadow stack writer, and
`thunk_exec_StackSwap` from `m68kemu_thunks.c`. It reads their
constants and the native allocation flags from the same source tree. The
recording C fixture supplies controlled context fields and native allocation,
initialization and task-identity collaborators; guest `ULONG` is 32-bit.

The cases cover the legacy constructor, zero/small requests, 1 MiB, eight-byte
rounding, the maximum reservation and wrapping/oversized values, both native
allocation failures, heap accounting and reservation around the CIA/custom
holes and ROM, absolute allocation refusal and the published task bounds.
The `stackswap` group checks that `StackSwap()` exchanges the bounds with the
pointer and a `FindTask()` refresh publishes them, for each task on its own,
through a nested swap and back, with nothing kept for a task without a state
of its own and nothing changed by `StackSwap(NULL)`.
Requests must be rejected before allocation if no terminal free chunk would
remain above the ROM. The fixtures preserve the stack and ROM sentinels and
check allocation cleanup explicitly. Sanitized runs disable leak detection
by default; `ASAN_OPTIONS` can override it.

`--prepare-only --build-dir /tmp/requested-stack` emits the actual production
includes without compiling or executing a test. These focused checks do not
compile the native launch translation unit, model native struct layouts or
locks, execute the CPU, or qualify a complete library or application.


## Process stack fields

I use `make test-process-stack` to check the guest Process stack projection
and `make test-process-stack-sanitize` to run the same cases with ASan and
UBSan. I can point the runner at a different source tree with
`PROCESS_STACK_ARGS="--source-root /path/to/AROS"`.

The fixture uses the real Process lookup, stack publisher, CreateNewProc,
CreateProc, child entry, FindTask and StackSwap bridge code. I check the
root allocation and launcher handoff, the child's stack before it runs and
from its entry and exit code, named lookups, a swap and restore, and cleared
addresses after the child returns. I use a modeled native scheduler and
guest A7 register for these checks.


## Pointers returned by native functions

Run from the repository root:

```sh
make -C developer/debug/test/m68kemu_host test-native-returns
make -C developer/debug/test/m68kemu_host test-native-returns-sanitize
```

The check is also a prerequisite of the host Makefile's `test` target. It
needs Python 3.9+ and a C99 compiler, with ASan/UBSan for the sanitizer
target. `PYTHON` and `CC` select them; `NATIVE_RETURNS_ARGS` passes runner
options such as `--build-dir /tmp/native-returns` or `--static-only`.

A native pointer does not fit a 32-bit register on every target, and on a
target whose memory lies below 4 GB, such as raspi-aarch64, it fits but can
look like an address of the program. The dispatcher's test of the upper 32
bits cannot tell such a pointer from a number, so the thunks translate the
pointers they return with `m68k_native_out()`.

The runner first reads `m68kemu_thunks_gen.c`: no generated thunk whose
native function returns a pointer, by the return type in the library's
`.conf`, may return the value of the native call as it is. The functions
that `returns_arg_pointer()` in `m68kemu_moira.cpp` lists are left to the
dispatcher. It checks itself first on two thunks that are right and one
that is not. On a tree before this check, 120 of the 155 such thunks return
the native value as it is.

It then compiles `m68k_native_out()`, `m68k_bptr_out()`, `m68k_bptr_in()`,
`m68k_to_host()` and `m68k_to_host_or_shadow()`, taken verbatim from the
sources, with `test_native_returns.c`: a pointer into the program's memory
becomes its address; native pointers at 0x003FEC70, 0x7FFF0000, just past
the program's memory and above 4 GB become handles that lead back to them;
the same pointer gives the same handle. No pointer is dereferenced. The
check does not run a thunk or a 68k program.

## ReadArgs and FreeArgs

Run `make -C developer/debug/test/m68kemu_host test-readargs` or
`test-readargs-sanitize` from the repository root. The runner extracts
the DOS argument and object thunks, shadow and handle operations, and
memory accessors. A recording native parser checks the supplied source,
help and work buffer. The fixture checks result copies, cursor and flag
updates, error cleanup, both release orders for a `DOS_RDARGS` shadow,
and a program-built structure alongside the D3-zero handle. It does
not run the native parser or a 68k program.

## Process streams

Run from the repository root:

```sh
make -C developer/debug/test/m68kemu_host test-process-streams
make -C developer/debug/test/m68kemu_host test-process-streams-sanitize
```

The ordinary fixture is part of the host Makefile's `test` target. It needs
Python 3.9+ and a C99 compiler; ASan/UBSan are optional. `PYTHON` and `CC`
select those tools. `PROCESS_STREAMS_ARGS` passes runner options such as
`--source-root /path/to/AROS` and `--build-dir /tmp/process-streams`.
Use a fresh build directory; the default temporary directory is removed.
The fixture is built with `-std=c99 -Wall -Wextra -Werror`, so a compiler
warning fails the target; the sanitizer target adds ASan and UBSan without
recovery.

The runner extracts the actual launch function `setup_and_execute`, the
BPTR handle translators with `m68k_bptr_drop`, the Process stream helper
and the selector helper when the tree has them, `m68k_process_of`, the
shadow registry (`shadow_register`, `shadow_lookup`, `shadow_remove`), the
complete initial Process block of the ExecBase shadow, the `Input` and
`Output` thunks, and the thunks registered for `SelectInput` (LVO -294) and
`SelectOutput` (LVO -300): the manual ones when the dos.library table
registers both, else the generated ones. When the tree has it, it also
extracts the handling of a new process at an ended one's native address
(`m68k_process_forget`). It also extracts the manual `Cli` thunk registered
for LVO -492. It checks in the dispatcher's source that manual
thunks are tried before generated ones. It reads the handle and registry
limits, the Process and CLI offsets and the `NP_` and tag constants from
the same source tree and its public headers.
The offset of `pr_CES` is fixed in the runner and checked against the
generated shadow layout, so it does not come from the helper under test.
The recording C fixture supplies the native task and its streams, the
native selectors, the layouts, the allocations and the tag capture; guest
`ULONG` is 32-bit and native `BPTR` is 64-bit. The `Input` and `Output`
thunks do not use their CPU argument: the fixture switches the
unused-parameter warning off around that one include and nowhere else.

The fixture runs 113 checks in four groups. The 32 launch checks cover a
child on the synchronous route that inherits the caller's 64-bit input,
output and error streams, also when the error stream is NULL or is the
output stream, with the lifecycle tags unchanged and no stream marked for
closing, so that every stream stays borrowed from the caller; a failed
child creation, which returns failure, releases both directory locks and
closes no caller stream; the direct route for a zero stack, with its
startup message, window pointer and directory handling unchanged; and an
early setup failure, which starts neither route. The 32 projection checks
cover the three stream fields of the guest Process as translated handles
that convert back to the exact 64-bit native value: for the initial
Process, after an owner refresh that follows a changed stream, for a new
other Process with its own shadow, and for that Process seen again, which
keeps its guest address. An aliased output and error stream share one
handle, and a plain Task stays supported and exposes no stream field. The
fixture models the documented close tags only; no native child runs.

The 41 ownership checks cover what in the three stream fields is the
program's and what is the module's. A handle, NULL, a copy of another
field's handle and a number that is no handle, each stored by the program
in a field of its own Process, stay through refreshes made by its own task
and by another. A native change of a stream is shown at the next refresh
and replaces a stored value, also when the new stream got the handle value
of a dropped one. `SelectInput` and `SelectOutput` show the chosen stream
in the field at once, return the stream before, and win over a stored
value even when they choose the stream that is already the native one; a
value stored after them stays. A parent and its children keep their own
stored values, a new child starts with its own native streams, and a
child's selector changes nothing of its parent. A plain Task shows no
stream. `Input()` and `Output()` answer from the native Process: they
agree with the fields until the program stores a value itself, and a
stored value is kept and read back without redirecting them. A new process
at an ended one's native address gets a guest Process of its own. A
projection that got no handle because the handle table was full is made
when a handle is free again. An entry registered into a registry slot that
a removal vacated starts with no stream state, and an entry that a removal
moves keeps its state. A root Process whose registration is refused, or
that has no Task layout, is not published and its guest block is released,
as when there is no guest memory. No check of this group stands inside a
loop.

The 8 userdata checks cover `tc_UserData`, which belongs to the task
(exec/tasks.h) and has no row in the Task layout. The runner takes the rows
of the actual generated Task table, and the fixture's sync writes those
fields and no other byte; a row for `tc_UserData`, where a tree has one, gets
a native pointer's bits, as the shadow sync of a native task gives it. The
fixture's heap hands out blocks it did not clear, as the actual one does. The
root Process starts with 0 there. A value the program stores in its own
Process, and 0 stored back, stay through `FindTask()` refreshes; a new
shadow of another Process and of a plain Task starts with 0, not the native
value, and each keeps what the program stores there, independently of the
others.

The 6 stack-bounds checks use the actual `m68k_task_stack`. The root Process
publishes the emulated stack's bounds; bounds the program writes in its own
Process (as a coroutine package does when it switches stacks itself) stay
through `FindTask()` refreshes, `tc_SPReg` and `tc_UserData` keep their
behaviour, a bound of 0 is filled in again, and another Process's shadow
keeps its synced bounds.

The 5 CLI checks use the initial and on-demand Process projections. With
a CLI, the thunk returns the byte address encoded by `pr_CLI` and the
fixture reads the guest `cli_Module` there. A Process without a CLI returns
zero on either path. A plain Task also returns zero.

The fixture prints a `FAIL:` line for a failed check, one
`GROUP <name>: <n> failed` line per group and a final
`process streams: <total> checks, <n> failed` line. Its exit status is 1 when
any check failed, which make reports as an error. The launch and
projection groups test the behaviour that the Process stream change
introduces: on a tree without that change the runner still prepares the
sources, without the stream helper, and checks in both groups fail. The
ownership group tests the rule that a refresh leaves a stored value alone:
on a tree whose refresh rewrites the fields every time, and whose
selectors are the generated ones, checks of that group fail and the other
two groups pass. On a tree whose Task layout has a row for `tc_UserData` and
whose refresh does not put the program's value back, 7 of the userdata checks
fail; on one that does not clear the field in the root Process, the first one
fails. Sanitized runs disable leak detection by default;
`ASAN_OPTIONS` can override it.

`--prepare-only --build-dir /tmp/process-streams` emits the actual
production includes without compiling or executing a test. These focused
checks do not model native struct layouts or locks, execute the CPU or a
native child, or qualify a complete library or application.


## Initial Process arguments

Run from the repository root:

```sh
make -C developer/debug/test/m68kemu_host test-initial-arguments
make -C developer/debug/test/m68kemu_host test-initial-arguments-sanitize
```

The ordinary fixture is part of the host Makefile's `test` target. It needs
Python 3.9+ and a C99 compiler; ASan/UBSan are optional. `PYTHON` and `CC`
select those tools. `INITIAL_ARGUMENTS_ARGS` passes runner options such as
`--source-root /path/to/AROS` and `--build-dir /tmp/initial-arguments`.
Use a fresh build directory; the default temporary directory is removed.
The fixture is built with `-std=c99 -Wall -Wextra -Werror`, so a compiler
warning fails the target; the sanitizer target adds ASan and UBSan without
recovery.

The runner extracts the launch function `setup_and_execute`, the BPTR
handle translators, the Process stream helper when the tree has it,
`m68k_process_of` and the complete initial Process block of the ExecBase
shadow, with the constants of the Process stream regression. The fixture
has that regression's launch and projection groups, the same 64 checks,
which need the Process stream change in the same way, over a recording
registry of its own, and one more group.

The 70 argument checks run the launch through both routes, the direct one
and the synchronous child, for three argument strings, an empty string and
a NULL pointer. They check that the launch returns the execution result;
that the context holds the final guest argument pointer and the exact size,
with a zero pointer for the empty and the NULL case; that the guest Process
carries that pointer in its argument field, published by the launch itself,
since the fixture executes no guest code; that the published bytes equal
the caller's and end with a NUL; that the automatic library opening already
sees the final pointer and size; that an owner refresh keeps the Process
and its argument field; and that the child route passes the caller's native
pointer unchanged in `NP_Arguments`, while the direct route creates no
child.

The fixture prints a `FAIL:` line for a failed check, the `launch`,
`projection` and `arguments` group lines, and a final line that still
carries the stream regression's label:
`process streams: 134 checks, <n> failed`. Its exit status is 1 when any
check failed, which make reports as an error. The arguments group tests
what the initial-arguments change introduces: on a tree that has only the
Process stream change, checks of that group fail and the other two groups
pass. Sanitized runs disable leak detection by default; `ASAN_OPTIONS` can
override it.

`--prepare-only --build-dir /tmp/initial-arguments` emits the actual
production includes without compiling or executing a test. These focused
checks do not model native struct layouts or locks, execute the CPU or a
native child, or qualify a complete library or application. `GetArgStr`
and `SetArgStr` have their own regression below.


## Exec ports, I/O requests, tasks, CopyMem and NewMinList

Run from the repository root:

```sh
make -C developer/debug/test/m68kemu_host test-exec-ports
make -C developer/debug/test/m68kemu_host test-exec-ports-sanitize
```

The ordinary regression is also a prerequisite of the host Makefile's `test`
target. It needs Python 3.9+ and a C99 compiler, with ASan/UBSan for the
sanitizer target. `PYTHON` and `CC` select them; `EXEC_PORTS_ARGS` passes
runner options such as `--build-dir /tmp/exec-ports`.

The runner checks that the exec table of `m68kemu_thunks.c` names the
hand-written thunks at -282 (`AddTask`), -288 (`RemTask`), -354 (`AddPort`),
-360 (`RemPort`), -390 (`FindPort`), -630 (`CopyMemQuick`), -654
(`CreateIORequest`), -660 (`DeleteIORequest`) and -828 (`NewMinList`), then
takes the top-level definitions of those thunks, `CopyMem` and the accessors
they use verbatim (after self-testing its extractor) and compiles them with
`test_exec_ports.c`. The fixture supplies the context
fields, the CPU registers, a heap and the native calls the thunks reach, and
records them. The runner also checks that Exec installs the manual table and
that dispatch completes a manual LVO before trying the generated table.
This protects -654, which exists in both tables.

The 90 checks: `AddPort` makes the message list of a port in the program's
memory empty, sets its type and names it for `FindPort`, once; a shadow that
is not a port, a port past the end of memory, and a port below 0x400 under
`low_guard` are left alone (and not named); a seventeenth port gets a
line in the log. A shadow of the `MsgPort` layout, as `CreateMsgPort()`
gives, is named for `FindPort` by the name in the program's copy, once, with
neither the copy nor the native port written, and `RemPort` takes it out; a
port registered by hand (type 4) is left alone and not named.
`FindPort` finds the program's port without asking the
system, a system port as a shadow, an unknown name as 0, and no longer
finds a port after `RemPort`. `CreateIORequest` gives the size asked for,
cleared, in the program's memory, with `ln_Type`, `mn_ReplyPort` and
`mn_Length` set, and NULL without a port or below 32 bytes;
`DeleteIORequest` refuses and logs a request still open in `ioreqs[]`, frees
`mn_Length` bytes once closed (ignoring malformed `mn_Length`), gives a closed
typed `IORequest` shadow back to the system, and leaves shadows of other
structures untouched.
`AddTask` passes the three 68k arguments to the task runner and returns
its result. `RemTask` of NULL or of the calling task stops that CPU.
`RemTask` logs a request for an unsupported task. A recording stub verifies
delegation of AddTask removal to the task code. `CopyMem` copies
inside the program's memory, overlapping spans as `memmove`, and refuses a
span that would run past the end. Under `low_guard` the destination follows
the rule of the program's own writes: a span that touches the reset vectors
(0-7) or the emulator's stubs and cells (0x100-0x1BF), also one that starts
inside them or runs across their end, is refused whole and nothing is written;
copies to the rest of the area below 0x400 are made and write no byte more.
The runner stops when the CPU's `write8`/`write16` no longer drop those two
ranges, since `m68k_guest_write_guarded()` repeats them.
`NewMinList` writes an empty list of 12
bytes in the program's memory and calls the native one for a system list.

On a tree without these thunks the runner stops at the table check. The
fixture does not run a 68k program, a native exec function or a device.

## Exec AddTask

Run from the repository root.

```sh
make -C developer/debug/test/m68kemu_host test-exec-addtask
make -C developer/debug/test/m68kemu_host test-exec-addtask-sanitize
```

The ordinary fixture is part of `make test`. It needs Python 3 and a C++17
compiler, with ASan and UBSan for the sanitizer target. Set `PYTHON` and
`CXX` to select tools. Pass runner options through `EXEC_ADDTASK_ARGS`.
Point `--source-root` at a checkout with the task trap thunks, the AddTask
runner and remote removal to run the same assertions against that source.

The runner extracts the Exec thunks, the task launcher, the shadow registry,
the context accounting, and the task CPU loop and frame setup. The fixture
records native calls and simulates 68k instructions. It checks the original
task address in D0, in FindTask by name and in the child, and in ExecBase.
It checks signalling and priority changes from the parent, the supplied
stack and entry registers, and the canary beyond the 92-byte Task. It checks
the default trap handler address, preservation of a supplied address and trap
data, trap masks, and `AllocTrap()` and `FreeTrap()` in the modeled runner.
The trap-code fixture exercises actual task-trap entry separately.
Cases cover normal return with or without finalPC, self-removal, parent exit,
invalid inputs and start failures. Remote removal cases cover teardown
before the first instruction even past the removal deadline, a stale task
address and reuse. Callback, interrupt, raised-IPL and nested-lock refusals
each log and let a fresh target run its entry and finalPC.
A blocked native call lets the parent remove the task, reuse its address
with `AddTask()` and signal the replacement before the old runner returns.
The fixture watches for late reads of the reused `tc_MemEntry` list and
checks that only the replacement frees its live blocks.
On ordinary exit validated allocations are freed after task state and
the registry entry are dropped. A
structurally broken list frees nothing. The engine fixture also covers
stack and port reuse. A surviving native port
can retain the signal Task of a task that ended. A surviving runner can
still hold the main Task or Process port address after the main process
ends, as a DOS child could on the base. A production limit is that ending
a task leaves already-held semaphores held, including grants from an
unfinished `ObtainSemaphoreList()`.

The core `test_moira_exec` binary also runs real 68k entry and final routines
over a supplied stack in the interpreter.

## Semaphore routing

Run from the repository root:

```sh
make -C developer/debug/test/m68kemu_host test-semaphore-routing
make -C developer/debug/test/m68kemu_host test-semaphore-routing-sanitize
```

The ordinary fixture is part of the host Makefile's `test` target. It needs
Python 3.9+ and a C++17 compiler; ASan/UBSan are optional. `PYTHON` and `CXX`
select those tools. `SEMAPHORE_ROUTING_ARGS` passes runner options such as
`--source-root /path/to/AROS` and `--build-dir /tmp/semaphore-routing`.
Use a fresh build directory; the default temporary directory is removed.
The fixture is built with `-std=c++17 -Wall -Wextra -Werror`, so a compiler
warning fails the target; the sanitizer target adds ASan and UBSan without
recovery.

A semaphore in the program's memory is handled by `m68kemu_tasks.c` directly,
while a native semaphore (reached through a handle or a non-BOOPSI shadow) is
forwarded to native Exec. When a 68k BOOPSI class keeps its instance data from
offset 0 of the object, a semaphore stored at the address of a shadowed BOOPSI
object (`SHADOW_BOBJ`) or class (`SHADOW_BCLASS`) must stay in the program's
memory rather than being handed to native Exec as a `struct SignalSemaphore`.

The runner verifies that `SEM_SHADOW_BOBJ` and `SEM_SHADOW_BCLASS` in
`m68kemu_tasks.c` match `SHADOW_BOBJ` and `SHADOW_BCLASS` in
`m68kemu_boopsi.c`, then extracts `m68k_to_host_or_shadow`, `m68k_in_mem`,
`m68k_read16`, `m68k_read32`, `m68k_write_allowed`, `m68k_write16`, and
`m68k_write32` from `m68kemu_intern.h` together with the semaphore layout
constants and helpers (`sem_count`, `sem_me`, `sem_handover`, `sem_withdraw`, `sem_wait`,
`sem_at_boopsi`, `sem_native`, `m68k_sem_init`, `m68k_sem_obtain`,
`m68k_sem_release`, `m68k_sem_list`, `list_addtail`, `list_remhead`) from
`m68kemu_tasks.c`. The fixture supplies the minimal context fields, memory
arena, handle table, shadow table, and recorded native Exec stubs.

The cases cover a plain semaphore in the program's memory,
a semaphore at a `SEM_SHADOW_BOBJ` address (init, obtain, nested attempt,
release, and list call), a non-BOOPSI shadow forwarded to native Exec, a
native semaphore handle (`FindSemaphore`), a semaphore at a
`SEM_SHADOW_BCLASS` address versus an adjacent non-class shadow type, shadow
precedence when multiple shadows share an address, and null or out-of-range
addresses. The wait cases simulate withdrawal at the head, middle or tail
of a queue and check the surviving handovers. Simulated grant rollback also
covers a shared grant with a surviving reader.

The fixture exits 1 on the first failed check with a `FAIL line <n>: ...`
message and prints a summary when the checks pass. On a tree with the other
required functions but without `sem_at_boopsi`, the runner omits the optional
definitions, passes `-DNO_SEM_AT_BOOPSI`, and the fixture fails when a
BOOPSI-object semaphore is routed to native Exec. Extraction requires
`sem_withdraw`. Sanitized runs disable leak
detection by default; `ASAN_OPTIONS` can override it.

These focused checks do not run the CPU or guest code, take a real Exec lock,
exercise multi-task contention, or qualify a complete library or application.

## Guest argument APIs

Run from the repository root:

```sh
make -C developer/debug/test/m68kemu_host test-argument-apis
make -C developer/debug/test/m68kemu_host test-argument-apis-sanitize
```

The ordinary fixture is part of the host Makefile's `test` target. It needs
Python 3.9+ and a C99 compiler; ASan/UBSan are optional. `PYTHON` and `CC`
select those tools. `ARGUMENT_APIS_ARGS` passes runner options such as
`--source-root /path/to/AROS` and `--build-dir /tmp/argument-apis`.
Use a fresh build directory; the default temporary directory is removed.
The fixture is built with `-std=c99 -Wall -Wextra -Werror`, so a compiler
warning fails the target; the sanitizer target adds ASan and UBSan without
recovery.

The runner reads the dos.library thunk table. When manual thunks are
registered for `GetArgStr` (LVO -534) and `SetArgStr` (LVO -540) it extracts
them with their two helpers; when neither is registered it extracts the
generated thunks; it refuses a table that registers only one of them. It
checks in the dispatcher's source that manual thunks are tried before
generated ones. It also extracts the Process lookup `m68k_process_of`, the
shadow registry (`shadow_register`, `shadow_lookup`, `shadow_remove`), five
memory accessors and, when the tree has it, the handling of a new process
at an ended one's native address (`m68k_process_forget`). It reads the
registry limit, the ExecBase, Process and CLI offsets, `NT_PROCESS` and
`ERROR_BAD_NUMBER` from the same source tree and its public headers. The
recording C fixture supplies the native task that is current, the native
argument accessors, the error value, the layouts, the guest heap, the CPU
registers and a counter for the low-write trap; the Task field sync and
the stack and stream writers are empty stand-ins. Guest `ULONG` is 32-bit.
The root Process is named both ways, as a launch names it: registered for
the current native task and published in the guest `ThisTask`.

The fixture runs 112 checks in four groups over a 4 KiB guest arena. The
16 semantics checks: `GetArgStr` returns the guest Process's own pointer
and sees a direct guest change of the field; `SetArgStr` publishes the new
guest pointer and returns the exact old one, also from and to NULL and for
an unchanged replacement; successful calls preserve `IoErr`; an empty
string in the last byte of the arena and a Process field that ends exactly
at the arena boundary are accepted. The 35 bounds checks: an old or a new
string pointer at or beyond the arena end, or an unterminated string in
its last byte, is rejected; a zero, out-of-range or boundary-straddling
guest SysBase and a zero or out-of-range guest `ThisTask` do not matter,
because the calling native task selects the Process: the getter returns
and the setter writes the caller's own argument; a Process whose field
straddles the arena end and a Process field in protected low memory are
rejected. Each rejection returns zero with `ERROR_BAD_NUMBER`, a rejected
setter leaves the Process field as it was, and no case reaches the
low-write trap. The 12 ownership checks: after a getter and a setter call,
also with an invalid replacement, the native argument accessors were never
called, the native Process's argument pointer is unchanged, and the
startup argument pointer, size and bytes are as they were. The 49 task
checks: a child made as `CreateNewProc` makes one has a guest Process of
its own whose argument field starts NULL; a parent and two children read
and set their own fields only, also through direct guest writes, with the
same string in two of them, with NULL, and in every order of calls; a
guest `ThisTask` that names another Process changes nothing; a task first
seen inside the call gets one registered guest Process; a plain Task has
its own structure; without a Task layout, without guest memory or with a
full registry the calls return zero with `ERROR_BAD_NUMBER`, register
nothing, release the guest block they took and change no other task's
field; with one registry slot left a Process, which needs an entry for
itself and one for its port, is taken back whole, a plain Task still takes
the slot, and with two slots the Process and its port are registered;
without a MsgPort layout a new Process is taken back whole; a new process
at the native address of an ended one gets a new
guest Process with a NULL argument, while the ended one's structure keeps
its bytes, its registry entries are gone and every other live entry and
argument stays; no call reaches the native argument accessors. No check of
this group stands inside a loop.

The fixture prints a `FAIL:` line for a failed check, the `semantics`,
`bounds`, `ownership` and `tasks` group lines and a final
`argument APIs: 112 checks, <n> failed` line. Its exit status is 1 when
any check failed, which make reports as an error. It tests the manual
thunks that the argument API change introduces: on a tree without them the
generated thunks are extracted instead and checks in every group fail. On
a tree whose manual thunks find the Process through the guest `ThisTask`,
the checks of the task group in which the caller is not the first Process
fail, and so do the getter and setter checks of the SysBase and `ThisTask`
cases. A tree that reads the type of a new Process's port through a
missing MsgPort layout would follow a NULL pointer: the runner sees that
in the source, the fixture does not make that one call there, and its
check fails. Sanitized runs disable leak detection by default;
`ASAN_OPTIONS` can override it.

`--prepare-only --build-dir /tmp/argument-apis` emits the actual production
includes without compiling or executing a test. These focused checks do not
model native struct layouts, execute the CPU, or qualify a complete library
or application. They do not cover how the initial arguments reach the
guest Process, which has its own regression above.


## Built-in math library versions

```sh
make -C developer/debug/test/m68kemu_host test-math-library-versions
make -C developer/debug/test/m68kemu_host test-math-library-versions-sanitize
```

The fixture runs the production `M68KEmu_SetupLibBase()` and checks the guest
header bytes. All six built-in math libraries report version 40 when there is
no native library. A native math library keeps its version and revision, and
an unrelated missing native library keeps version zero. The runner accepts
`--source-root`, `--build-dir` and `--prepare-only`.

## Math thunk operand order and condition codes

```sh
make -C developer/debug/test/m68kemu_host test-math-order
make -C developer/debug/test/m68kemu_host test-math-order-sanitize
```

The ordinary fixture runs with `make test`. It uses Python 3.9+ and a C11
compiler, with ASan/UBSan for the sanitizer target. `PYTHON` and `CC` select
the tools, and `MATH_ORDER_ARGS` passes runner options. For example,
`--prepare-only --build-dir /tmp/math-order` writes the extracted source.
`--source-root` selects another source tree, and `--math-source` selects an
earlier `m68kemu_math.c` while using the selected tree's thunk declarations.

The runner extracts the math helpers, thunks and library tables verbatim
from `rom/m68kemu/m68kemu_math.c`. The fixture supplies host register and
condition-code storage and calls each thunk through its library and LVO.
The 37 cases check the D0 return and condition codes for FFP subtraction
and division, all six compare/test calls, IEEE subtraction and division,
and the three power calls. The expected values follow the AROS math library
sources under `workbench/libs` and the m68k FFP compare/test implementations
under `arch/m68k-all/mathffp`. The vectors include a zero divisor, reversed
operands, an equal comparison and a double comparison whose inputs differ
only in the low word. This is a function-level host test.

## Native return flags and SetFunction

`make test-setfunction` and `make test-setfunction-sanitize` run 68k calls
through Moira's A-line dispatcher and RTE. The caller uses `MOVEA.L D0,A0`
before returning. The fixture checks D0 and SR for manual and generated
thunks, including the `SPDiv` override. A replacement installed by
`SetFunction()` branches on the original native entry's flags and returns
its own flags to the program.

## 68k library loading bounds

Run from the repository root:

```sh
make -C developer/debug/test/m68kemu_host test-library-loading-bounds
make -C developer/debug/test/m68kemu_host test-library-loading-bounds-sanitize
```

The ordinary fixture is part of the host Makefile's `test` target; the
sanitizer target is optional. `PYTHON` and `CXX` select the tools and
`LIBRARY_LOADING_BOUNDS_ARGS` passes runner options such as
`--build-dir /tmp/loading-bounds` or `--prepare-only`, which writes the
extracted sources and stops before the compiler.

The runner extracts `M68KEmu_LoadM68KLibrary`, `M68KEmu_AddLibrary`,
`M68KEmu_MakeFunctions`, `M68KEmu_MakeLibrary`, `m68k_count_vectors`,
`m68k_put_vectors`, `m68k_init_struct`, `m68k_library_abandon`, and the
manual-resident/reopen helpers from `m68kemu_m68klib.c`, `M68KEmu_ImageHunk` and
`M68KEmu_FreeImage` from `m68kemu_memory.c`, the memory accessors from
`m68kemu_intern.h` and the `M68K_*` constants they use from
`m68kemu_offsets.h`. DOS, the heap and the placement of the hunks of a
library image are recording fixtures; no CPU runs. The 60 cases
include 36 library-loading cases that load
well-formed libraries (relative function tables including exec's empty
vector for a zero displacement, a Resident in the second
hunk, every init table command, a base filled to its last byte, a function
tables with 5461 and 8191 vectors, and an 8192-vector table cut at 8191) and malformed ones: data sizes that wrap or exceed
containment, init tables and items outside the base or containment, an
init command with size code 3, pointer and function tables that run out of
containment, a Resident that is not whole inside its hunk or lies between
two hunks of the image, and each refusal on the way, which must give back
exactly the blocks of the attempt and nothing of the running program. The
program's entry point, segment start and load span must be its own again
after a library was loaded or refused. Eight cases keep the caller's
`IoErr()` across the loader's own file search and read: a missing library
leaves the caller's 0 and the caller's own error, not the error of the
probes, also for a path name, after a native file in `LIBS:` is passed over,
when the library is found after failed probes, and when the file cannot be
sized, gets no buffer or comes short. Seventeen cases exercise
`MakeFunctions()` and `MakeLibrary()` directly: address and signed `WORD`
displacement tables, zero entries receiving exec's empty vector (also at
vector 512, whose number does not fit in 8 bits), empty
and tables at the vector limit, `InitStruct()` application and failure rollback
(with pre-free engine invalidation), `libInit` tail-call queuing (`D0`
base, `A0` segList, `A6` SysBase), and refusals for oversized or
unterminated tables, odd or out-of-containment `libInit`, undersized
bases, a `lib_PosSize` at the 16-bit limit and refusal above that limit,
and allocation or containment failures. Seven cases cover
`AddLibrary()` recording, flags (`LIBF_CHANGED`/`LIBF_SUMUSED`/`LIBF_SUMMING`),
deduplication, containment/name/capacity refusals, and manual `!RTF_AUTOINIT`
`rt_Init` validation and full-table rejection. The fixture prints `ok` or `FAIL`
for each case and `m68kemu 68k library loading bounds: <cases> cases,
<n> failed, <checks> checks`; it exits with 1 when a case failed.

## Manual 68k library slot reservation and Open-slot containment

Run from the repository root:

```sh
make -C developer/debug/test/m68kemu_host test-manual-library-slots
make -C developer/debug/test/m68kemu_host test-manual-library-slots-sanitize
```

The ordinary fixture is part of the host Makefile's `test` target; the
sanitizer target is optional. `PYTHON` and `CXX` select the tools and
`MANUAL_LIBRARY_SLOTS_ARGS` passes runner options such as
`--build-dir /tmp/manual-library-slots` or `--prepare-only`, which writes
the extracted sources and stops before the compiler.

The runner extracts `M68KEmu_LoadM68KLibrary`, `M68KEmu_AddLibrary`,
`m68k_library_manual`, `m68k_library_ensure_room`,
`m68k_library_base_valid`, `m68k_reopen_alloc`, `m68k_reopen_write`,
`m68k_library_find_base`, `m68k_library_record`, `m68k_library_abandon`,
`m68k_init_struct`, `m68k_count_vectors` and `m68k_put_vectors` from
`m68kemu_m68klib.c`, `M68KEmu_ImageHunk` and `M68KEmu_FreeImage` from
`m68kemu_memory.c`, the memory accessors from `m68kemu_intern.h` and the
`M68K_*` constants they use from `m68kemu_offsets.h`. DOS, the heap, hunk
placement and `M68KEmu_Call68k()` are recording fixtures; no CPU runs.
For capacity cases, the fixture fills or nearly fills a 16-record table and
disables growth allocation. The 18 cases (233 checks) verify the
slot-reservation invariant across nested `AddLibrary()`, nested manual
`!RTF_AUTOINIT` loads, nested `RTF_AUTOINIT` loads, depth-2 nesting,
self-`AddLibrary()` deduplication, failed/invalid `rt_Init` slot release, rollback of
registrations made by a failed init,
wild out-of-containment reopen allocations, full 16/16 refusals, and
`[base - 6, base + M68K_SIZEOF_LIBRARY)` Open-slot containment (lower
boundaries 2/4/6/7 vs 8, upper boundaries, wraparound, and `low_guard`).
The fixture prints `m68kemu manual library slots: <cases> cases, <checks>
checks, <n> failed`; it exits with 1 when any case failed.

## 68k library table growth

Run from the repository root:

```sh
make -C developer/debug/test/m68kemu_host test-m68klib-table
make -C developer/debug/test/m68kemu_host test-m68klib-table-sanitize
```

The ordinary fixture is part of the host Makefile's `test` target.
`M68KLIB_TABLE_ARGS` accepts runner options such as `--source-root` for
testing a baseline tree and `--prepare-only` for extraction without a compiler.
The runner uses the production disk loader, AddLibrary, OpenLibrary lookup
and table cleanup with synthetic Residents and host allocator stubs. It opens
and reopens 36 distinct libraries, forces growth during a nested manual init,
injects allocation failures and checks recovery, and checks that cleanup
frees the host table. It inspects the queued reopen code and guest addresses.
The fixture does not run a guest CPU or require Moira.

## Hunk file loader

Run from the repository root:

```sh
make -C developer/debug/test/m68kemu_host test-hunk-file-loader
make -C developer/debug/test/m68kemu_host test-hunk-file-loader-sanitize
```

`HUNK_FILE_LOADER_ARGS` passes runner options as above. The runner extracts
`M68KEmu_LoadHunksFromMemory` and `rd32` from `m68kemu_memory.c`, the
accessors from `m68kemu_intern.h` and the `HUNK_*` numbers from
`compiler/include/dos/doshunks.h` and `m68kemu_offsets.h`. The heap is a
recording fixture; no CPU runs. The 33 cases read well-formed hunk files
(relocations between hunks and on the last longword, the 16-bit and
relative relocation forms, empty, attributed, symbol and debug blocks,
headers that number their hunks from 1) and malformed ones: hunks larger
than containment or with sizes that wrap, relocations to no hunk or past
their hunk, blocks after the last hunk ended, unsupported blocks, files cut
inside a block and a heap that answers outside containment. Every refusal
must give back every block of the load, write nothing outside the blocks
the heap handed out and leave the context's fields as they were. The
fixture prints one line for each case and
`m68kemu hunk file loader: <cases> cases, <n> failed, <checks> checks`.

## Seglist copy

Run from the repository root:

```sh
make -C developer/debug/test/m68kemu_host test-seglist-copy
make -C developer/debug/test/m68kemu_host test-seglist-copy-sanitize
```

`SEGLIST_COPY_ARGS` passes runner options as above. The runner extracts
`M68KEmu_LoadHunks` and, where the tree has them, `M68KEmu_ImageHunk` and
`M68KEmu_FreeHunks` from `m68kemu_memory.c`, the accessors from
`m68kemu_intern.h`, and `Tag`, `struct TagItem`, `TAG_DONE`, `TAG_USER`,
`GSLI_68KRELOCS` and the relocation list from `compiler/include`. A double
of `GetSegListInfo()` answers the relocation list; the heap is a recording
fixture; no CPU runs. The 22 cases copy seglists in order (relocations of
the three kinds, an empty segment, several groups) and refuse ones that are
not: a segment larger than containment or smaller than its own two words,
more segments than containment holds, a seglist dos has no node or list
for, a lost list, an unknown kind, a group or target the seglist does not
have, an offset past its segment, a bad group after a good one; a failed
allocation gives back what was placed. Two cases give a copy back, one of
more than a hundred segments. The fixture prints one line for each case
and `m68kemu seglist copy: <cases> cases, <n> failed, <checks> checks`.

These three fixtures, like the others here, are function-level host tests:
they do not run a CPU, load a real file or seglist through dos, or qualify
a complete library, emulator or application.

## Memory placement of DOS hunks

Run from the repository root:

```sh
make -C developer/debug/test/m68kemu_host test-hunk-memflags
make -C developer/debug/test/m68kemu_host test-hunk-memflags-sanitize
```

`run_hunk_memflags.py` extracts the seglist copy, the guest heap, and the
memory accessors. The fixture supplies `GSLI_68KHUNKMEM` and
`GSLI_68KRELOCS` through a DOS double and runs seven cases. It checks Chip
placement below the DMA limit and a relocation into the copied Chip hunk,
strict Fast placement, default placement with Fast preference and Chip
fallback, explicit requirements in chain order, absent or mismatched
tables, and rollback when Chip RAM is full.

The ordinary fixture is part of the host Makefile's `test` target.
Pass `--source-root /path/to/aros` to the runner or through
`HUNK_MEMFLAGS_ARGS` to use another checkout. The fixture supplies the
same metadata and runs all seven cases against either source. The native
DOS test `seglistrelocs` checks how DOS populates the tables from a hunk image.

## AllocBitMap result projection

Run from the repository root:

```sh
make -C developer/debug/test/m68kemu_host test-bitmap-result
make -C developer/debug/test/m68kemu_host test-bitmap-result-sanitize
```

The ordinary fixture is part of the host Makefile's `test` target. It needs
Python 3.9+ and a C99 compiler; ASan/UBSan are optional. `PYTHON` and `CC`
select those tools. `BITMAP_RESULT_ARGS` passes runner options such as
`--source-root /path/to/AROS` and `--build-dir /tmp/bitmap-result`.

The public-screen friend case registers a screen with the generated Screen
layout type and passes its embedded `BitMap` address to the allocation thunk.
The fixture checks that the exact native screen bitmap reaches `AllocBitMap()`.
The existing OpenScreen friend case exercises the other screen shadow type.
The window projection checks that WScreen reuses the public layout shadow
and prefers the OpenScreen address when both forms exist, even if the alias
comes first in the registry.
Use a fresh build directory; the default temporary directory is removed.
The fixture is built with `-std=c99 -Wall -Wextra -Werror`, so a compiler
warning fails the target; the sanitizer target adds ASan and UBSan without
recovery.

The runner extracts the actual manual `AllocBitMap` thunk, the shadow
factory, field synchronization, generated BitMap field table, destructor and registry (`shadow_create`, `shadow_destroy`,
`shadow_register`, `shadow_lookup`, `shadow_remove`), the bitmap
converters, memory accessors, the shared planar snapshot helper and owned
plane allocation/release/cleanup helpers, the DOS object code of an ExAll control
(`exall_control_new`, `exall_control` and the `FreeDosObject` thunk) and
the thunk registered for `FreeBitMap`, LVO -924: the manual one when the
graphics.library table registers it, else the generated one. It passes the
registry tag of an ExAll control on as the tree defines it, and checks
that the manual thunk is
the one registered for LVO -918 and, in the dispatcher's source, that
manual thunks are tried before generated ones. It reads the shadow and
handle limits, the Screen bitmap offset and the BitMap shadow layout from
the same source tree, and the memory/bitmap flags and DOS object types from
its public headers. The recording C fixture supplies the native allocation
and release of bitmaps and of DOS objects, the guest heap and the layout
lookup over a 32 MiB guest arena; guest `ULONG` is 32-bit and native
pointers are 64-bit. The guest heap records every live block with the size
it was allocated with and counts a free of a block that is not live, or
with another size, as bad. The native side hands out the one configured
bitmap or, for the lifecycle group, bitmaps of a pool, and counts each
one's releases.

The bitmap contract checks call the
thunk with a friend bitmap given as NULL, as a registered shadow, as a
Screen's bitmap, as a handle and as a guest planar structure, each with
three distinct, valid native bitmap objects. These replace the old synthetic
low/high pointers because projection now reads the native bitmap's fields.
Each time the guest receives the address of
a registered guest bitmap inside the arena and never the native pointer;
the width, height, depth, flags and the converted friend reach the native
call once and unchanged; the shadow is created and synchronized once; the
native bitmap is not released; the RastPort bitmap converter resolves the
guest address to the same native bitmap; and the `FreeBitMap` thunk
registered for LVO -924 hands that native bitmap back exactly once. The 16
failure checks: a
failed native allocation returns zero with nothing to release and no
shadow; a failed guest allocation, a full shadow table and a missing BitMap
layout each return zero, release the native bitmap exactly once and
register no shadow. The full table also releases the guest block that the
factory had taken, stays unchanged and logs its refusal once; the other two
leave no guest block behind.

The 33 lifecycle checks pair every allocation with its free. In 4096
turns, four times the registry's 1024 entries, each with a distinct native
bitmap, every allocation succeeds and after every free the registry and
the guest heap, in live blocks and bytes, are at their baseline, the freed
guest address resolves to nothing, each native bitmap is released exactly
once and the full-registry refusal is never logged. The same holds for
1100 turns in which the native address returns every time. With 1000
bitmaps alive together beside another entry, freed first-in, last-in and
alternating, every live bitmap still resolves to its own native bitmap
after each free. With the registry full the next allocation is refused as
before, and after one free it succeeds. A second free of the same guest
address, NULL, a handle, a Screen's embedded bitmap that is a second
address of an allocated native bitmap, a planar structure in the guest
arena, the guest addresses of entries of other types, an address outside
the arena and one inside a guest BitMap are not passed to the native call
and change nothing; after each of them the owner's address still frees
its bitmap exactly once. Without the BitMap layout the type cannot be
verified and nothing is passed on. The entry that a free moves into the
freed slot keeps its address, native pointer, type and stream state, and
a registration into the slot that the move vacated starts with no stream
state. An ExAll control made by the actual DOS object code is not freed as
a bitmap, and a bitmap is neither found nor freed as an ExAll control;
each is then freed once by its own call, with the 16 or 40 guest bytes it
was allocated with. No check of this group stands inside a loop: a loop
feeds counters and each counter is checked once.

The 51 projection checks exercise native depth-8 planar and depth-24/32
opaque results through the actual allocation thunk, generated field table
and field synchronization. Flags and Depth must come from the native
bitmap, including when its depth differs from the request. Classic planar
planes are copied into one guest block with the existing bounded snapshot
helper; the native bitmap then uses the same storage. Both directions of
pixel writes are immediately visible through the original native bitmap.
Before native `FreeBitMap`, the original raster pointers are restored;
the guest structure, copied planes and native ownership record are released
once even if the guest has changed its metadata or plane pointers. NULL
and all-ones source planes retain the snapshot helper's zero/one behavior
and are restored to their original sentinel values before native free.

HIDD, interleaved, special-format and oversized planar controls retain
native Flags and Depth but export no planes and allocate no plane storage.
Failure to allocate either the ownership record or the plane block must
roll back the guest structure, registry and native bitmap. Two projected
bitmaps freed in allocation order test removal from the ownership list;
32 repeated native-address reuse cycles check that no guest plane block or
ownership record stays behind. A bitmap the program never freed is not
freed at context cleanup either, as before this change: it gets its own
rasters back, with what the program drew copied into them, and its
ownership record is released. The existing datatype
fixture continues to exercise the same helper with read-only snapshots.

The source tree must register the manual `VideoControl` thunk at -708.
The runner extracts it with the tag converter, tag walker and the ColorMap,
ViewPort and ViewPortExtra layouts. A native stub answers queries so the
fixture can read the signed `DisplayClip` bounds through the program's item
and replay the SET without changing the list. It also checks a mode ID,
control tags and chained lists, a partial reply on error, a display handle
and the zero data left on projection failure.

The fixture prints a `FAIL:` line for a failed check, the `contract`,
`failures`, `lifecycle` and `projection` group lines and a final
`bitmap result: <total> checks, <n> failed` line. Its exit status is 1 when
any check failed, which make reports as an error. The contract and
failures groups test the result projection and the rollback that the
AllocBitMap change introduces. The lifecycle group tests the paired
`FreeBitMap` and catches a bitmap that stays registered after native free.
Sanitized runs disable leak
detection by default; `ASAN_OPTIONS` can override it.

`--prepare-only --build-dir /tmp/bitmap-result` emits the actual production
includes without compiling or executing a test. These focused checks do not
call graphics.library, qualify the target ABI, execute the CPU, or
qualify a complete library or application.

## CyberGraphX bitmap attribute

```sh
make -C developer/debug/test/m68kemu_host test-cgx-bitmap-attr
make -C developer/debug/test/m68kemu_host test-cgx-bitmap-attr-sanitize
```

The runner selects the thunk registered for LVO -96. The fixture checks
that a registered bitmap and an embedded OpenScreen bitmap reach the native
call, and that true attributes return the classic guest value
`0xffffffff`. False and nonboolean results keep their values.
The runner accepts `--source-root`, `--build-dir` and `--prepare-only`.

## CyberGraphX bitmap lock

```sh
make -C developer/debug/test/m68kemu_host test-cgx-bitmap-lock
make -C developer/debug/test/m68kemu_host test-cgx-bitmap-lock-sanitize
```

The runner extracts the registered `LockBitMapTagList`, `UnLockBitMap`
and `UnLockBitMapTagList` thunks. The recording fixture checks big-endian
LBMI results, an untouched long after each result cell, unknown tag
translation, and native handle recovery by either unlock call. An
inaccessible pixel address or a full handle table must release the native
lock and leave the program's result cells untouched.
The runner accepts `--source-root`, `--build-dir` and `--prepare-only`.

## Datatype object lifetime

`make test-datatypes-rdt1` checks the BOOPSI stand-in returned by
`NewDTObjectA()`, including first-use initialization of its dispatcher
and synchronization of the Gadget fields. It also checks filename
validation, clipboard units, sources with no filename, and disposal.
It checks that a truncated `GA_Previous` head is refused before native construction.
The optional sanitizer
target runs the same fixture with ASan and UBSan.

## Datatype attributes and layout

The same fixture checks translation of picture attributes for a 68k
caller, bitmap headers and colour tables, and invalidation of borrowed
bitmap stand-ins across layout and disposal. It substitutes native
datatype calls and does not run a 68k program.

## Generated shadow layouts

Run from the repository root:

```sh
make -C developer/debug/test/m68kemu_host test-shadow-layouts
make -C developer/debug/test/m68kemu_host test-shadow-layouts-sanitize
```

The ordinary fixture is part of the host Makefile's `test` target. It needs
Python 3.9+ and a C99 compiler; ASan/UBSan are optional. `PYTHON` and `CC`
select those tools. `SHADOW_LAYOUTS_ARGS` passes runner options such as
`--source-root /path/to/AROS` and `--build-dir /tmp/shadow-layouts`.
Use a fresh build directory; the default temporary directory is removed.
The fixture is built with `-std=c99 -Wall -Wextra -Werror`, so a compiler
warning fails the target.

`m68kemu_shadow_layouts.h` writes the m68k offset of a field as a number and
leaves the native side to the compiler of the target. The runner checks that
in three steps.

The checked-in header must be, byte for byte, what `gen_shadow_layouts.py`
writes from `m68k_offsets.txt`, and every row of its tables must be a
`SHADOW_FIELD()` row or the end entry, so that no native offset is a number.
The two `tc_UserData` lines of `m68k_offsets.txt`, of Task and of Process, must
name no member, and the header must have no row for the field: it belongs to
the task, so no sync may write it.

`gen_offset_extractor.py`, run over the sample header as its NDK, must name
in each probe the member it probes and in each size line the header of the
struct. These are the two columns the generator reads the native side from.

The generator's output for `shadow_layouts_sample.txt` is then compiled four
times around the structures of `shadow_layouts_sample.h`, without any change
to that output. The sample library node ends in a lock, as `struct Library`
ends in a `spinlock_t`, and the base that embeds it has four fields behind
it. The four builds give the lock 16 or 128 bytes and one value 4 or 8 bytes.
The fixture takes the SF_ types and the two table structs from
`m68kemu_shadow.h` and compares every row with an expectation that does not
use the generator's macros: the m68k offset, the native offset of this build,
the type, and that nothing else is set; then the end entries, the names, the
m68k sizes, the type numbers from 20 on, and the count. One struct of the
sample has no member and must get no layout; a field of 14 bytes and a field
without a member must get no row.

Across the builds the runner checks that the m68k offsets are those of the
sample file everywhere, that the four fields behind the lock lie 112 bytes
further with the larger lock while the other 25 do not move, and that the
value is `SF_PTR` with 8 bytes and `SF_LONG` with 4. A pointer member is
`SF_PTR` where the host's pointers have 8 bytes.

Each build prints `shadow layouts: 160 checks, <n> failed`; a failed check
prints a `FAILED` line and ends the run with status 1. On a tree whose
generator still takes two offset files the runner stops at the first step
and says so.

These checks compile the sample only. The real header needs the AROS headers
of a target, so that every member it names exists is shown by the build of
`m68kemu_shadow.c`, not here. The shadow engine itself does not run.


## CyberGraphX RastPort

```sh
make -C developer/debug/test/m68kemu_host test-cgx-rastport
make -C developer/debug/test/m68kemu_host test-cgx-rastport-sanitize
```

The runner selects the registered pixel thunks by LVO and exercises
their actual RastPort resolver. Recording native calls check all 13
vectors against guest-owned, shadowed and handled RastPorts. The fixture
also checks XRGB8 conversion for complete and short guest palettes. A short
palette copies complete entries and zero-fills the remaining native entries.
The runner also checks that the manual table includes GetCyberMapAttr at -96.
The runner accepts `--source-root`, `--build-dir` and `--prepare-only`.

## A 68k child without a guest Process

Run from the repository root:

```sh
make -C developer/debug/test/m68kemu_host test-child-projection
make -C developer/debug/test/m68kemu_host test-child-projection-sanitize
```

The ordinary fixture is part of the host Makefile's `test` target. It needs
Python 3.9+ and a C99 compiler; ASan/UBSan are optional. `PYTHON` and `CC`
select those tools. `CHILD_PROJECTION_ARGS` passes runner options such as
`--source-root /path/to/AROS` and `--build-dir /tmp/child-projection`.
Use a fresh build directory; the default temporary directory is removed.
The fixture is built with `-std=c99 -Wall -Wextra -Werror`, so a compiler
warning fails the target; the sanitizer target adds ASan and UBSan without
recovery.

`CreateNewProc` with `NP_Entry` starts a native process first and only then
makes the guest Process that the program is given. When that Process cannot
be made, the program is told that there is no child, and the native process,
which exists already, must not run anything of the program. With
`NP_Seglist` naming a seglist that dos loaded as 68k code, the child's code
is a copy of that seglist in the program's memory; a cancelled child is
going to run none of it, so the copy is given back at once. A child that
runs owns its copy when dos would unload the seglist at its end
(`NP_FreeSeglist`, TRUE unless the program gives FALSE; FALSE for the old
`CreateProc`) and gives it back after its last use; otherwise the copy
stays in the program's memory, as what the child published of it may.
Only a device request that this child itself left outstanding holds back
its owned copy, owned seglist record and stack; they are freed once those
slots are collected, released or resubmitted after completion, or at context
teardown, while another task's in-flight request does not hold them back.

The runner extracts the actual `create_proc`, `child_entry`,
`child_free_storage`, `m68k_child_hold_clear`, `m68k_child_holds_cleanup`
and `m68k_devices_take_hold` with the
record they share (`struct M68KChild`), `proc_name`, the two dos entries
`m68k_dos_CreateNewProc` and `m68k_dos_CreateProc`, the Process lookup
`m68k_process_of`, the registry (`shadow_register`, `shadow_lookup`,
`shadow_remove`), the forgetting of an ended process
(`m68k_forget_entry`, `m68k_process_forget`,
`m68k_native_process_forget`), the tag walker
(`item_ok`, `next_item`, `m68k_next_tag`), the copy of a seglist
(`M68KEmu_LoadHunks`) with, where the tree has them, the walk of a copy and
its release (`M68KEmu_ImageHunk`, `M68KEmu_FreeHunks`), and memory
accessors. It reads the registry limit, the handle base and the guest
Process offsets from the same source tree, the tags and two memory flags
from its public headers, and the relocation list dos keeps for a 68k
seglist (`struct HunkRelocGroup`, the `HUNKRELOC_*` kinds and
`struct HunkRelocTable`) from `compiler/include/dos/doshunks.h`. The
recording C fixture supplies the native side: a `CreateNewProc` that makes
a native process and does not run it, the program's lock with its owner,
the guest heap and the native heap with every block and its frees, the
layout lookup, a native seglist of two segments laid out as `LoadSeg()`
leaves it, with one longword dos relocated, a `GetSegListInfo()` double
that answers whether it is 68k code and its relocation list, and a stand-in
for the run of guest code that records each call and runs nothing. The test itself calls
the native entry that `create_proc` handed to `CreateNewProc`, after
`create_proc` has returned, as the scheduler runs the child once the parent
lets the lock go. That order is modelled cooperatively, one task at a
time; it is not a test of real SMP or of the native runtime. Guest `ULONG`
is 32-bit and native pointers are 64-bit.

The runner also extracts `m68k_to_host_or_shadow`, `m68k_task_shadow`,
`m68k_process_port`, and the `NT_MSGPORT` and `NT_MESSAGE` constants.
The selected source tree must provide the reuse helpers.
The reuse cases publish successive children at the first task's old native
address. They check fresh Process and port fields, `FindTask(NULL)`, the saved
first pair, and removal of the earlier child's entries. `test-process-curdir`
checks both Process directory fields and lock ownership through child exit.
The capacity cases check cancellation when the replacement's embedded port
cannot register, and the return of the first Process when a native seglist
launch lacks registry or heap space for a fresh Process and port.

The 18 creation checks follow
one child with an exit code from the call to its end: the guest Process
returned and registered with its port, one native process with the
module's entry and the child's record, the name copied, the count, the
hold and the guest stack taken before it runs, nothing run inside the call
while the parent keeps the lock, then the entry run once by the child
itself with the lock, on its stack, finding the same guest Process, the
exit code run with the entry's result, and afterwards the stack, the
count, the hold, the record and the lock given back once; no exit code
after a fault; the two stack size rules. The 9 refusal checks are the
cases in which no native process exists: no entry, an entry outside the
program's memory, no memory for the guest stack, and a native
`CreateNewProc` that refuses, each leaving nothing behind and nothing of
the parent changed.

The 53 projection checks are three cases of a child whose native process
exists and whose guest Process cannot be made: no memory for it, a full
registry, and a registry with one slot left, where a Process needs two.
Each case has 17 checks with the case's name in front: `CreateNewProc`
returns 0; the native process waits and still owns its record, its stack,
its count and its hold, which the parent must not free; no guest Process
and no registry entry is left. Then room is made again and the child is
run: it runs neither its entry nor its exit code, looks up no guest
Process and makes none, ends with 0, and gives back its stack, its count,
its hold and its record exactly once; the entries and the memory of the
parent and of an earlier child are as before; a later `CreateNewProc`
gives a child that runs. Two more checks count the registry's own report
of a full table for each case by itself, once in the two registry cases and
never in the first, and the paths that must not be reached in any case.

The 13 seglist checks follow a child whose code is a copy of the seglist:
the copy, one block for each segment, chained and relocated for the
program's memory, dos asked once for each answer and the handle translated
once, the child started, run on the copy as itself, and its stack, count,
hold and record given back once, while the native seglist and the parent's
own segment fields stay as they were. A seglist that cannot be copied is refused before any native
process or allocation. When the guest stack or the native process cannot
be made after the copy, the copy is given back once with everything else.
A seglist that is not 68k code starts a native program with its own exit
hook and makes no copy, guest stack or 68k child.

The 33 cancelled-copy checks are two cases of a child whose code is a copy
of the seglist and whose guest Process cannot be made: no memory for it,
and a full registry. Each case has 16 checks with the case's name in front.
The copy was made and the native process waits; inside the call the copy
is given back, each block exactly once, so that of the call only the
child's stack is left in the program's heap, while the record, the stack,
the count and the hold, which the child owns, stay. Then room is made and
the child runs: it runs neither the copy nor its exit code, ends with 0,
frees its stack once and no block twice, gives back its count, its hold
and its record once, and afterwards the program's heap holds exactly the
blocks it held before the call; the parent's entries and memory, the
earlier child's and the native seglist are as before. One more check
counts the registry's report of a full table and the paths that must not
be reached.

The 17 owned-copy checks are about who gives a copy back. Through the
actual `m68k_dos_CreateNewProc`, a child of the copy without
`NP_FreeSeglist` owns it: its entry and its exit code run while the copy
is allocated, then the child gives it back, each block once, holding the
program's lock, before its stack, and the heap holds what it held before
plus the child's guest Process. The same with `NP_FreeSeglist` TRUE, which
is passed on to dos as given; after a fault no exit code runs and the copy
is given back all the same; three children one after another leave no
copy behind. With `NP_FreeSeglist` FALSE, and through the actual
`m68k_dos_CreateProc`, the child owns nothing: after it the copy is still
allocated and an address it published inside the copy reads as before,
as an interrupt, a timer vector or a semaphore it installed would need. A
segment in the program's own memory runs in place, and a child of
`NP_Entry` owns nothing either. A child that owns its copy keeps it when
another child is cancelled, and gives it back once when it runs.

The 8 duplicate-freeseglist checks give a child two `NP_FreeSeglist`
tags, FALSE then TRUE and TRUE then FALSE, each in one list and with the
second behind `TAG_MORE`. As dos goes by the first (`FindTagItem`), so
does the child: both tags are passed on to dos in their order, the first
is the one recorded, and the child owns its copy exactly when the first is
TRUE; after it, a FALSE-first copy is still allocated with what the child
published of it, and a TRUE-first copy was given back once, holding the
lock, before the stack.

The fixture prints a `FAIL:` line for a failed check, the `creation`,
`refusal`, `projection`, `seglist`, `cancelled-copy`, `owned-copy` and
`duplicate-freeseglist` group lines and a final
`child projection: <n> checks, <n> failed` line. Its exit status is 1
when any check failed, which make reports as an error. On a tree whose
`create_proc` returns 0 in these cases and leaves the child as it was, the
runner prepares the same functions, the creation and refusal groups pass,
and checks of the projection group fail: the child runs its entry and its
exit code and makes a guest Process for itself. On a tree whose
`create_proc` copies a seglist and never gives the copy back, the check of
each refusal after the copy and the two checks of each cancelled-copy case
that look at the copy in the heap fail: its blocks stay allocated in the
program's heap. On a tree whose child never gives its copy back, the
owned-copy checks that expect the release fail with the copy still
allocated; on one whose child gives back every copy whatever
`NP_FreeSeglist` says, the checks of the FALSE and `CreateProc` children
fail: their copy is gone. Sanitized runs disable leak detection by default;
`ASAN_OPTIONS` can override it.

`--prepare-only --build-dir /tmp/child-projection` emits the actual
production includes without compiling or executing a test. These focused
checks do not create a native process, take a real lock, execute the CPU or
any guest code, or qualify a complete library or application.

## GadTools slider display functions

```sh
make -C developer/debug/test/m68kemu_host test-gtsl-dispfunc
make -C developer/debug/test/m68kemu_host test-gtsl-dispfunc-sanitize
```

The fixture runs a 68k function on the input callback CPU. Native GadTools
and task scheduling are simulated. It checks the address passed to GadTools,
the stack arguments and D0 during creation, a level update and a drag, the
busy lock fallback, failed creation, list removal and context teardown.
The runner builds the CPU core from `rom/m68kemu/Moira`.

## GadTools native child gadgets

```sh
make -C developer/debug/test/m68kemu_host test-gadtools-children
make -C developer/debug/test/m68kemu_host test-gadtools-children-sanitize
```

The C fixture supplies the native chains built for a slider and a listview.
It runs the bridge's mirror and list conversion code and records the arguments
passed to Intuition. It checks a window handover, single and counted calls,
positions in both directions, a prop refresh, plain and mixed lists, reordering,
shortening and the native chain passed to `FreeGadgets`. The doubles do not
draw gadgets or run the input handler.

On a tree without the recorded children the converter links the context
directly to the slider. The first handover check reports the missing level
text and exits with failure.

## GadTools menu strips

```sh
make -C developer/debug/test/m68kemu_host test-menu-strip-lifecycle
make -C developer/debug/test/m68kemu_host test-menu-strip-lifecycle-sanitize
```

The fixture exercises the menu thunks with native GadTools and Intuition
stubs. It links separately created titles, items and sub-items in program
memory and checks the native order, `Window.MenuStrip`, `ItemAddress` and
`IDCMP_MENUPICK` writeback of `CHECKED` and `NextSelect`. It also covers
replacing links and freeing pieces while attached or after `ClearMenuStrip`.
The shadow stub supplies the message code. The fixture does not draw menus.

The layout stub places titles and rows in chain order. The fixture compares
native and program positions before attachment and checks layout tags, font
lifetime across partial layout, image-only handles, link rollback and a
pending toggle delivered after Clear and Reset.

## String gadget extension flags

Run from the repository root.

```sh
make -C developer/debug/test/m68kemu_host test-string-extend-flag
make -C developer/debug/test/m68kemu_host test-string-extend-flag-sanitize
```

The ordinary fixture also runs with `make test`. It needs Python 3 and a
C99 compiler. The optional sanitizer target enables ASan and UBSan.
Set `PYTHON` and `CC` to select tools. Use
`STRING_EXTEND_FLAG_ARGS="--source-root /path/to/aros"` to extract the
production functions from a different source tree. The fixture and its
layout definitions come from the checkout containing the runner.

The fixture exercises `gadgets_from_m68k()` and `gadgets_sync_back()` with
the V37 and V36 string extension bits separately and together, a plain
string, a boolean gadget carrying both bit values, and a string with an
invalid text buffer. It checks that native strings have a NULL
`StringInfo.Extension` and both extension bits clear, that the boolean
gadget retains its bits, and that the guest Flags and Activation words
match their original values after conversion and writeback. The invalid
buffer yields a native boolean gadget with NULL `SpecialInfo`. Its native
Flags retain `GFLG_RELWIDTH | GFLG_SELECTED` and its Activation retains
`GACT_RELVERIFY`.

## BOOPSI class stand-ins with the shadow table full

Run from the repository root:

```sh
make -C developer/debug/test/m68kemu_host test-boopsi-makeclass-shadow-cap
make -C developer/debug/test/m68kemu_host test-boopsi-makeclass-shadow-cap-sanitize
```

The ordinary fixture is part of the host Makefile's `test` target; the
sanitizer target is optional. `PYTHON` and `CXX` select the tools and
`BOOPSI_MAKECLASS_SHADOW_CAP_ARGS` passes runner options such as
`--build-dir`.

The runner extracts `shadow_register`, `shadow_lookup` and `shadow_remove`
from `m68kemu_thunks.c` and `native_to_m68k`, the class record helpers,
`class_body` (with `mirror_free` where it exists), `m68k_class_of`,
`m68k_MakeClass` and `m68k_FreeClass` from `m68kemu_boopsi.c`, and runs them
on the real shadow table of 1024 entries, with `MakeClass()`, `FreeClass()`
and the program heap replaced by parts that count what is live.

The checks cover a class made and freed; `MakeClass()` with the table full
and its superclass already known, refused with nothing left behind and made
once an entry is free; a native superclass the program has no stand-in for
yet, with the table full (`m68k_class_of()` keeps no stand-in it could not
register), with one entry free (the superclass stand-in is kept, the class
is refused) and with two; and a superclass stand-in that cannot be
allocated while the table has room, where `MakeClass()` refuses the class
rather than give it no superclass. The fixture prints `FAIL line <n>` for a
failed check and a final `m68kemu makeclass shadow cap: <checks> checks,
<n> failed` line, and exits 1 when any check failed. No CPU, no native
intuition.library and no 68k program run.

## BOOPSI class storage

Run from the repository root:

```sh
make -C developer/debug/test/m68kemu_host test-class-storage
make -C developer/debug/test/m68kemu_host test-class-storage-sanitize
```

The ordinary fixture is part of the host Makefile's `test` target; the
sanitizer target is optional. `PYTHON` and `CXX` select the tools and
`CLASS_STORAGE_ARGS` passes runner options such as `--build-dir`.

The runner extracts `class_slot`, `class_room`, `class_drop` and `class_rec`
from `m68kemu_boopsi.c` and the two class block constants from
`m68kemu_intern.h`. The records of the classes a 68k program makes live in a
first block in the context and in more blocks allocated as the program makes
more classes. The fixture makes classes past the first block and up to the
limit, checks that a record never moves while the table grows (its native
class keeps the record's address in its dispatcher hook), that freeing a
class moves the last record into the freed slot together with its hook, that
an allocation failure and the limit refuse cleanly, and that the blocks are
given back.

The runner also extracts `m68k_MakeClass` itself, with the size of a class,
the offset of its ID and its shadow type. Every class takes an entry in the
shadow table, which it shares with objects, ports and tasks. With that table
full the fixture checks that `MakeClass()` returns 0, that the native class,
the block of the program's memory and the copy of the name are each freed
once, that no record is made and the classes made before are unchanged, and
that the class is made once an entry is free again; the same on the 33rd
class, where the new block of records is kept and used later. The registers
are a plain structure and what `MakeClass()` calls counts its calls.

No CPU and no native BOOPSI run. It prints `m68kemu class storage: <checks>
checks, <n> failed` and exits with 1 when a check failed.

## BOOPSI class layout on rootclass

Run from the repository root:

```sh
make -C developer/debug/test/m68kemu_host test-class-layout
make -C developer/debug/test/m68kemu_host test-class-layout-sanitize
```

The ordinary fixture is part of the host Makefile's `test` target. It needs
Python 3.9+ and a C++17 compiler; ASan/UBSan are optional. `PYTHON` and `CXX`
select those tools. `CLASS_LAYOUT_ARGS` passes runner options such as
`--source-root /path/to/AROS` and `--build-dir /tmp/class-layout`. Use a fresh
build directory; the default temporary directory is removed. The fixture is
built with `-std=c++17 -Wall -Wextra -Werror`, so a compiler warning fails the
target; the sanitizer target adds ASan and UBSan without recovery.

The runner extracts `mirror_free`, `native_base`, `class_body`,
`m68k_object_of`, `sync_gadget`, `forget_object`, `m68k_NewObjectA`,
`m68k_DisposeObject` and `m68k_SetAttrsA` (plus `native_to_m68k`, `bobj_of`
and the memory accessors from `m68kemu_intern.h`) verbatim from
`rom/m68kemu/m68kemu_boopsi.c`, and checks that `m68k_MakeClass` derives each
class's instance offset and body size from `class_body`.

The 25 checks cover native base body sizes (`rootclass` at offset 0;
`gadgetclass`, `icclass`, `imageclass`, non-`rootclass` roots and `NULL` at
`O_BODY`), a three-level 68k class chain directly on `rootclass`, a 68k
gadget subclass keeping its mirror body, compact stand-in allocation without
`Gadget` mirror reads or writes through `NewObjectA`/`SetAttrsA`/`DisposeObject`,
and bare `rootclass` vs `icclass` native objects. Sanitized runs disable leak
detection by default; `ASAN_OPTIONS` can override it. These focused checks do
not run native `intuition.library` or any 68k code.

## BOOPSI objects allocated by 68k classes

Run from the repository root:

```sh
make -C developer/debug/test/m68kemu_host test-guest-objects
make -C developer/debug/test/m68kemu_host test-guest-objects-sanitize
```

The ordinary fixture is part of the host Makefile's `test` target. It needs
Python 3.9+ and a C++17 compiler; ASan/UBSan are optional. `PYTHON` and `CXX`
select those tools. `GUEST_OBJECTS_ARGS` passes runner options such as
`--source-root /path/to/AROS` and `--build-dir /tmp/guest-objects`. Use a fresh
build directory; the default temporary directory is removed. The fixture is
built with `-std=c++17 -Wall -Wextra -Werror`, so a compiler warning fails the
target; the sanitizer target adds ASan and UBSan without recovery.

The runner extracts the guest-object registry helpers, `M68KEmu_GuestValue`,
`M68KEmu_GuestObjectsFreed`, `m68k_tag_item`, `tags_in`, `tags_out`,
`m68k_NewObjectA`, `m68k_DisposeObject`, `m68k_SetAttrsA`, `m68k_GetAttr` and
`m68k_class_hook` verbatim from `rom/m68kemu/m68kemu_boopsi.c`,
`m68k_to_native_taglist` from `rom/m68kemu/m68kemu_shadow.c` and the memory
helpers from `rom/m68kemu/m68kemu_intern.h`, and checks the hooks in
`m68kemu_memory.c`, `m68kemu_thunks.c` and `m68kemu_boopsi.c`.

The fixture verifies creation by class pointer and class name, nested
`NewObjectA`, dispatch of `OM_SET`/`OM_GET`/`OM_DISPOSE` in the 68k class,
refusal of invalid or unowned addresses and full-table overflow, forgetting on
`M68KEmu_HeapFree` and `m68k_FreeClass`, and withholding guest-only objects as
`NULL` when tag lists cross into native Intuition or attribute-reading native
superclasses while keeping them for 68k dispatchers. Sanitized runs disable
leak detection by default; `ASAN_OPTIONS` can override it. These focused
checks do not run native `intuition.library` or any 68k code.

The fake native string gadget receives the tags around `STRINGA_EditHook`
without the hook on `NewObjectA`, `SetAttrsA`, `SetGadgetAttrsA`, `OM_SET`
and `OM_UPDATE`. A 68k class sees the original list before forwarding
`OM_NEW` to that gadget, also when an old shadow entry names the hook's
address. The fixture also checks the IDCMP and backfill
hooks in `tags_in`.

The constructor case calls `SetAttrsA()`, `GetAttr()` and `DisposeObject()`
from `OM_NEW` on an object that has yet to enter the guest registry. It checks
guest dispatch and rejects an object of a different class, an odd address
and calls on the unregistered object after construction has ended.
For `GA_Previous`, the native class double reads and writes a native pointer.
The fixture checks the big-endian list head and adjacent canary on success
and failure, the old successor in both layouts, a mapped predecessor, invalid
heads and a fresh `OM_NEW` message sent to a superclass.
Use `--prepare-only` to extract the source without running the compiler.

The class hook fixture also passes native image and gadget methods to a
stand-in for the program's dispatcher. It checks the 68k offsets, state,
frame dimensions, draw information and distinct render and `GadgetInfo`
ports. A nested draw borrows the outer port. The extracted `SetAPen` thunk
and `resolve_rp()` must reach the original native port and layer before
the hook releases the temporary mapping. Native graphics and the generic
structure shadow operations are stubs.

## BOOPSI guest-memory list methods (OM_ADDTAIL and OM_REMOVE)

Run from the repository root:

```sh
make -C developer/debug/test/m68kemu_host test-boopsi-guest-list-dispatch
make -C developer/debug/test/m68kemu_host test-boopsi-guest-list-dispatch-sanitize
```

The ordinary fixture is part of the host Makefile's `test` target; the
sanitizer target is optional. `PYTHON` and `CXX` select the tools and
`BOOPSI_GUEST_LIST_DISPATCH_ARGS` passes runner options such as
`--build-dir /tmp/boopsi-guest-list` or `--prepare-only`, which writes the
extracted sources and stops before the compiler.

The runner extracts `thunk_boopsi_dispatch`, `mirror_free`,
`m68k_NewObjectA`, `m68k_class_hook`, `m68k_NextObject`, `tags_out`, and
the guest-object helpers from `m68kemu_boopsi.c` together with the memory
and write-guard accessors from `m68kemu_intern.h`. The fixture verifies
`OM_ADDTAIL` and `OM_REMOVE` on `guest_owned` guest-allocated objects
(including pre-created and nested `NewObjectA` children linked into an
in-flight group's embedded `MinList` during active `OM_NEW`), `NextObject`
traversal, idempotent double `OM_REMOVE`, unchanged `do_method` routing
for shadowed native objects, strict refusal of unowned objects both
outside and during active `OM_NEW` (including prior failed same-class
objects), shadowed native lists, non-rootclass superclasses, bogus or
freed classes, `mo == O_HEADER`, truncated messages, odd/NULL/out-of-
containment links, and `low_guard` write-destination prevalidation
proving zero partial writes and zero low-write traps across every
destination word (105 checks;
`m68kemu boopsi guest list dispatch: <checks> checks, <n> failed`).
Sanitized runs disable leak detection by default; `ASAN_OPTIONS` can
override it. These focused checks do not run native `intuition.library`
or any 68k code.

## BOOPSI guest-object table capacity

Run from the repository root:

```sh
make -C developer/debug/test/m68kemu_host test-boopsi-gobj-capacity
make -C developer/debug/test/m68kemu_host test-boopsi-gobj-capacity-sanitize
```

The ordinary fixture is part of the host Makefile's `test` target; the
sanitizer target is optional. `PYTHON` and `CXX` select the tools and
`BOOPSI_GOBJ_CAPACITY_ARGS` passes runner options such as
`--build-dir /tmp/boopsi-gobj-capacity` or `--prepare-only`, which writes
the extracted sources and stops before the compiler.

The runner extracts `M68KEMU_GOBJ_BLOCK`, `M68KEMU_GOBJ_BLOCKS`, and
`M68KEMU_MAX_GOBJS` from `m68kemu_intern.h`, the dense-block helpers
(`gobj_block`, `gobj_slot`, `gobj_room`, `gobj_drop_at`), guest-object
registry/sweep functions, `M68KEmu_GuestValue`, `m68k_boopsi_cleanup`,
and BOOPSI dispatchers from `m68kemu_boopsi.c`. The fixture verifies
growth across block boundaries past 512 up to 8192, duplicate handling
at the 512 OOM and 8192 cap boundaries, cross-block and self-swap tail
removal, range/class sweeps including empty-table and full-drain cases,
shrink/regrow block reuse, transient OOM refusal and recovery at blocks
1 and 2, idempotent `m68k_boopsi_cleanup` with post-cleanup isolation,
overflow-block tag withholding, and composition with guest `OM_ADDTAIL`
and `NextObject` traversal above 512 (261 runtime checks;
`m68kemu boopsi gobj capacity: <checks> checks, <n> failed`). Sanitized
runs disable leak detection by default; `ASAN_OPTIONS` can override it.
These focused checks do not run native `intuition.library` or any 68k code.

## ExecBase lists and scheduler fields of the program

Run from the repository root:

```sh
make -C developer/debug/test/m68kemu_host test-execbase-private
make -C developer/debug/test/m68kemu_host test-execbase-private-sanitize
```

The ordinary fixture is part of the host Makefile's `test` target. It needs
Python 3.9+ and a C99 compiler; ASan/UBSan are optional. `PYTHON` and `CC`
select those tools. `EXECBASE_PRIVATE_ARGS` passes runner options such as
`--source-root /path/to/AROS` and `--build-dir /tmp/execbase-private`.
Use a fresh build directory; the default temporary directory is removed.
The fixture is built with `-std=c99 -Wall -Wextra -Werror`, so a compiler
warning fails the target; the sanitizer target adds ASan and UBSan without
recovery.

To run just the Exec register preservation checks, use
`make -C developer/debug/test/m68kemu_host test-exec-forbid-regs` or
`make -C developer/debug/test/m68kemu_host test-exec-forbid-regs-sanitize`.
The fixture takes the four vectors from the manual Exec thunk table, calls
the extracted thunks, and writes each return value to D0 as the dispatcher
does. It checks D0 and D1 after each call in a balanced Forbid, Disable,
Enable, Permit sequence, using distinct 32-bit values including D0 values
with the high bit set. The ordinary ExecBase target also runs these checks.

On an SMP build exec keeps `IntrList`, `PortList`, `TaskReady`, `TaskWait`
and `SemaphoreList` behind private locks, the running tasks on a private
list, and `ThisTask`, `Quantum`, `Elapsed`, `IDNestCnt`, `TDNestCnt`,
`IdleCount`, `DispCount`, `SysFlags` and `AttnResched` per CPU or for its
scheduler alone. A 68k program takes none of those locks, so its ExecBase
gets none of this from the native one: the five lists are empty lists in its
own memory, the scheduler fields hold values the emulator owns, the two
nesting counts follow the program's own `Forbid()` and `Disable()`, and
`FindName()` on `PortList` and `SemaphoreList` goes through `FindPort()` and
`FindSemaphore()`.

The runner extracts the actual `m68k_nest_counts_at`, `m68k_nest_counts` and
`m68k_execbase_private` from `m68kemu_shadow.c`, the `Forbid`, `Permit`,
`Disable`, `Enable` and `FindName` thunks from `m68kemu_thunks.c`,
`m68k_gil_obtain` from `m68kemu_tasks.c`, five accessors from
`m68kemu_intern.h`, the ExecBase offsets and the `ML_NATIVE` test. It also
reads `shadow_init_execbase` and stops when that function still registers one
of the five lists as a shadow. The fixture supplies the context fields these
functions use and records what they would ask of the bridge and of exec: the
shadow lookup, `FindPort`, the `FindSemaphore` thunk, the native `FindName`,
a shadow made for a result, and a pointer handed to a native call.

The 31 layout checks cover the five lists (head, tail, tail predecessor, node
type, and no shadow registered for the header), the six scheduler fields, the
two nesting counts, and that nothing else in the ExecBase or around it is
written. The 24 nesting checks cover eight combinations of the two counters,
including a `Disable()` alone and a `Permit()` too many under `Disable()`, a
sequence of twelve calls through the four thunks, a task that takes the
program's lock with its own nesting and one without, and a context without
an ExecBase. The 14 lookup checks cover `PortList` with a known name, an
unknown name and no name, `SemaphoreList`, the three lists that stay empty,
and the unchanged cases: `LibList`, `DeviceList` and `ResourceList`, and a
list in the program's memory.

The GIL signal checks suspend a waiter, send guest `SIGF_SINGLE`, inject a
private timer wake, then release the lock. They check that the waiter needs
the handover and still receives the guest signal. The fixture also exercises
the native masks and the guest-visible result of `Signal()` and `SetSignal()`.

The fixture prints a `FAIL:` line for a failed check, the `layout`, `nesting`,
`lookup` and `GIL signals` group lines and a final `execbase private` summary
line. Its exit status is 1 when any check failed, which make reports as an
error. On a tree that maps the five lists to the native ExecBase, the runner
prepares the functions that exist, the fixture stands in for the missing ones
the way that tree behaves (the lists registered as shadows, nothing written,
no count kept). Sanitized runs disable leak
detection by default; `ASAN_OPTIONS` can override it.

`--prepare-only --build-dir /tmp/execbase-private` emits the actual
production includes without compiling or executing a test. These focused
checks do not set up a whole ExecBase, run the CPU or any guest code, take a
real lock, call exec, or qualify a complete library or application; in
particular they do not show what a program does with the empty lists.

## FindName on recorded 68k libraries

Run from the repository root.

```sh
make -C developer/debug/test/m68kemu_host test-findname-m68klibs
make -C developer/debug/test/m68kemu_host test-findname-m68klibs-sanitize
```

The runner extracts the Exec `FindName`, `OpenLibrary`, and `OldOpenLibrary`
thunks and their guest memory accessors. The fixture supplies sample disk
and `AddLibrary()` records, guest library headers, and a projected Exec base.
It checks exact matches by live `ln_Name`, case and prefix mismatches, a renamed
node, and missing or unterminated names. Hits preserve the guest library
open counts, tail dispatch state, and guest list links. A lookup beyond the
old 16-record capacity uses a pointer-backed fixture. The same tests check
projected library fallback and the existing reopen behavior, including path,
case, and version handling.

The plain target is part of `make test`. Pass
`FINDNAME_M68KLIBS_ARGS='--source-root /path/to/AROS'` to either target to
use source from a different tree. All checks run on either source. Use
`--prepare-only --build-dir /tmp/findname-m68klibs` to inspect the extracted
sources without compiling. The fixture records guest tail dispatch requests
without running 68k code.

## ExecBase ThisTask handoffs

Run from the repository root.

```sh
make -C developer/debug/test/m68kemu_host test-execbase-thistask
make -C developer/debug/test/m68kemu_host test-execbase-thistask-sanitize
```

The fixture runs the production GIL functions, Process shadow registry,
and `FindTask` thunk with a cooperative native scheduler stand-in. Two
tasks take turns holding the lock. Each reads `ThisTask` through the
ExecBase pointer at guest address 4 before calling `FindTask(NULL)`. The
checks cover per-task `tc_UserData`, a callback that waits and resumes,
nesting restoration, an uncontended reacquire, retirement, and late shadow
creation after reuse of a native task address. The fixture records writes,
allocations, and shadow sync calls at the handoff.
It also models reuse of the first task's native address and checks that
the replacement starts with a clear `ThisTask`. Its first lookup publishes
its own Process, with the original Task and port still translatable by
their saved addresses.

The sanitizer target enables ASan and UBSan without recovery. Use
`EXECBASE_THISTASK_ARGS="--source-root /path/to/clean/master"` with either
target to run the same checks against a baseline checkout. The previous
GIL code leaves the main shadow in `ThisTask` while the worker runs, which
fails the direct read and per-task data checks. The host fixture exercises
the production C functions with modeled task scheduling.

Use `--prepare-only --build-dir /tmp/execbase-thistask` with the runner to
generate its production includes without compiling.

## Process port and startup message

Run from the repository root.

```sh
make -C developer/debug/test/m68kemu_host test-process-port
make -C developer/debug/test/m68kemu_host test-process-port-sanitize
```

The fixture checks the 68k layout and signal bits of the main and child
Process ports and verifies that later lookups preserve a signal bit the
program wrote. The startup case runs the initial `ThisTask` projection,
`m68k_ts_main()` and the startup queueing block from `M68KEmu_Execute()` with
modeled native processes and ports. It reads `ThisTask` through address 4,
then uses the production `WaitPort`, `GetMsg` and `ReplyMsg` thunks to find
the pending `WBStartup`, check its 68k fields and arguments, and return the
original message. No CPU runs. On a tree that binds the port only on the
first task lookup, the case fails at the wait for the already queued message.

The inline `RunHunk` caller case checks that a live caller keeps its saved Task
for `Signal()` and its queued reply for `GetMsg()` without adding a port shadow.
`test-intuimessage-reply-port` checks that reply port projection selects the
replacement shadow while the marked port remains translatable by its saved address.

Use `PROCESS_PORT_ARGS="--source-root /path/to/AROS"` with either target to
select the production source. The runner accepts `--prepare-only --build-dir`
with a fresh directory to emit the extracted code without compiling.

## Polled IDCMP and IntuiMessage replies

`test-intuimessage-reply-port` and `test-intuimessage-reply-port-sanitize`
exercise publication on return from `WaitTOF` and `Delay`, and collection
through Exec and GadTools. They inspect the program list on a copied port,
a shared twin and an owned port. The requester case uses Intuition's
`sysreqhandler_getmsg`. The class case models the native `GetMsg` in
`WM_HANDLEINPUT`. The fixture covers verify requests, signal and task
guards, message order, program removal, device refusal and teardown.
A published gadget message must have its state copied back once, when
the program takes or replies it, and `GT_GetIMsg` must filter it before
its requester ends. A nearly full table publishes nothing and leaves
`GetMsg` the last entry. A program port survives a window whose
`UserPort` was overwritten.
Input and notification copies give their own length.
The program clears the second window's `UserPort` while its input is
still on the native queue, then closes it with or without first calling
`ModifyIDCMP(window, 0)`. Only the first window's input remains on the
shared port for GadTools to deliver.
Native calls, heap and layout conversion use doubles. The fixture does
not model real input timing, SMP scheduling or execution of 68k code.

## Font bridge

Run from the repository root:

```sh
make -C developer/debug/test/m68kemu_host test-font-bridge
make -C developer/debug/test/m68kemu_host test-font-bridge-sanitize
```

The ordinary fixture is part of the host Makefile's `test` target. It needs
Python 3.9+ and a C++17 compiler; ASan/UBSan are optional. `PYTHON` and `CXX`
select those tools. `FONT_BRIDGE_ARGS` passes runner options such as
`--source-root /path/to/AROS`, `--build-dir /tmp/font-bridge`, and
`--prepare-only`. Use a fresh build directory; the default temporary directory
is removed. The fixture is built with `-std=c++17 -Wall -Wextra -Werror`, so a
compiler warning fails the target; the sanitizer target adds ASan and UBSan
without recovery.

When a 68k program opens a font with `OpenFont()` or `OpenDiskFont()`, the
bridge validates `struct TextAttr` (and `struct TTextAttr` when `FSF_TAGGED` is
set), forwarding only `TA_DeviceDPI` while rejecting unknown `TAG_USER` tags,
malformed/cyclic/out-of-bounds tag lists, empty names, and truncated inputs,
and stripping `FSF_TAGGED` for plain `TextAttr` callers. On the way back,
`m68k_font_name()` writes the guest `TextFont` shadow's `ln_Name` and serves
`AskFont()` from copies in the program's memory, found again by their content:
the first 16 in `ctx->fontnames[]`, more as entries of a `SHADOW_FONTNAME`
type distinct from `SHADOW_OWNRP`, each entry's `native_ptr` pointing at its
copy in the program's memory rather than at a native font name.

The runner extracts the production heap, shadow, `TextFont` layout, `m68k_font_name`,
`m68k_textfont_extras`, `shadow_create`/`shadow_destroy`, `textattr_in`,
`ttextattr_in`, `thunk_gfx_AskFont`, `thunk_gfx_OpenFont`,
`thunk_diskfont_OpenDiskFont_m`, and `thunk_graphics_CloseFont` functions along
with `SHADOW_GLYPHS`, `SHADOW_OWNRP`, and `SHADOW_FONTNAME` constants. The
fixture mocks `OpenFont()`, `OpenDiskFont()`, and `CloseFont()` in-process and
requires no AROS SDK or guest disk fonts.

The 56 checks cover baseline `OpenFont()`/`OpenDiskFont()`/`CloseFont()`/`AskFont()`
round-trips, `TextFont` shadow fields and `ln_Name` population (including
`tf_CharLoc == NULL`), `TextAttr` field fidelity and missing fonts, valid
`TTextAttr` `TAG_MORE` chains and 8-byte `TextAttr` `FSF_TAGGED` stripping,
bounds/NUL/empty-name guards, `CloseFont()` rollback when `shadow_map` is full,
strict `TA_DeviceDPI` allowlisting and cycle/overflow rejection, `fontnames[16]`
and `SHADOW_FONTNAME` lifecycle across `CloseFont`/`shadow_destroy`/recycling,
family deduplication, `>16`-font saturation/reopen/rollback, disjointness and
coexistence with `SHADOW_OWNRP`, and non-dangling containment resolution via
`m68k_to_host_or_shadow()`.

The fixture prints `FAIL: ...` for each failed check and a final
`m68kemu font bridge: 56 checks, <n> failed` line, exiting 1 if any check
failed. On an unpatched tree, or a tree where `SHADOW_FONTNAME` collides with
`SHADOW_OWNRP`, the corresponding checks fail. Sanitized runs disable leak
detection by default; `ASAN_OPTIONS` can override it.

`--prepare-only --build-dir /tmp/font-bridge` emits the extracted production
includes without compiling or executing a test. These focused checks do not run
the CPU or guest code, call native `graphics.library` or `diskfont.library`,
depend on guest `FONTS:` assets, or qualify a complete library or application.

## locale.library FormatString()

Run from the repository root:

```sh
make -C developer/debug/test/m68kemu_host test-locale-formatstring
make -C developer/debug/test/m68kemu_host test-locale-formatstring-sanitize
```

The ordinary fixture is part of the host Makefile's `test` target; the
sanitizer target is optional. `PYTHON` and `CC` select the tools and
`LOCALE_FORMATSTRING_ARGS` passes runner options such as `--build-dir`.

The runner takes `thunk_locale_FormatString_m` with the template reader in
front of it, the character-hook block it shares with `FormatDate()`, the
`FormatDate()` thunk as a control, and the generated `FormatString()` thunk,
all from the source, and dispatches the call as the bridge does: the manual
table of locale.library first, then the generated one. The fixture's native
`FormatString()` lays its stream out by position and reads it as
`workbench/libs/locale/formatstring.c` does, written apart from the bridge's
reader. The checks cover the program's hook, which never reaches native code
and gets the characters afterwards; the locale handed on; no hook and no
template; a text longer than the hook's buffer; the `FormatDate()` control; a
template or a stream outside the program's memory; `%%`; a reordered template;
the sizes of `%D`, `%lU`, `%ld`, `%lld`, `%id`, `%iu`, `%c`, `%lc`, `%llc`,
`%U`, `%X`, `%s`, `%p` and `%P`; positions of different sizes; one position
read twice; width, fill, side and a limit on a string; a string outside the
program's memory and one without its NUL before the end of it; the templates
the bridge does not convert (`%b`, `%B`, `%L`, a position 0 or above 32,
explicit and implicit positions mixed, a gap, an unknown type, a `%` at the
end, a length on `%s`, one position with two sizes); and that every native
block is given back.

The fixture prints `FAIL line <n>` for a failed check and a final
`m68kemu locale FormatString: <checks> checks, <n> failed` line, with stdout
unbuffered so that a thunk that crashes still shows how far it got. Its exit
status is 1 when any check failed. On a tree without the manual thunk the
generated one runs and hands the program's 68k hook to native code, and the
fixture fails. No CPU, no native locale.library and no 68k program run.

## DeleteMsgPort shadow lifecycle

Run from the repository root:

```sh
make -C developer/debug/test/m68kemu_host test-deletemsgport-shadow
make -C developer/debug/test/m68kemu_host test-deletemsgport-shadow-sanitize
```

The ordinary regression is also a prerequisite of the host Makefile's `test`
target. It needs Python 3.9+ and a C++17 compiler, with ASan/UBSan for the
sanitizer target. `PYTHON` and `CXX` select them; `DELETEMSGPORT_SHADOW_ARGS`
passes runner options such as `--build-dir /tmp/deletemsgport-shadow`.

The runner verifies byte-for-byte parity between `m68kemu_thunkgen.py` and the
checked-in `thunk_exec_CreateMsgPort` / `thunk_exec_DeleteMsgPort` in
`m68kemu_thunks_gen.c`, extracts the verbatim shadow helpers (`shadow_register`,
`shadow_lookup`, `shadow_remove`, `sync_fields`, `shadow_find_layout`,
`shadow_create`, `shadow_destroy`, `shadow_create_by_name`,
`msgport_is_embedded_proc_port`, `msgport_invalidate_aliases`,
`m68k_msgport_own`, `m68k_msgport_destroy`), the `MsgPort` layout and `Task`
shadow type, and `thunk_exec_CreateMsgPort` / `thunk_exec_DeleteMsgPort` /
`thunk_exec_FindPort`, and compiles them with `test_deletemsgport_shadow.cpp`.

The checks cover: single `CreateMsgPort`/`DeleteMsgPort` cleanup of
`shadow_map`, `owned_ports`, 68k heap and signal bit; 1200 sequential
create/delete cycles past `M68KEMU_MAX_SHADOWS` (1024) with distinct native
addresses; recycled native `MsgPort` addresses without stale guest aliasing;
cross-type reuse of a recycled native address without phantom `MsgPort`
entries; `NULL` and double `DeleteMsgPort` while preserving a live neighbor
port; wrong-type shadows (`type 4`, `type 0`, non-`MsgPort` type, `NULL`
native pointer, and raw containment addresses); 16 simultaneous live ports
with swap-with-last compaction; deduplicated `CreateMsgPort` -> `FindPort` ->
`DeleteMsgPort`; distinct-shadow alias invalidation (`CreateMsgPort` ->
`AddPort`/`FindPort` distinct shadow `p2 != p1` -> `DeleteMsgPort(p1)` or
`DeleteMsgPort(p2)` invalidates all aliases, including mixed `type 4` aliases,
leaving zero dangling pointers on subsequent alias use); ownership refusal for
foreign `FindPort` ports and embedded `Process->pr_MsgPort`; duplicate guest
address single-free safety; recycled-native stale `FindPort` guest-heap balance
(zero guest-heap leak across repeated reuse while preserving embedded `type 4`
and `Process->pr_MsgPort` blocks); and native rollback when `owned_ports` or
`shadow_map` is full.
When an owned port takes the native address of a saved first Process port,
the fixture checks that the saved address loses its mapping and name and
cannot delete the new port.

`--prepare-only --build-dir /tmp/deletemsgport-shadow` checks generator parity
and emits the production includes without compiling or running the C++ fixture.
The fixture does not run a 68k CPU or native exec.

## Commodities objects

Run from the repository root:

```sh
make -C developer/debug/test/m68kemu_host test-cx-objects
make -C developer/debug/test/m68kemu_host test-cx-objects-sanitize
```

The ordinary fixture is part of the host Makefile's `test` target. It needs
Python 3 and a C++ compiler; ASan/UBSan are optional. `PYTHON` and `CXX`
select those tools. `CX_OBJECTS_ARGS` passes runner options such as
`--source-root /path/to/AROS` and `--build-dir /tmp/cx-objects`.

The runner takes the bodies of the `CreateCxObj` and `CxBroker` thunks
verbatim from `m68kemu_math.c`, the handle allocator from `m68kemu_runtime.c`
and the `CX_` object types from `libraries/commodities.h`,
and compiles them with a fixture that records what reaches the native call.
It checks every object type: the ones passed on with their arguments, the
ones refused because they need a 68k callback, and `CX_CUSTOM`, which is made
without an action and keeps its ID, with one log line naming the program.

It also checks the handle reserved before the native call: creation is
refused before native is called when the table is full or cannot be
allocated, a native failure releases the reservation and passes back the
broker error, an address that already has a handle keeps it, and a
destination twin is pinned only after success.
A sender without a destination is created with NULL passed to native and
no private port.

These checks do not run commodities, the CPU or any guest code; they show
what the thunk hands to the native function, not what a program then does
with the object.

## OpenLibrary path lookup

Run from the repository root:

```sh
make -C developer/debug/test/m68kemu_host test-library-search-paths
make -C developer/debug/test/m68kemu_host test-library-search-paths-sanitize
```

The ordinary fixture is part of the host Makefile's `test` target; the
sanitizer target is optional. `PYTHON` and `CXX` select the tools and
`LIBRARY_SEARCH_PATHS_ARGS` passes runner options such as `--build-dir` or
`--prepare-only`.

The runner extracts the `OpenLibrary` thunk, the projected library lookup,
and `M68KEmu_LoadM68KLibrary` and its helpers. The fixture checks that a
path and a bare name share one projected base, including on the first open,
and that the version check and per-task socket open also apply to path
aliases. It passes explicit `LIBS:` and `PROGDIR:Libs/` requests for 68k
libraries and a missing library through the thunk to a path-aware DOS stub.

A disk lookup for a name without a colon is
looked for as lddemon looks for a native library: in the current directory,
its `Libs/`, `PROGDIR:` and `PROGDIR:Libs/`, then in `LIBS68K:`,
`SYS:Libs68k/`, `LIBS:m68k/` and `LIBS:`. A name with a colon is opened as it
is and nowhere else.

The disk loader cases cover each place on its own and the order between them, a
relative path with a slash, a volume or assign path that is missing or holds
a native library, a native library or a short file passed over for a later 68k
one, a seek, allocation or read failure on a found file, an empty name, a name too long for some of the prefixes, the requester switched off
for every probe and `pr_WindowPtr` put back, and the caller's `IoErr()` kept
when the library is found and when it is not. The fixture prints `ok` or
`FAIL` per case and a final
`m68kemu 68k library search paths: <cases> cases, <n> failed, <checks> checks`
line, and exits 1 when a case failed. The fixture uses synthetic libraries
and runs without an emulated CPU or a native DOS environment.

## RastPort area pattern regression

Run from the repository root:

```sh
make -C developer/debug/test/m68kemu_host test-rastport-area-pattern
make -C developer/debug/test/m68kemu_host test-rastport-area-pattern-sanitize
```

The ordinary regression also runs with `make test`. It needs Python 3 and a
C99 compiler. The optional sanitizer target needs ASan/UBSan. Set `PYTHON`
and `CC` to select tools. Pass runner options through
`RASTPORT_AREA_PATTERN_ARGS`, including `--source-root /path/to/aros` for a
different source tree or `--prepare-only --build-dir /tmp/area-pattern` to
inspect extracted sources without compiling.

The runner selects RectFill, BltPattern, AreaEnd, and Flood from the manual
and generated graphics thunk tables and compiles their production bodies
with recording native calls. The fixture checks guest pattern forwarding
and native field restoration on window and program-owned RastPorts. It also
checks original big-endian pattern bytes, mono and multicolor bounds, and
BltPattern mask handling. The fixture tests the thunk boundary.

## RastPort fields written by the program

Run from the repository root:

```sh
make -C developer/debug/test/m68kemu_host test-rastport-fields-in
make -C developer/debug/test/m68kemu_host test-rastport-fields-in-sanitize
```

The ordinary regression also runs with `make test`; `RASTPORT_FIELDS_IN_ARGS`
passes runner options as for the area pattern regression. The runner
compiles the production RastPort resolver, `rp_state_out()`, the Draw thunk
and the SetWriteMask and SetOutlinePen thunks from the graphics tables with
native calls that change the RastPort as rom/graphics does. On a window's
shadowed RastPort and on a program-owned one it applies the gfxmacros.h
SetOPen, BNDRYOFF, SetDrPt and old SetWrMsk to the 68k copy, with direct
pen, DrawMode, position, pen size, AlgoStyle and TxSpacing writes, and
checks what Draw receives. It also checks that 68k bytes the program left
alone do not undo native changes (SetWriteMask, SetOutlinePen, the line
pattern counter and FRST_DOT of Draw, AROS's private Flags bits). It also
compiles the production `open_screen()` with a heap that hands out stale
bytes, and checks that the 68k RastPort of the new screen holds the native
fields and that a copy of it, drawn into, gets a twin with those fields.

## LoadSeg() and NewLoadSeg() for 68k programs

## bsdsocket.library for 68k programs (TCP subset)

## IPv4 bsdsocket.library for 68k programs

Run from the repository root

```sh
make -C developer/debug/test/m68kemu_host test-loadseg-guest
make -C developer/debug/test/m68kemu_host test-loadseg-guest-sanitize
```

The ordinary fixture is part of the host Makefile's `test` target; the
sanitizer target is optional. `PYTHON` and `CXX` select the tools and
`LOADSEG_GUEST_ARGS` passes runner options such as `--build-dir`.

The runner extracts `M68KEmu_SegListOut()`, the record of the copies it makes
and the hunk loader from `rom/m68kemu/m68kemu_memory.c`, and runs them on
seglists as dos leaves them, with the layout of `dos/bptr.h`. A 68k module
(a resident tag in its first hunk and its name in the second, as a plug-in of
a 68k program is built) comes back as a seglist in the program's memory that
the program can walk: `BADDR(seg) + 4` is the first hunk and the resident tag
points at itself. A native seglist still reaches the program as a handle. The
copy is given back by a record kept in native memory, not by the size and
link words in the program's memory, which the program may change, so
`UnLoadSeg()`, a process started with `NP_FreeSeglist` and the end of the
context each free exactly the blocks that were allocated. The record also
keeps the original DOS seglist for RunCommand and resident registration.
The DOS thunk cases exercise RunCommand with a recorded guest BPTR and a
native hunk handle, AddSegment success and failure, and rejection of an
unrecorded guest BPTR. The child-projection fixture also runs the
NP_FreeSeglist handover with an actual LoadSeg record. The fixtures use
recording doubles for DOS and the heap. The LoadSeg runner can compare
against the version of the PR before the review changes.

The separate `test-library-loading-versions` fixture checks that
`UnLoadSeg()` leaves an unrecorded library image in the program's memory
and logs Information when its nonzero BPTR is below `M68KEMU_HANDLE_BASE`
and the four-byte link fits in program memory. A nonzero value that fits
neither this rule nor a recorded seglist or a live aligned native handle
logs Error, as checked with a released handle and out-of-bounds BPTRs.
The fixture checks that call tracing also writes the notice to debug output
and that `ReplyPkt()` for a packet in the program's memory still logs Error.

## audio-open-key

Run `make test-audio-open-key` or `make test-audio-open-key-sanitize` from
`developer/debug/test/m68kemu_host`. The runner accepts `--source-root`
to select a source tree with the same worker layout.

The real OpenDevice bridge calls a native double that assigns an audio key
and channel mask. The fixture checks the big-endian key returned to the
guest and verifies that a failed open leaves the caller's key alone.

Run `make test-device-base-version` in the same directory, or add `-sanitize`
to the target. It checks version and revision on new and reused bases, and
opens with a full library table or a NULL native `io_Device`.
It also checks that only the library calls `OpenLibrary` when building
library, device and CIA resource bases. Both CIA resources report 0.0.

Run `make test-opendevice-fail-clear` there, or add `-sanitize` to the target.
It checks request fields on success and failure, refusal of invalid requests,
and preservation of the live request and mapping on a refused reopen.

## audio-copied-requests

Run `make test-audio-copied-requests` or `make test-audio-copied-requests-sanitize` from
`developer/debug/test/m68kemu_host`. The runner accepts `--source-root`
for running the same fixture against a separate baseline tree.

The real guest submission and reply paths run against recording Exec
operations. The fixture copies an open request, changes its reply port and
checks distinct native storage, Exec flag replacement, message priority
and final reply identity. It exercises port changes, reclamation under
table pressure, preservation of an unread reply, and a fresh open at an
address previously occupied by a copy.

## io-copied-requests

Run `make test-io-copied-requests` or `make test-io-copied-requests-sanitize`
from `developer/debug/test/m68kemu_host`. The runner accepts `--source-root`
for running the same fixture against a separate baseline tree.

The runner takes the whole device bridge from `m68kemu_devices.c`, except
input handler installation, which the fixture replaces with recording stubs.
The fixture models native Exec `DoIO`, `SendIO`, `WaitIO`, `CheckIO` and
`AbortIO`. A device completes quickly or keeps the request until
the test completes it or aborts it, and every native allocation is recorded.
The program opens a device, copies the request byte for byte and submits the
copy: `TR_GETSYSTIME` through `DoIO`, `TR_ADDREQUEST` through `SendIO` with
`CheckIO`, `WaitIO` and `AbortIO`, and keyboard, console and input commands.
It checks refusal of a copy on a unit or device the program did not open and
of a copy submitted after its open closed, `CloseDevice()` on a copy, the
open's close with a copy in flight that finishes on abort and one that does
not, a full table, an open and a different copy at a copy's address, and
teardown. The fixture requires the copied-request and command preparation
paths in the selected tree.

The runner takes `IOClipReq` and the command numbers from the public
headers. A model clipboard receives two writes and an update on one
request. The program resets the ID and offset, reads the bytes in two
pieces and reads again for zero bytes. Checks cover the advancing offset,
the separate read and write IDs, both current-ID queries and the -1 ID
at update and end of read. A second read continues on a copy with its
own port. The fixture checks quick completion, `CheckIO()`, `WaitIO()`,
`GetMsg()` and abort after the device has replied. It resets the ID and
offset after polling and verifies that collection preserves both resets.
Other cases cover stale reads and writes, a wrong update ID, a failed
write, a read that skips bytes with null data, a result saved at task
exit and an unread reply collected on close.

The full conversation runs twice with a 52-byte request, once with the
length set to 52 and once with it unset, including the copied read.
Both current-ID queries overwrite `io_ClipID` with the
unit's write ID. The program resets it to zero before starting a write.
With no transaction open, reusing the current nonzero ID for `CMD_WRITE`
or `CMD_UPDATE` makes the native device release a lock it does not hold.
The model tracks the task that owns the unit lock and its nesting depth.
Closing the device during a write leaves the lock held.

A 48-byte request with a nonzero short length precedes a live heap
block. The fixture checks the private ID across writes, updates and reads through the zero-byte
read, including a new write after both current-ID queries were refused
with `IOERR_BADLENGTH`. It compares the next block's header and contents,
checks partial declarations and the end of program memory, and verifies
that refused queries never reach the device. An unset length still
requires room for all 52 bytes in program memory. A full allocation with
a short declaration keeps the ID private until the length is corrected.
A copy with an open write
survives slot pressure and commits. A short request built where a full
one was starts with ID zero. Refusing `CBD_CHANGEHOOK`
and `CBD_POST` leaves the offset and ID alone.

A second task writes through `DoIO()`, `SendIO()` and a quick `BeginIO()`
while the first holds the unit. The model device checks that it waits
without the program lock, and that a console read is queued under it.

The runner also takes the request creation, deletion and Remove thunks
and the native port ownership and destruction functions. Cases cover a
busy delete followed by completion and deletion, an idle private queue,
equal timer opens after the original fields were overwritten, and closing
over an old stack frame. A peer closes the first timer while the second
close sleeps. The surviving close must drain the inherited copy once.
Reuse changes the port in both directions, retries
a failed allocation, replaces a polled copy with another device's copy
and opens a device at the same address.

Copies of trackdisk, clipboard, keyboard and input requests exercise local
refusals through `SendIO()`, both forms of `BeginIO()` and `DoIO()`.
The fixture checks the owner's binding, the copy's separate reply,
collection by `WaitIO()` and `GetMsg()`, idle waits, abort, ordinary
reuse and owner close. A refusal supersedes a saved native count.
Deferred owner close blocks reuse before reply collection.
The fixture changes ports and then owners with a refusal
still queued, and checks that task exit leaves the published error alone.
It deletes a shared port with unread refusals, recreates the port at the
same address and checks reuse and close across a rebuilt list.
A copy drained at task exit keeps its unpublished timer result even when
other copies fill the table.

A copy that timed out on the close of its open works again on an equal
open made later. A reply that moves to an equal open while the first one
closes stays queued. An open whose unit gets no handle fails. A copy of a
timer open can also replace an audio copy that has done no I/O at the
same address. An input command does not return an earlier error, and the
key repeat intervals reach the device as times, also from a copy with
only the 40 bytes of a `timerequest` left in program memory. Reusing that
copy for `IND_WRITEEVENT` fails locally. The event cases check previous
key bytes, ignored links to valid and out-of-range events, incomplete
first events, signed position words including COMPATIBLE, and refusal
of PIXEL, TABLET and NEWTABLET with and without an address.
The program sees the quick flag cleared as soon as the device keeps a request.

A peer opens an equal timer and closes the original while another
close waits on a copy. The copy must accept a fresh command on the
surviving open as soon as the waiter collects the abort.
A copy that lost a child's Process port stays refused after the move.
The fixture checks that submission leaves the list of its port untouched and
that the late reply does not go into the freed Process.

With two waiters, the first collects while the other is still in
`WaitIO()` or `DoIO()`. A full table refuses another copy until the
late caller returns. The fixture checks deletion, replacement, cleanup,
port detach, child storage, close during the wait, a resend collected
by `GetMsg()`, a resend with another reply port, a private port armed for
a newer call and refusal to wait for or collect a different program
address.
A child takes the result of its own request and exits while another task
is still in `WaitIO()` on it. Its stack must stay until that task leaves,
also after the child has sent another quick command and on `audio.device`.
If a close that was already in Paula frees an audio request while
`GetMsg()` takes its reply, `GetMsg()` must not touch it again.
If a task that takes no hold ends instead, a later child at the same
address must not be held for that request, also when a peer begins to
wait while the exit drains it. A peer that begins to wait while Paula has
the lock released, in a quick `BeginIO()` or in `GetMsg()`, must keep the
child's storage too, if no earlier waiter leaves in the same release.
If a peer's `GetMsg()` takes the reply while the exit drain is in Paula, the
ended task must leave no address behind either.
A peer also takes a reply with `GetMsg()` and then calls `WaitIO()` while a
clipboard `SendIO()` or `BeginIO()`, a close or an exit drain still has the
request marked as draining. The reply must not be removed twice.
A peer also collects the reply of a console read, an `input.device` key
period or a timer delay with `WaitIO()` or `GetMsg()` and prepares the
request again, in some cases after a quick command of its own. The late
caller must return the error and leave the new fields alone. If the peer is
stopped before it copies the result out, the late `DoIO()` must do that. If
the peer has sent a handler command that releases the lock, the late caller
must keep that command's mark, so that the request cannot be sent again.
A peer also waits for and resends a request between the lock release in
`DoIO()` and the device's first read of it, after the device has returned
a quick result, and while the device keeps it. The device must see the
original command once, and the `DoIO()` must copy out its own result. The
peer's `WaitIO()` must give up the lock, and the peer's `CheckIO()` must
not wait for the `DoIO()`.

A child Process also ends while another task is inside `WaitIO()` for a
request that replies to the child's port. If the child collected the reply
with `WaitIO()`, `DoIO()` or `GetMsg()`, or completed it with a quick
`BeginIO()`, the request can be sent again and closed after the late caller
returns, by the program or at its end. An audio open can only be closed. The
cases cover `timer.device`, `audio.device` and the other devices.
`timer.device` refuses a second caller, so the child takes the reply there
with `GetMsg()`. For the other ways the fixture counts a caller by hand.
If the child was stopped after it collected the reply of a `DoIO()`, that
`DoIO()` must still copy the result out. An
unread reply, a command in flight, a running `DoIO()` and a running handler
control still make the request lost. So does an audio request whose write
message goes to the port of a second child. Both children then end at the
same time, and the storage of the first one must stay held. After each exit no
native message may name the port of that Process or be on its list. The
fixture then overwrites the Process and lets the device reply, and the
overwritten memory must not change. A reply behind 5000 unread messages must
leave the port as well. A list with a broken link, or with a link back to its
header, must stay as it is, and a request sent during the exit is lost then too.
While a `DoIO()` is inside the device, another task's early `WaitIO()` returns
but the request cannot be sent again.

The fixture's `timer.device` has the private flag that the native one sets
with a reply. The test fails if `AbortIO()` finds that flag on a node without
the reply type, where the native device would loop. The timer expires and a
peer takes the reply just before `CloseDevice()` or a stopped `WaitIO()`
aborts the request.

For `console.device` the runner extracts the typed Window lookup. The
fixture passes a mapped Window to units 0, 1 and 3,
writes while a copied read waits, and collects the input byte. It checks
missing and wrong-type entries, a Window known only to another context,
the DOS sentinel, native rejection of unit 2 with a valid Window and
the ignored payload on unit -1.

The production `CloseWindow` thunk drains units on the selected Window.
Cases cover an original or copied read, another window, a stall after
one unit has closed, explicit retry and late `CloseDevice`. The delay hook
models a peer finishing a synchronous write or collecting the abort with
`WaitIO` and closing the device or the same window. Reopening on another
window reuses the slot and both request addresses, and in one case the
copy's slot and native allocation too. The second read must
remain pending. When a keyboard read still uses the Window's UserPort,
closure must defer after draining the console. Retry detaches the
completed keyboard reply and preserves its result.

`FreeSysRequest` keeps a busy requester mapped and drains its console
before a successful retry frees the window. If a peer frees it during
the drain, the first caller must skip the native free. The requester
fixture also checks that the text list survives refusal and that
teardown keeps the texts and Window while a live unit still names it or
a request replies to its port, the start message of an audio write
included. A keyboard read on that port defers
`FreeSysRequest` as it does `CloseWindow`.

The fixture drives the `window.class` close, iconify and disposal arms of
`do_method` and the `DisposeObject` thunk against recording native methods.
It models subclasses that return zero or refuse the attribute query,
a busy drain, and a peer sending `WM_CLOSE` during disposal with and
without a subsequent reopen. It checks both Window mappings inside the
destructor. A simulated dispatcher opens a console after the first
drain. The forwarding arms of `thunk_boopsi_dispatch` must drain it
or refuse the superclass call, including disposal with a fresh message.
When the superclass returns, the closed Window must have no mapping left,
and one opened at the same address keeps its own. A keyboard read on the
class window's own `UserPort` refuses the close; one on a port the
program made or another window uses does not, and native close must not
find that port on the Window. The fixture does not run 68k code.

The `Wait`, `WaitPort` and `GetMsg` thunks show how the closing task
can consume the read reply. `RawKeyConvert` runs with and without a
separate unit -1 open across window closure.

The key map query and installation cases exercise local
`IOERR_BADLENGTH` on a window unit, unit -1 and their copies
through `DoIO`, `SendIO` and quick and non-quick `BeginIO`. They check
the reply, the untouched buffer and count, and absence of native dispatch.

The runner takes the public `ConUnit` declaration and the production
one-way copy. The fixture checks the 68k offsets, array contents, hidden
pointers, shared and independent units, allocation failure, storage reuse
and teardown. It checks cursor updates before reply collection, idle,
incomplete and complete `CheckIO` polls, collection through `WaitIO` and `GetMsg`,
an empty `GetMsg` and a resize during `Wait`.

## audio-write-start-reply

Run `make test-audio-write-start-reply` or `make test-audio-write-start-reply-sanitize` from
`developer/debug/test/m68kemu_host`. The runner accepts `--source-root`
for running the same fixture against a separate baseline tree.

The fixture exercises the real audio submission, WaitPort and GetMsg
thunks. A recording native device posts the embedded start Message and
later the final reply. It checks both guest addresses, the still-pending
write after start, ignored stale SendIO flags, the unported message type,
and cleanup of a copy's uncollected start on owner close.

## audio-paula-attach-mark

Run `make test-audio-paula-attach-mark` or `make test-audio-paula-attach-mark-sanitize` from
`developer/debug/test/m68kemu_host`.

The fixture extracts the device bridge and deletion thunk. With a
full request table, simulated Paula calls let a
peer submit or close during quick `DoIO()` and `BeginIO()` completion.
The fixture also exercises mark clearance and refusal, marked open,
an abort delivered to a marked `DoIO()` waiter, eviction and rebinding,
`WaitIO()` after a refused submission, and refusal followed by deletion
after the reply port gains a native twin. The lock and port doubles model
recursive depth, a queued native abort reply and a signal to the waiter.
The fixture cannot establish native task ownership, scheduling, late
replies or real allocator reuse. Holding freed blocks until case end
also hides some stale reads from sanitizers.

An idle copy can stay marked by another task through the polling
budget, or a scan of a full table with a marked copy can find no
reusable slot. For a valid, writable 68k audio request without a shadow,
a refused `SendIO()` or `BeginIO()` sets `io_Error` to `IOERR_UNITBUSY`
if the same copy is still draining, with no waiter, pending work,
outstanding start message, queued final reply or deferred close on the
copy or its owner. If the address is
unbound, this applies when the binding was lost during the retry or
the table is still full with a marked copy. A refused quick `BeginIO()`
completes with that error in program memory. A refused `SendIO()` or
non-quick `BeginIO()` posts no reply, so waiting for that message can
block indefinitely.
With no mapping, `WaitIO()` returns `IOERR_NOCMD` and `CheckIO()`
returns zero. On an idle mapped copy with no final native reply to
remove, `WaitIO()` returns the program request's `io_Error`, including
`IOERR_UNITBUSY` after a refusal. `CheckIO()` returns zero while the
copy stays marked and can return its address after the mark clears.

Native Paula, I/O and lock reacquisition waits have no deadline. The
original becomes available before Paula finishes attaching it, and
its submissions check the waiting and draining marks. Native collectors can race on
the same reply, and one can return an already dequeued reply while
Paula is working. The `WaitIO()` path that releases the program lock
marks the request first. Reuse of both saved addresses can pass its
identity check. The program must keep its allocation live until
`DeleteIORequest()` returns and serialize deletion.

## audio-paula-dma-enable

Run `make test-audio-paula-dma-enable` or `make test-audio-paula-dma-enable-sanitize` from
`developer/debug/test/m68kemu_host`. The runner accepts `--source-root`
for running the same fixture against a separate baseline tree.

On the chipset series, the fixture drives the same scenarios through
the chipset bus callbacks with recording native I/O. It checks playback
when only the channel bit is set, explicit master clear and re-enable,
and initial and repeat sample spans at the chip RAM boundary, including
the zero-length register encoding. The older bridge runs through its
original standalone C fixture.

## audio-native-waitcycle

Run `make test-audio-native-waitcycle` or `make test-audio-native-waitcycle-sanitize` from
`developer/debug/test/m68kemu_host`. The runner accepts `--source-root`
for running the same fixture against a separate baseline tree.

The real audio worker dispatch runs against a recording Exec list and
signal fixture with timer and AHI doubles.
It checks active, idle and invalid cycle waits, active and queued aborts,
and reset's flush of active, queued and cycle-wait requests. A write and
reset already in the inbox exercise the write's private acknowledgement
and FIFO cancellation. A break remains pending after a control acknowledgement.
The fixture uses no AHI device or 68k program bridge.


## Native audio.device cycle-controls regression

Run `make -C developer/debug/test/m68kemu_host test-audio-native-cycle-controls`
or add `-sanitize` to the target. The fixture checks FINISH, synchronized
period and volume, and locks across multiple channels. It also checks
private WRITE, CLEAR and UPDATE acknowledgements and synchronous reply
callbacks that submit another command, including a queued WRITE flushed
by RESET, FLUSH or FREE before its submission is acknowledged. A FLUSH reply
callback waits for the cancelled WRITE's submitter-side reply. Use
`--fixture cycle-controls` when calling the runner directly or
`--fixture waitcycle` for the earlier cycle-wait tests. Pass
`--source-root /path/to/aros` through `AUDIO_NATIVE_CYCLE_CONTROLS_ARGS`
to select a source tree with the same worker layout.

## Native audio.device stop-start regression

Run `make -C developer/debug/test/m68kemu_host test-audio-native-stop-start`
or add `-sanitize` to the target. The fixture checks pause and resume
with the active write, queued writes and the logical sample position. A direct
runner invocation selects the stop-start checks by default. Pass
`--source-root /path/to/aros` through `AUDIO_NATIVE_STOP_START_ARGS`
to run the same fixture on the parent source tree. The write-start
fixture also checks the guest CMD_READ result before, during and after
a pause.

## Native audio.device mixer regression

Run `make -C developer/debug/test/m68kemu_host test-audio-native-pervol`
or add `-sanitize` to the target. Pass `--source-root /path/to/aros`
through `AUDIO_NATIVE_PERVOL_ARGS` to select a tree with the same worker
layout. The fixture records the real worker's linked writes to AHI unit 0
and reads their 32-bit stereo samples when the model releases them.
It checks the V6 open, sample type, volume, center position and unclipped
sums of two full-volume channels on the same side at both sample extremes.

The checks cover the primer and two-slot stream, immediate and synchronized
period and volume, phase and deadlines across boundary period changes
including an immediate PERVOL at a write boundary,
finite cycles and loops, FINISH, stamped STOP and abort,
FIFO commands at a boundary, and paused sample position. They cover buffer
reuse after a logical reply, refills at a block edge, CMD_READ invalidating
a join, full-mask allocation retries and cancellation of a zero-mask
allocation. Separate timer and AHI doubles exercise future clock-rate
correction, late refills joining across the ring limit, and held-slot
recovery after silence or sustained writes. They also cover ordered output faults,
timer cancellation and bounded close with held AHI writes. The AHI double
completes requests in FIFO order and records their samples. Its deadlines
model slot releases. Native AHI voice handovers and audible timing require
a target.

## Allocating OpenDevice with a locked audio channel

Run `make -C developer/debug/test/m68kemu_host test-audio-open-nowait` or
add `-sanitize` to the target. The `open-nowait` fixture runs the native
open and close hooks with the worker dispatch and a recording Exec
double. It first submits a higher-priority NOWAIT allocation directly to
the worker with a fresh lock on its only acceptable channel. It verifies
that the request completes synchronously without joining the allocation
queue and that the lock owner's separate port receives
`ADIOERR_CHANNELSTOLEN`. It also detects a pending allocation at the
vector's WaitIO while the device semaphore is held, checks the lock
notification and immediate NOWAIT failure, and retries after the notified
owner closes. A failed
open with the existing allocation key must leave the owner's channels
and worker intact and return failure to the generated device wrapper.
The fixture also checks cleanup when a first open fails and preserves
Ctrl-C during startup and close, including when no signal is free. A failed
timer open exercises the worker's resource unwind. The Exec double models
the public count update and overlaps open and close at that boundary.
It models expunge during startup and shutdown. A PID lookup misses the live
worker after acknowledgement. Both failed startup and last close by a
different task must wait for the worker's own removal notification and
unregister the hook before expunge can succeed.
It checks refusal of a supported command and AbortIO during close. Pass
`--source-root /path/to/aros` through `AUDIO_OPEN_NOWAIT_ARGS`
to select a tree with the same worker layout. The audio-open-key fixture also checks GIL
ownership on successful and failed allocating guest opens.

## Cycle waiters across audio STOP and START

Run `make -C developer/debug/test/m68kemu_host test-audio-stop-waitcycle`
or add `-sanitize` to the target. The `stop-waitcycle` fixture submits
two waiters on an active write, checks that both stay pending across STOP
and START, then expects one successful reply each at the resumed cycle
boundary. It also checks that FLUSH while stopped aborts a pending waiter.
Pass `--source-root /path/to/aros` through `AUDIO_STOP_WAITCYCLE_ARGS` to
select a tree with the same worker layout.

## Reusing a copied IOAudio address across two opens

Run `make -C developer/debug/test/m68kemu_host test-audio-copy-owner` or
add `-sanitize` to the target. The `--owner-reuse` fixture opens audio
twice with different keys. It checks that an unread final reply prevents
resubmission. After collecting that reply, it frees the guest storage via
FreeMem and gets the same block back via AllocMem. It submits a write
copied from the second open at that address. Closing the first open must
leave the write running and its successful final reply must arrive once
on the second copy's port. The default `test-audio-copied-requests`
target now runs this scenario as well.
Pass `--source-root /path/to/aros` through `AUDIO_COPY_OWNER_ARGS` to
check the parent sources.

## exec ReplyMsg() ownership

## exec Remove() on the program's own lists

## DOS file-lock handle boundary

Run from the repository root:

```sh
make -C developer/debug/test/m68kemu_host test-replymsg-owner
make -C developer/debug/test/m68kemu_host test-replymsg-owner-sanitize

make -C developer/debug/test/m68kemu_host test-remove-guest-links
make -C developer/debug/test/m68kemu_host test-remove-guest-links-sanitize

make -C developer/debug/test/m68kemu_host test-socket-bridge
make -C developer/debug/test/m68kemu_host test-socket-bridge-sanitize
```

The ordinary fixture is part of the host Makefile's `test` target; the
sanitizer target is optional. `PYTHON` and `CC` select the tools and
`REPLYMSG_OWNER_ARGS` passes runner options such as `--build-dir`.

The runner extracts the production `thunk_exec_ReplyMsg` from
`rom/m68kemu/m68kemu_thunks.c` and runs it with doubles for exec, the shadow
table and the heap. A copy m68kemu made to deliver a native IntuiMessage or
NotifyMessage is replied natively and then destroyed with its own layout. A
message of the program's own with a native twin, such as an I/O request from
CreateIORequest() that the program replies to itself, is replied natively
and keeps its shadow and memory until the program deletes it. A message only
in the program's memory goes to `m68k_reply`, and a Workbench startup reply
stops at its own handler. The fixture prints one line per check and a final
`m68kemu ReplyMsg ownership: <n> checks, <f> failed` line. On master before
this change 3 of the 9 checks fail. No CPU runs.

`REMOVE_GUEST_LINKS_ARGS` passes runner options such as `--build-dir`.

The runner extracts the production exec list thunks and their helpers from
`rom/m68kemu/m68kemu_thunks.c` and runs them on small lists in the program's
memory. Insert(), AddHead() and AddTail() link nodes there, and Remove()
unlinks a node where the program linked it, also when the node has a native
twin (an I/O request from CreateIORequest()). A native node that is on no
native list is left as it is, and a node without valid links in the
program's memory is not touched. The fixture prints one line per check and a
final `m68kemu Remove on the program's lists: <n> checks, <f> failed` line.
No CPU runs.

`SOCKET_BRIDGE_ARGS` passes runner options such as `--build-dir`.

The runner compiles `rom/m68kemu/m68kemu_socket.c` as it is, with the native
bsdsocket calls replaced by recording stand-ins whose constants differ on
purpose from the 68k ones, so every check that sees a native value also shows
the conversion. It also exercises the classic Exec library thunks. The checks
cover library version rejection, nested opens, per-task CloseLibrary and
task-exit cleanup, reopen, errno cells in four sizes, the startup
SocketBaseTagList tags and the first unsupported tag's index,
`socket()` for AF_INET only, `connect()` with old and new `sockaddr_in`,
`send()`/`recv()` bounded by the program's memory and done without the
program lock, IPv4 bind/listen/accept and datagrams, socket names and
hand-over, supported options and ioctls, `CloseSocket()`,
`WaitSelect()` with big-endian `fd_set` words, a timeout and a signal mask,
descriptors above the native set refused, and buffers over the emulator's own
low memory refused with EFAULT. Removal during an internal `WaitSelect()`
slice prevents another native wait. No CPU and no network run.

### Socket descriptors and events

```sh
make -C developer/debug/test/m68kemu_host test-socket-descriptors
make -C developer/debug/test/m68kemu_host test-socket-descriptors-sanitize
```

The focused fixture calls the -264, -270, -276 and -300 vectors. It checks
both signed descriptor arguments, native dup errors, event signal and socket
mask configuration, descriptor zero with an event, an empty queue, and
rejection of invalid output cells before dequeuing. The message vectors
report EOPNOTSUPP while guest msghdr conversion is unavailable.

### Socket error strings

```sh
make -C developer/debug/test/m68kemu_host test-socket-error-strings
make -C developer/debug/test/m68kemu_host test-socket-error-strings-sanitize
```

The focused fixture exercises the GETVAL tag used by net.lib's strerror
and the GETREF sequence used by herror. It checks errno 35 against native
text, bounded copies, guest offsets, independent task and error slots,
tag errors, and task cleanup.

### Reverse host, service port and protocol lookups

```sh
make -C developer/debug/test/m68kemu_host test-socket-netdb
make -C developer/debug/test/m68kemu_host test-socket-netdb-sanitize
```

The focused fixture checks the -216, -240, -246 and -252 vectors. It verifies
IPv4 address and network-order port arguments, reverse lookup without the
guest lock, h_errno on resolver failure, and guest hostent, servent and
protoent layouts. It also checks malformed inputs, unknown entries, bounded
alias copies and isolation from other netdb results.

make -C developer/debug/test/m68kemu_host test-lock-boundary
make -C developer/debug/test/m68kemu_host test-lock-boundary-sanitize
```

The ordinary fixture is part of the host Makefile's `test` target. It needs
Python 3.9+ and a C++17 compiler; ASan/UBSan are optional. `PYTHON` and `CXX`
select those tools. `LOCK_BOUNDARY_ARGS` passes runner options such as
`--source-root /path/to/AROS` and `--build-dir /tmp/lock-boundary`. Use a fresh
build directory; the default temporary directory is removed. The fixture is
built with `-std=c++17 -Wall -Wextra -Werror`, so a compiler warning fails the
target; the sanitizer target adds ASan and UBSan without recovery.

The runner extracts the handle table and lock helpers from
`rom/m68kemu/m68kemu_runtime.c`, `thunk_dos_Lock`, `thunk_dos_UnLock`,
`thunk_dos_CurrentDir`, `thunk_dos_SetProgramDir`, `thunk_dos_GetProgramDir`,
`anchor_locks_retired`, `exall_control`, `thunk_dos_ExAll` and
`thunk_dos_ExAllEnd` from `rom/m68kemu/m68kemu_thunks.c`, `thunk_dos_DupLock`,
`thunk_dos_ParentDir`, `thunk_dos_OpenFromLock` and `thunk_dos_AssignLock`
from `rom/m68kemu/m68kemu_thunks_gen.c`, and the Workbench startup and
program-directory teardown helpers from `rom/m68kemu/m68kemu_tasks.c`, along
with `M68KEMU_LOCK_OWNED`, `M68KEMU_LOCK_BORROWED` and `SHADOW_EXALL`. It
checks the source guards for `ACTION_FREE_LOCK`, `AssignAdd`/`AssignAddToList`,
`m68kemu_thunkgen.py`, manual `SetProgramDir`/`GetProgramDir` wiring,
`GetDeviceProc`/`FreeDeviceProc`, `MatchFirst`/`MatchEnd`, `SystemTagList`,
`CreateNewProc`, `WBStartup` locking and process-exit teardown in
`m68kemu_tasks.c` and `m68kemu_run.c`.

The checks cover owned `Lock`/`UnLock`, `NULL`, refusal and separate
one-line logging for freeing vs. reading on released, borrowed, non-lock,
containment and unaligned values, `DupLock`, `ParentDir`, lock transfer in
`OpenFromLock` and `AssignLock`,
aligned handle drops, `m68k_bptr_drop_native`, `anchor_locks_retired` across
`MatchNext` steps, `ExAll` and `ExAllEnd` on owned, borrowed and unmarked locks,
per-process and caller-process `SetProgramDir`/`GetProgramDir` exchanges,
Workbench startup lock retirement on reply or exit, and process-exit cleanup
of `pr_HomeDir` and `PRF_FREECURRDIR`. The `CurrentDir` cases check lock
mark preservation, refusal with `ERROR_INVALID_LOCK` and an unchanged
current directory, and acceptance of unmarked locks with a valid native
layout. Group 11 checks that an unmarked handle to a mock `FileLock` reaches
both `ExAll` and `ExAllEnd` and retains its slot and mark. The two calls still
refuse `NULL` and an unmarked mock lock with an invalid handler port. The
fixture uses opaque tokens and mock native locks and ports.
Sanitized runs disable leak detection by default. `ASAN_OPTIONS` can
override it.

## FileHandle packets

```sh
make -C developer/debug/test/m68kemu_host test-filehandle-packets
make -C developer/debug/test/m68kemu_host test-filehandle-packets-sanitize
```

The fixture uses the installed DOS and Exec thunks with recording
native calls. It checks read, write, seek and resize packets, guest and native
reply ports, caller IoErr, malformed pointers, and a second task attempting
Close during I/O. It reuses the guest block as ordinary memory and exercises
the old packet token again after a later Open, including when that Open
receives the same BPTR. It also checks SYS_Output for a shell and the
original program's Input and Output. The child projection fixture checks
NP_Input. Each FileHandle has its own port in `fh_Type`: SetConsoleTask(),
SetFileSysTask(), ErrorReport(), ReadLink(), AbortPkt() and NP_ConsoleTask of
SystemTagList() must give native code the port in `fh_Type` of the native
file, NULL after Close() until a later Open() takes the port, and never make a
MsgPort copy of program memory. GetConsoleTask(), GetFileSysTask() and the old
value give that port back without reading the native port, also after the
handler ended with Close(). A packet sent to another handle's port is refused.
ErrorReport() gets the native file handle for REPORT_STREAM, the native lock
for REPORT_LOCK, the native DosList of a copy for REPORT_VOLUME and the name in
program memory for REPORT_INSERT, or zero; REPORT_TASK passes unchanged.

Pass `--source-root /path/to/AROS` to select the source tree. With master the
first new assertion is the Open result's guest FileHandle address. Use
`--prepare-only --build-dir /tmp/filehandle-packets` to extract sources
without compiling.

## iffparse.library for 68k programs

```sh
make -C developer/debug/test/m68kemu_host test-iffparse-program
make -C developer/debug/test/m68kemu_host test-iffparse-program-sanitize
```

Both targets are part of `test`; `IFFPARSE_PROGRAM_ARGS` passes runner options
such as `--source-root PATH`. The runner extracts the memory accessors,
handle helpers, the `FileHandle` that `Open` builds, DOS `Open` and `Close`
thunks, the manual and generated
iffparse thunks, and the layout rows used by the bridge. It checks where
context teardown calls the cleanup hook.

The fixture checks the 12-byte `IFFHandle`, DOS seek flags, stream kinds,
and native buffering. Teardown cases cover live streams, an already closed
clipboard, a reused DOS slot, and a DOS reopen at the same native address.
`CloseIFF` after the file or clipboard was closed must pop the contexts
through the bridge's own stream hook and leave the handle ready for a new
stream, except over a buffered chunk of unknown size.
Chunk reads check the full destination span. `IDtoStr` checks its buffer
and returns the guest address. Scalar chunk registration requires an
allocated handle, and pair registration checks big-endian longs and bounds.
Guest hooks are refused.

The record tests hold context copies across parsing, reads and writes.
They cover property and collection copies whose sizes change, collections
that receive items from nested contexts, and a full shadow table. Custom
local item tests cover guest data, typed arguments, scope, replacement and
purge.

## Custom chip and CIA bus parity

Run from the repository root.

```sh
make -C developer/debug/test/m68kemu_host test-chipset-bus
make -C developer/debug/test/m68kemu_host test-chipset-bus-sanitize
make -C developer/debug/test/m68kemu_host test-chipset-bus \
    CHIPSET_BUS_ARGS='--source-root /path/to/aros-master'
```

The ordinary target is part of the host Makefile's `test` target. It needs
Python 3.9+ and a C++20 compiler. The optional sanitizer target uses ASan
and UBSan. `PYTHON` and `CXX` select the tools. `CHIPSET_BUS_ARGS` passes
runner options to either target.

The fixture includes observations derived from master at `9a0c82c1` and
regressions for later chipset changes. The sequence covers custom and CIA byte
and word accesses, beam rollover, IRQ priority and cadence, CIA masks and
timer deadlines, Paula DMA requests and isolation between contexts.
The scripted E clock checks late VBlank polls, coalescing after a gap,
low-word rollover and the remaining wait at 1 MHz and 709379 Hz.
Forced PORTS, EXTER and AUD0 requests exercise server priority, masking,
Z flag claims and vector precedence. For each of AUD0-AUD3, the wait path
checks that a program's request is due immediately and dispatched once
without a private audio allocation.
Startup reads match the running PAL A1200 for INTENAR, DMACONR, ADKCONR
and POTGOR. The program checks VERTB before adding a server, masks and
resumes frame delivery, removes the server, reads INTENAR and adds it
again, and checks SOFTINT before calling the real `Cause`
thunk. A recording callback distinguishes that call from the separate
acknowledgement of an explicit SOFTINT request.
The runner uses the chipset module when present. For master it extracts the
equivalent clock, CIA and Paula code from their original files. Both paths
use the selected tree's CPU callbacks and interrupt polling code with a
fake CPU state, deterministic E clock and recording audio I/O. The
fixture needs neither a native SDK nor a Moira checkout.

The runner also accepts `--source-root` directly. Use
`--prepare-only --build-dir /tmp/chipset-bus` to retain the selected
production excerpts without invoking a compiler.

## Paula native audio requests

```sh
make -C developer/debug/test/m68kemu_host test-paula-beginio
make -C developer/debug/test/m68kemu_host test-paula-beginio-sanitize
make -C developer/debug/test/m68kemu_host test-paula-beginio \
    CHIPSET_BUS_ARGS='--source-root /path/to/aros-at-cbfa7f45'
```

These targets select the Paula cases from the chipset bus fixture. The
audio.device stub records flags, period and volume at BeginIO entry.
The SendIO and DoIO stubs overwrite flags as Exec does. DMA writes must
arrive with ADIOF_PERVOL and controls must carry ADIOF_PERVOL | IOF_QUICK.
The checks cover the initial write, later writes and changes to period
and volume while DMA is active. A quick period or volume update must
skip WaitIO. The delayed flush exercises the shared control path after
the device clears IOF_QUICK and checks reply signalling and GIL restoration.
After a private write fails, the fixture checks that the channel bit clears
without an audio request or automatic retry. Setting the bit again, with or
without a prior clear, must submit one write and latch the request on success.
The stub distinguishes a plain abort from losing the channel to another program.
At `cbfa7f45`, the device sees zero flags on writes and only IOF_QUICK on
controls. No Moira checkout or native audio device is required.

## Chipset register histogram

```sh
make -C developer/debug/test/m68kemu_host test-chipset-regtrace
make -C developer/debug/test/m68kemu_host test-chipset-regtrace-sanitize
make -C developer/debug/test/m68kemu_host test-chipset-regtrace \
    CHIPSET_REGTRACE_ARGS='--source-root /path/to/aros-at-a946d89f'
```

The host `test` target runs the ordinary fixture. The sanitizer target adds
ASan and UBSan. Both use the selected tree's chipset module, interpreter
memory callbacks and optional engine callbacks with a small stand-in for the
CPU state. The fixture captures `bug()` output and controls the DOS trace
setting. It needs Python 3.9+ and a C++20 compiler.

The same checks run on the base and candidate. They cover default silence,
normal register values, custom byte lanes and ignored writes, CIA mirrors,
per-program isolation, and the complete sorted report at context close. The
fixture also runs both Workbench launch paths and checks that the trace
setting is read once before the startup message is queued. A second start
still resets DMACON and preserves the trace choice. The runner accepts
`--prepare-only --build-dir /tmp/chipset-regtrace` for extraction without
compiling. The fixture needs no Moira checkout.

## Chipset blitter

```sh
make -C developer/debug/test/m68kemu_host test-chipset-blitter
make -C developer/debug/test/m68kemu_host test-chipset-blitter-sanitize
make -C developer/debug/test/m68kemu_host test-chipset-blitter \
    CHIPSET_BLITTER_ARGS='--source-root /path/to/aros-at-a946d89f'
```

The fixture exercises the production custom register callbacks against
independently computed results for copy, all 256 minterms, shifts,
overlapping descending copy, fill and lines in all octants. It also checks
chip and mapping boundaries, OCS/ECS size fields, DMA enable, BBUSY, BZERO
and level-3 interrupt dispatch. The graphics tests select the guest LVOs from
the production tables. A controlled nested callback stand-in checks
ownership, queue order, guest callback registers, continuation through Z,
cleanup and waiting. Both revisions run the same assertions.

The ordinary target is part of `test`. It uses Python 3 and a C++20 compiler.
Use `--prepare-only --build-dir /tmp/blitter` to prepare the fixture without
compiling it.

## Chipset interrupts in guest child tasks

Run from the repository root.

```sh
make -C developer/debug/test/m68kemu_host test-child-irq
make -C developer/debug/test/m68kemu_host test-child-irq-sanitize
make -C developer/debug/test/m68kemu_host test-child-irq \
    CHILD_IRQ_ARGS='--suite child-irq --source-root /path/to/aros-at-a5e0f148 --moira-root /path/to/Moira'
```

The ordinary target is part of `test`. It uses Python 3, a C++20 compiler
and Moira from `rom/m68kemu/Moira` in the selected source tree. Use
`--moira-root` to point to a separate checkout. `CHILD_IRQ_ARGS` passes
runner options to either target. Use `--prepare-only --build-dir /tmp/child-irq`
to extract the selected Wait code without invoking a compiler.

The original cases run a real Moira child CPU after its mock parent has
registered the handler and stopped. They exercise VBlank under `Forbid()`,
two timed VBlank deliveries during an Exec `Wait()`, and a one-shot CIA-A
interrupt on a runnable child. The fixture checks the supervisor IPL,
the guest lock owner, and the callback's CPU context. A deterministic host
clock and timer replace the native timer device. The runner reports each
case and exits 1 if any case fails. All three are expected to fail on
`a5e0f148`.

The timer `WaitIO()` and `DoIO()` cases run with all user signals allocated.
They check `DoIO()` submission through `BeginIO()` and quick return,
VBlank deadlines inside the call, outer registers, quick and completed
requests, stale and shared signals, ignored and foreign ports, reuse from a server
and `AbortIO()`. The collected request must keep its reply type.

## Chipset sources armed during Wait

```sh
make -C developer/debug/test/m68kemu_host test-chipset-wait-arm
make -C developer/debug/test/m68kemu_host test-chipset-wait-arm-sanitize
make -C developer/debug/test/m68kemu_host test-chipset-wait-arm \
    CHILD_IRQ_ARGS='--source-root /path/to/aros-at-a946d89f --moira-root /path/to/Moira'
```

The child IRQ fixture also runs four cross-task cases in `test`. When task A
enters its native Wait, the simulated scheduler runs task B under the GIL.
Task B installs a VBlank server, enables VBlank in INTENA, or starts a CIA-A
timer. In the fourth case a VBlank timer is already scheduled, and task B
starts a CIA-A timer with an earlier deadline. The same cases run against
either source tree. They check the first guest IRQ's level and simulated
delivery time, one private wake per arming sequence, and the guest Wait
return mask. All four are expected to fail on `a946d89f`.

## input.device handlers

`make test-input-handlers` runs the host fixture against the actual handler
bridge, the Exec memory, Signal and PutMsg paths and the program lock's queue, with doubles for
the input device, the guest tasks' side of the lock and guest invocation. It checks signed native priority, duplicate and failed
registration, DoIO/SendIO/BeginIO completion, chain removal, modification and
insertion, tablet payloads, malformed results, GIL contention, faulted and
stopped tasks, and removal through CloseDevice, child exit and context teardown.
It also checks pass-through without a timer or wait for a lock owner in
`DoSyncAction()`, including a handler after a simulated Intuition handler
that adds `IECODE_NEWACTIVE` and wakes the caller before the device reply.
Above Intuition, a simulated Commodities handler replaces the stack event.
The bid must return the copy unchanged well before its deadline when the
preempted caller reaches `WaitIO()`.
Unrelated null events reach the handler on a yield or with a free lock.
After the actual drop and reuse step, a handler installed by the task at
the reused address consumes a fresh raw-key event. Native process creation
and 68k handler invocation use stand-ins here.
It uses the callback thunk selector and console conversion thunk to check that
`RawKeyConvert()` returns a character and preserves the chain for the next
handler and that a later `BeginIO()` ends that invocation, with
`test_moira_exec` checking D0, the stack on return and the reason for refusal.
The handler allocates with `AllocMem()` and posts with `PutMsg()` to a
program port. The receiving task frees the message with `FreeMem()`.
The fixture also checks a handler freeing memory itself, including
`AllocVec()` and `FreeVec()`, and a refused port passing the chain through.
`test_moira_exec` also exercises the callback CPU with 68k instructions for
Signal and its Z flag, a returned chain head, the instruction limit, a refused Wait,
and allocation, posting, freeing and context teardown with a live allocation.

`make test-input-handlers-sanitize` runs the focused fixture with AddressSanitizer
and UndefinedBehaviorSanitizer. Use `run_input_handlers.py --source-root PATH`
to test another checkout with the same input bridge.

## Engine calls while another one is out

Run from the repository root.

```sh
make -C developer/debug/test/m68kemu_host test-engine-busy
make -C developer/debug/test/m68kemu_host test-engine-busy-sanitize
```

The ordinary target is part of `test`. It uses Python 3, a C11/C++20 compiler
with pthreads and Moira from `rom/m68kemu/Moira` (or `--moira-root`).
`ENGINE_BUSY_ARGS` passes runner options such as `--source-root PATH` or
`--build-dir PATH`.

The runner compiles the production `m68kemu_moira.cpp` and `m68kemu_chipset.c`
with the lock, engine and chipset waits, and task and timer cleanup extracted
from `m68kemu_tasks.c`, the nesting counts from `m68kemu_shadow.c` and the
`Forbid`, `Disable`, `Enable`, `Permit`, `Cause` and `Exit` thunks from
`m68kemu_thunks.c`. Host tasks are threads, and the engine is a double that
answers `M68KENG_ERR_STATE` to any call made while another is out, as a real
domain does. The busy cases park a task's engine call in a Paula register
write with the program's lock released.

The first-task reuse case uses the real drop and forget steps before placing
the replacement task in a child slot. It checks engine eligibility and a
nested interpreter callback. The same calls run with a NULL-task orphan when
the fixture's task allocator has no free slot.

The groups check: FPU callbacks (direct, nested through an integer callback,
nested through an FPU callback, inside an interrupt and with the interrupt level
raised) that wait and then see their caller's FP registers; a Line-F step of
another task; `Forbid()` and `Disable()` that stay in their thunks until the
engine returns, the saved `Forbid()` that `m68k_gil_obtain()` gives back, and
the order of the wait for a bound audio port; a fault and a clean stop that
wake two waiters, which then do not start; an FPU store to `DMACON` through
`fpu_step()`, with the retired CPUs, the pending invalidation and the wake-up
in order; and a VBL request and `Cause()` held until the engine returns.
Engine exit wakes a guest in `Wait()` to service the pending VBL.
The interrupt ownership checks cover a stale level sample, an autovector for
a level already in service, and an attempt by another task to advance the
server chain. They also check that the owner keeps the lock during an audio
wait and when it attempts to yield with another task confirmed queued, while
a non-owner can give up the lock in both cases.

A quiet bridge wait checks that a fault wakes the waiter without an
application signal. A normal stop leaves the wait registered. The fixture
holds the native wait until the thread reporting the fault releases the
program lock, so the count measures the bridge wait itself.
Timer-backed `Delay()` return and removal check one close, both frees and no unsent collection.

Remote `RemTask()` checks cover a runner parked in `Wait()`, in a callback
that calls `Wait()` with or without a private task state, in timer-backed and
one-tick fallback `Delay()`, and in the program lock queue after yielding
from a 68k loop. In these cases the caller finishes after the
target unwinds. Separate instructions witness the inner and outer callback
frames and the skipped finalPC. The check observes no loop increment after
removal. Empty 68k ports and native ports signalling their
own runner exercise both bridge `WaitPort()` paths with post-wait and finalPC
markers. Two removers can pin one runner, and removing a waiting remover
drops its pin while leaving the first stop pending. A held native Paula call
lets the caller continue at the deadline, including on the orphan state
and during a held `CMD_FLUSH` after the previous reclaim returns. The
engine stays busy until the host callback reports the stop. The runner
skips both post-call and finalPC markers. The port-twin
fixture checks the live polling `WaitIO()` helper's lock pair, a timely abort
reply and a late reply collected after the remover returns. Thunk checks
cover a reply at the final locked sample and a blocked native abort.
The binding stays marked until collection and the stopped poller leaves
the program's result fields untouched.
The port-twin fixture aborts when a case calls its `Delay()` double far more
often than the removal bound allows, so a case that cannot end fails.

The caller yields at its next boundary where it may yield. A callback,
`Forbid()`, `Disable()`, an interrupt the task serves, or a nested hold of the
lock can delay that boundary. The waiters then get the lock in arrival order
behind any task already queued, and the caller queues behind all of them.
The process loop tests this after an audio write in a slice, in a Line-F
step, and in a callback. The test releases the audio wait once both peers
have parked. The callback keeps the request set through its
remaining instructions, and a second callback starts with the request
already set. Both return before either waiter runs. The first waiter runs a
short program to its end before the second gets the lock.
The checks count MMIO slices executed by the double. A separate wait made
two lock levels deep checks the saved and restored `Forbid()` and `Disable()`
counts, the published task, and the ExecBase nesting bytes on return.

Two more groups check the late attach: an integer callback, in a fresh and in a
reused slot, returns while the audio wait is still held, and a child task
starts at once and has the reset FPU state at its first FPU instruction. The
reused integer slot makes no state transfers, slices or FPU steps. The next
group checks that a callback whose same-task caller has no engine CPU gets
a fresh engine CPU with a reset bank and null frame, even in a reused slot.
It also checks successful retries at the first FPU instruction of a child
and of a callback, and that a callback without a same-task caller reuses
its slot's engine CPU and imports a cleared bank.

Another group checks IRQ cleanup on task-state drop and after `Exit()` in
child AUD0 and CIA-A handlers or a nested callback. It checks cleanup before
child exit code, peer wake-ups, later IRQs and preservation of peer and
enclosing dispatches.

## GetScreenDrawInfo() shadow

```sh
make -C developer/debug/test/m68kemu_host test-drawinfo-shadow
make -C developer/debug/test/m68kemu_host test-drawinfo-shadow-sanitize
```

Both targets are part of `test`; `DRAWINFO_SHADOW_ARGS` passes runner options
such as `--source-root PATH`. The runner extracts `sync_fields()`,
`m68k_drawinfo_extras()`, `shadow_create()`, the intuition -690 entry of the
manual table, the `DrawInfo` rows of `m68kemu_shadow_layouts.h` and the native
`struct DrawInfo` of `compiler/include/intuition/screens.h`. The fixture
supplies the heap, the shadow table and a native DrawInfo.

It reads the 68k DrawInfo the program gets: version, pens, font and depth,
`dri_Resolution.X/Y` at +14 and +16 and `dri_Flags` at +18, big-endian. The
native Image pointers of `dri_CheckMark` and `dri_AmigaKey` must not reach the
program, so +22 to +49 must stay clear, and no byte past the 50 of the
structure or the pen table may change. A second call must return the same
shadow and hold no second reference.

## Release pens at exit

```sh
make -C developer/debug/test/m68kemu_host test-release-pens
make -C developer/debug/test/m68kemu_host test-release-pens-sanitize
```

Exercises the graphics pen thunks (`ObtainBestPenA`, `ObtainPen`, `ReleasePen`,
`FreeColorMap`), Intuition `CloseScreen()` / `CloseWorkBench()`, and
`M68KEmu_DestroyContext()` against recording native stubs. Checks per-`(ColorMap,
pen)` reference counting, forgetting records via `pens_forget()` on closed
screens, freed ColorMaps, and `CloseWorkBench()` (while keeping records when
`CloseScreen()` is refused), NULL `ColorMap` guards, 256-entry tracking capacity
(`M68KEMU_MAX_PENS`), `ULONG` count saturation, NULL `IntuitionBase` handling,
and `m68k_pens_cleanup()` idempotence. Pass `--source-root PATH` to test another
checkout.

## UpdateBitMap() displayable BitMap filter

```sh
make -C developer/debug/test/m68kemu_host test-update-bitmap
make -C developer/debug/test/m68kemu_host test-update-bitmap-sanitize
```

Both targets are part of `test`; `UPDATE_BITMAP_ARGS` passes runner options
such as `--source-root PATH`. The fixture extracts the active graphics -1206
thunk (`thunk_gfx_UpdateBitMap_m` or generated fallback) with `m68k_bitmap_in()`
and verifies that shadowed/handle/screen HIDD BitMaps forward to native
`UpdateBitMap()`, mirrored screen planar BitMaps call `planar_refresh()`, and
non-HIDD planar BitMaps, 68k BitMaps, NULL, and truncated pointers make no
native call.

## ChangeVPBitMap() native structure filter

```sh
make -C developer/debug/test/m68kemu_host test-change-vp-bitmap
make -C developer/debug/test/m68kemu_host test-change-vp-bitmap-sanitize
```

Both targets are part of `test`; `CHANGE_VP_BITMAP_ARGS` passes runner options
such as `--source-root PATH`. The fixture extracts the active graphics -942
thunk (`thunk_gfx_ChangeVPBitMap_m` or generated fallback) with
`m68k_bitmap_in()` and verifies that a ViewPort handle or type-6 ViewPort
shadow, a native HIDD or screen BitMap, and a native DBufInfo handle forward to
native `ChangeVPBitMap()`, while 68k structures, shadows of other types given
as ViewPort or DBufInfo, invalid handles, non-HIDD planar BitMaps, and NULL
arguments make no native call.

## diskfont AvailFonts() 68k layout

```sh
make -C developer/debug/test/m68kemu_host test-availfonts
make -C developer/debug/test/m68kemu_host test-availfonts-sanitize
```

Both targets are part of `test`; `AVAILFONTS_ARGS` passes runner options such
as `--source-root PATH`. The fixture extracts the active diskfont -36 thunk
(`thunk_diskfont_AvailFonts_m` or generated fallback) with `availfonts_out()`
and verifies plain and `AFF_TAGGED` 68k layouts, partial-prefix fill and count
on shortage, `TA_DeviceDPI` filtering, `AvailFonts(NULL, 0)` size queries,
low-memory guard refusal, single-scan typical scratch sizing, bounded growth
and tagged overlap retry, and zero-count bridge failure handling.

## diskfont NewFontContents() / DisposeFontContents()

```sh
make -C developer/debug/test/m68kemu_host test-newfontcontents
make -C developer/debug/test/m68kemu_host test-newfontcontents-sanitize
```

Both targets are part of `test`; `NEWFONTCONTENTS_ARGS` passes runner options
such as `--source-root PATH`. The fixture extracts the active diskfont -42 and
-48 thunks with `fontcontents_tags_out()` and verifies `FCH_ID`, `TFCH_ID`,
`OFCH_ID`, full-tag-array boundary handling (`name_bytes == 0`), preservation
of all non-indirect value tags (`TA_DeviceDPI`, `OT_DotSize`, `OT_PointHeight`)
while skipping control and `OT_Indirect` tags, `MAXFONTNAME` / program-memory
validation of `fontName`, immediate disposal of the native block, and
bridge-tracked ownership in `DisposeFontContents()` (ignoring foreign,
interior, duplicate, out-of-range, and NULL addresses).

## Screens on the program's own BitMap

```sh
make -C developer/debug/test/m68kemu_host test-screen-custom-bitmap
make -C developer/debug/test/m68kemu_host test-screen-custom-bitmap-sanitize
```

Both targets are part of `test`; `SCREEN_CUSTOM_BITMAP_ARGS` passes runner
options such as `--source-root PATH`. The runner extracts `m68k_window_flags_in`,
`newscreen_in`, `thunk_intuition_OpenScreen`, `thunk_intuition_OpenScreenTagList`,
`open_screen`, `thunk_intuition_CloseScreen`, `m68k_bitmap_in`,
`thunk_gfx_GetBitMapAttr_m`, `m68k_planar_touch`, and (when present)
`screen_bitmap_drop`, `screen_bitmap_in`, and `m68k_screen_bitmap_flush` from
`rom/m68kemu/m68kemu_thunks.c` over a recording chunky native screen and
program heap.

The fixture checks `SA_BitMap` and `CUSTOMBITMAP` (`ns_CustomBitMap`) screens,
`SA_BitMap` overriding `ns_CustomBitMap`, the full `NewScreen` span required
for reading the bitmap pointer, and `CUSTOMBITMAP` in the 68k screen flags
after a successful custom open. `GetBitMapAttr()` on that screen answers
from the program's header, including the standard flag, while an ordinary
screen's attributes come from its native bitmap.

The fixture checks the opened screen's dimensions for omitted, zero and
standard-size axes, each axis defaulted on its own, and top-left cropping
when the BitMap is larger than the native screen. It covers interleaved
rows at full stride, refusal when a requested row would reach into the
next plane or the plane spacing is inconsistent, and fresh-plane fallback
for missing planes, undersized BitMaps, native shadow BitMaps and
dimensions above 16384.

The fixture also checks incremental word runs at the shared wait hook,
preserving native pixels on unchanged words and clipping widths that are
not multiples of 16. It checks close refusal followed by repaint and
successful close, preservation of the program's planes on close,
coexistence with an ordinary screen without tracing that screen as a
bitmap request, and release of the older copy when a second custom
screen takes over.

## Backfill tags and Window input

```sh
make -C developer/debug/test/m68kemu_host test-backfill
make -C developer/debug/test/m68kemu_host test-backfill-sanitize
```

`run_backfill.py` extracts the window and screen open thunks, Window setup,
port synchronization and the `ModifyIDCMP` thunk. Native calls are doubles.
The fixture checks backfill tags and screen clearing. It opens a window with
`OpenWindowTagList`, saves `IDCMPFlags` from the program's copy, narrows input
and restores the saved mask, checking the port and signal bit throughout.
On reused storage it checks native scalar fields, initially clear `UserData`
and a zero opening mask, then enables and disables input and checks that
the port appears and disappears while the program's `UserData` survives.

## OpenScreen() / OpenScreenTagList() font and mode requests

```sh
make -C developer/debug/test/m68kemu_host test-openscreen-request
make -C developer/debug/test/m68kemu_host test-openscreen-request-sanitize
```

Both targets are part of `test`; `OPENSCREEN_REQUEST_ARGS` passes runner options
such as `--source-root PATH`. The fixture extracts `newscreen_in()`,
`open_screen()`, `screen_mode_size()`, `screen_mode_pick()`, `textattr_in()`,
and the `OpenScreen`/`OpenScreenTagList` thunks. It checks memory and disk
fonts, including a path whose file part differs from the registered name,
and release after a successful or failed
native open. It also checks a name outside program memory, fallback to
`topaz.font` 8, and a `NewScreen` at the end of program memory with either
the full span or one byte missing. A tag-only request can supply `SA_Font`.
The mode cases check explicit IDs, acceptance of one exact-size
`BestModeIDA()` result on the source display, and fallback to the default
public screen's mode. Plain `OpenScreen()` skips the mode search at the
public screen's size or at standard size.

## ASL requester shadows

```sh
make -C developer/debug/test/m68kemu_host test-asl-requester
make -C developer/debug/test/m68kemu_host test-asl-requester-sanitize
```

The ordinary fixture is in the host Makefile's `test` target. It uses
Python 3 and a C99 compiler. `PYTHON` and `CC` select the tools. The
optional sanitizer target adds ASan and UBSan without recovery.
`ASL_REQUESTER_ARGS` accepts `--source-root /path/to/AROS` and
`--build-dir /tmp/asl-requester`. To test the negative control, point
`--source-root` at master without the manual ASL thunk table. When the
manual table is present, use the runner from the same commit as the
library sources.

The fixture extracts the ASL thunk bodies selected by the manual and
generated tables, the ASL tag translator, shadow registration, lookup and
removal, and the context's ASL cleanup call when present. Its native ASL stub
covers initial tags, stripped hook and 68k-layout tags, explicit numeric ASL
tags above the program heap threshold, unterminated string tags dropped at the
end of program memory, shadow/handle object tags, pen tables bounded across
`AllocAslRequest()` and later `AslRequest()` calls by each FontRequester's
effective `ASLFO_MaxFrontPen`/`ASLFO_MaxBackPen` (default 32), file and drawer
selection, multiselect `fr_NumArgs`/`fr_ArgList` projection (counts over 64
entries, name truncation, `NULL` `wa_Name`, `NULL` `wa_Lock`, borrowed
drawer-lock retirement, same native lock reuse, owned-lock preservation,
drawer-lock sharing across requesters, and passing `fr_ArgList[0].wa_Name` as
`ASLFR_InitialFile`), repeated requests,
cancel updating numeric fields and `UserData` while keeping unchanged string
blocks, `fr_ArgList`, and its borrowed lock at their existing addresses, program
UserData, both embedded font attributes, screen-mode fields, and the legacy
file API. It checks that frees and context teardown release the owned
allocations, that invalid requester values never reach ASL, and that long
strings are truncated and terminated. It also checks allocation rollback on
alloc, on cancelled-request OOM (keeping `fr_ArgList` and its borrowed lock
intact), and at each failure step on an accepted reuse (each string, `WBArg`
block, and full handle table), confirming previous shadow values and strings
stay intact while `fr_NumArgs`/`fr_ArgList` are cleared and the already-freed
drawer lock handle is retired.

## Task tc_TrapCode exception dispatch

Run from the repository root.

```sh
make -C developer/debug/test/m68kemu_host test-trapcode
make -C developer/debug/test/m68kemu_host test-trapcode-sanitize
```

The ordinary target is part of `test`. It uses Python 3, a C11/C++20 compiler
and Moira from `rom/m68kemu/Moira` (or `--moira-root`). `TRAPCODE_ARGS` passes
runner options such as `--source-root PATH` or `--build-dir PATH`.

The runner extracts the actual `shadow_fields_Task` and `shadow_fields_ExecBase`
rows from `m68kemu_shadow_layouts.h`, the ExecBase and root Process projection
block from `m68kemu_shadow.c`, `m68k_process_of()` / `thunk_exec_FindTask()`
from `m68kemu_thunks.c`, and `m68k_ts_find()` / `m68k_ts()` / `m68k_ts_main()`
/ `m68k_task_shadow()` from `m68kemu_tasks.c`, then compiles them with real
Moira, `m68kemu_memory.c` and `m68kemu_moira.cpp`.

The checks cover: `tc_TrapCode` starting at `M68KEMU_FAULT_STUB` in the root
Process, in new child/other Task shadows, and in `ExecBase->TaskTrapCode`
(which has no ExecBase layout row), plus `tc_TrapCode` and `tc_TrapData`
preservation across `FindTask()`/`m68k_process_of()` refreshes on a dirty heap
without touching the native `struct Task`; all six integer exceptions (divide by
zero, CHK, TRAPV, TRAP #3, illegal instruction, and privilege violation from
user mode) recording vector number, format word, stacked PC, format-2
instruction address and `MOVE USP,An`; both supervisor recovery patterns
(patching stacked PC + RTE and building a custom user-mode recovery frame);
`willExecute()` special cases (skipped `MOVEC`, 68040 `CINV`, unconsumed Line-F
after `CINV`, Line-A thunks and program-owned VBR vectors); fault fallback with
the default stub, after restoring the saved old value, with explicit 0, or with
invalid trap addresses; chaining from a program handler to the saved default via
`MOVE.L old,-(SP); RTS` after division by zero in root and child Tasks, and
`MOVEA.L old,A0; JMP (A0)` after an illegal instruction in the root Task,
including the stack floor with and without room for the stub's frame;
the default Line-F route at the floor with exactly enough room for both
frames and the vector slot intact, where an installed handler still needs
space for the vector longword;
unsafe stack spans on initial and recurring faults, a separate private-stack
case, device-page overlap, and lookup during the root-slot handoff; Format
Error (vector 14) dispatch; and `FTRAPcc` (vector 7) and `BSUN` (vector 48)
reported by a mock engine via `engEnterHandler()`. It also reports arithmetic
FP exceptions with formats 3 and 0, checking the vector longword and CPU
frame at task handler entry and the PC, SR and SP after `addq.l #4,sp; rte`.
The format 3 frame fits exactly with room for an immediate chain, and one
byte less is refused before any frame write. With the default task handler,
dispatch reports the original arithmetic fault with the CPU frame in place
and before pushing the vector or executing the fault stub. The mock also covers
resuming after a completed FPU step with the low-memory guard on and a
relocated Line-F vector that held the fault stub. The checks cover isolation between parent and child
`M68KEmu_RunTask` CPUs, `M68KEmu_Call68k` inheritance of the caller's
`tc_TrapCode`, and rejection on the input callback CPU (`ts == nullptr`).

Vector 10 bypasses `tc_TrapCode`. The separate `test_moira_exec` fixture
steps an unclaimed A-line word between library calls with a counting
handler at the original or relocated vector. It checks the stacked PC,
the return after the word and bounded fault delivery without a handler.

A handler that uses stack and chains without restoring SP can still push
the stub's Line-A frame below the floor.

An overlapping Line-F frame can overwrite a relocated vector slot before
the CPU reads it. If the slot becomes the faulting PC, the CPU retries
the instruction and the next Line-F skips the stack-room check because the
slot now holds a program vector.

The interpreter can still jump to zero if a relocated zero slot overlaps
reserved low memory and `pokeVectorSlot()` cannot restore the stub.

## Task trap allocation and AllocTrap/FreeTrap

Run from the repository root:

```sh
make -C developer/debug/test/m68kemu_host test-trapalloc
make -C developer/debug/test/m68kemu_host test-trapalloc-sanitize
```

The ordinary target is part of `test`. It uses Python 3 and a C99 compiler,
with ASan/UBSan for `--sanitize`; no Moira checkout or native SDK is needed.
`TRAPALLOC_ARGS` passes runner options such as `--source-root PATH` or
`--build-dir PATH`.

The runner extracts `shadow_fields_ExecBase`, `shadow_fields_Task` and
`shadow_fields_Process` rows from `m68kemu_shadow_layouts.h`, the ExecBase and
root Process setup plus `shadow_create()` from `m68kemu_shadow.c`,
`m68k_process_of()` and shadow registry helpers from `m68kemu_thunks.c`,
memory accessors from `m68kemu_intern.h`, and either the manual
`AllocTrap`/`FreeTrap` thunks (`-342`, `-348`) when registered in
`m68kemu_thunks_exec[]` or the generated thunks from `m68kemu_thunks_gen.c`.

The groups check that: `ExecBase->TaskTrapAlloc` (320) and `Task`/`Process`
`tc_TrapAlloc` (34) and `tc_TrapAble` (36) have no layout rows and start at the
classic AmigaOS defaults (`0x8000` with `TRAP #15` reserved, `tc_TrapAble` `0`)
on a dirty heap across `shadow_init_execbase()`, `m68k_process_of()` and
`shadow_create()` without copying native AROS `TF_ETASK` pointer halves; program
writes survive `FindTask()` and `shadow_create()` refreshes without modifying
the native Task or ETask; `AllocTrap(-1)` allocates 14 down to 0 (15 traps,
first mask `0xC000`, full mask `0xFFFF`), refuses the 16th with `-1`, and
`FreeTrap()` restores `0x8000`; specific `AllocTrap(3)`, duplicate refusal,
`FreeTrap(-1)`, `AllocTrap(15)` refusal on a fresh task, any negative
`AllocTrap(-2/-100/INT32_MIN)` allocating the highest free trap, out-of-range
`>= 16` refusals with `-1`, and explicit `FreeTrap(15)` behave cleanly; parent,
child and plain Task shadows keep independent pools; an invalid allocation
request creates no shadow, a stale launcher entry cannot claim the reserved
root slot, and missing layout, OOM,
low-memory guard and out-of-bounds shadow refusals fail safely without touching
native Exec.
The ExecBase refresh also checks that a native sync preserves `AttnFlags`.
`test_engine.cpp` checks the word and the 68k startup test of `AFF_68881`
after root CPU selection.

## Rejected device commands

`test-device-ioreqs-cleanup` reuses a standard request for
`NSCMD_DEVICEQUERY` and another unknown command. The bridge refuses the
query locally. The device double receives the other command. The cases
check zero and nonzero program counts, buffer guards and an asynchronous
completion that supplies its own count on error. The fixture also checks
gameport event and trigger refusals and one-byte controller types.

`test-io-copied-requests` checks device queries, keyboard event reads and
trackdisk geometry refusals. It checks transfers ending at the last byte
of program memory and one byte beyond, including console writes with
length -1 with and without a terminating NUL.

## Device requests at task exit

Both targets below are part of `test` and have `-sanitize` variants.

`test-device-ioreqs-cleanup` models peer submissions to a departing
Process, audio start-reply removal with a final reply still queued for
a different signaling task, completion writeback, per-child storage hold
recording and release, and `CloseDevice()` with in-flight requests
(completing after `AbortIO()`, including `timer.device` unit 0, closing at
`CloseDevice()` rather than teardown and writing completion fields back to
the 68k request while teardown leaves them alone; aborting with the program
lock held when a `waiting` or `draining` mark is set at entry; a waiter
collecting the reply and closing the request as soon as the lock is released;
returning to the mark poll within the same bound when a peer enters
`WaitIO()` during the close drain lock drop; a stubborn device deferring
after the bounded poll while keeping `m->submitter` intact for later task
exit; a unitless request skipping `AbortIO()` and closing if it completes
within the bound or deferring otherwise; a departing Process exiting during
the close drain lock drop without calling `WaitIO()` on the lost port; and
a peer collecting a request before Process exit sets `lost_process_port`).
A nested timer `WaitIO()` cannot take the outer waiter's slot. A peer
`GetMsg()` during collection leaves no reply for a second removal.
The idle request cases cover unmapped and open requests, `WaitIO()` after
`CheckIO()`, and another wait after collection with `WaitIO()` or `GetMsg()`.
They reopen `input.device` with `IND_ADDHANDLER` or `IND_REMHANDLER` still
set, then submit that command to check that a posted reply remains
collectible. The fixture uses `input_handler_complete()` to post the reply.
It submits again after `CheckIO()` and collects just the new handler reply.
A child that sends a handler command with a peer's reply port and exits
must be held until the peer collects the reply with `WaitIO()` or `GetMsg()`.
The fixture removes a middle reply, skips poisoned links on a removed
node and stops on a cycle. It submits two audio writes with only `CheckIO()`
between them and repeats the pair without polling. Each write leaves one
reply. The fixture checks for one log entry when a pending `ADCMD_ALLOCATE`
or `ADCMD_FREE` result prevents reuse, then polls and submits again.
It calls `m68k_msgport_destroy()` with active and idle bindings, checks the
diagnostic and both audio destinations, then uses a private queue until
a new program port is available. The menu lifecycle fixture checks that a
busy UserPort blocks disabling events and closing the window. Retrying
the close drops the port shadow. The port lifecycle fixture checks signal
ownership across refusal and successful deletion.
A release hook checks the quick flag and node type visible to a peer
between a quick console write and native `DoIO()`.
A peer calls `WaitIO()` after a child exit drain, a stopped `WaitIO()`
and a stopped timer `DoIO()`. Each case checks that the program receives
the native result without a second removal. If the child already polled
the result, its exit leaves fields the peer prepared alone.
On an original audio request, a peer receives the native error after a
stopped wait while the program fields stay unchanged.

`test-input-handlers` covers quick completion, collection with `WaitIO()`
and `GetMsg()`, and `CloseDevice()` with an uncollected error reply
followed by an unrelated message. A peer tries to poll and wait during
registration.
A pre-bound copy posts its own reply and installs a handler on the open.
An equal open inherits both. The last close collects the reply and removes
the handler. Automatic cleanup leaves the binding and
links of a possible input handler reply untouched, including a linked reply,
a reopened request with an old command and a reply already taken by a native
consumer. As before, a handler reply still queued on a 68k child's Process
port stays queued when the child returns to DOS. If DOS closes a
packet-backed stream during exit, its default packet wait can take that
reply for the DOS packet. The explicit `WaitIO()` case completes after the
cleanup poll budget.

`test-input-close-drain-race` models a drain during handler removal and
replaces a request during a close delay. The extracted `io_close_ready()` polls for an
existing mark, rechecks after handler removal and each delay, and leaves a
changed binding alone. Reuse of the same native address and program address
in the same slot can pass the check. A deferred close stays deferred until
the program retries `CloseDevice()` after completion and mark clearance
while the binding is still usable, or until context teardown. Audio close
defers if it needs a private queue and allocation fails.

The completion poll is bounded per request. Native Paula, abort,
synchronous I/O, close, input handler removal and program lock
reacquisition can outlast it. Synchronous audio `DoIO()` can block
when its existing port cannot wake the caller. Audio `WaitIO()` retains
its native waiting behavior. An eligible non-quick audio busy refusal writes
`IOERR_UNITBUSY` and posts no reply. The program must serialize
collection through `WaitIO()` and `GetMsg()`.

After the Process port's owner exits, a surviving task's `CloseDevice()`
returns without closing a request retained on that binding, even if the
task supplies a new reply port. The device stays open and the native
request stays allocated. The bridge also refuses submission, waiting,
polling and Exec-side abort on that binding. The device-vector abort
keeps its existing check. When the context is freed, its mapping table
is freed with it. The native request can remain with its reply
destination still set and any bridge-owned queue still allocated. That
destination is then a port behind the request, never the embedded Process
port. A handler reply on the Process port must move there with its type,
and one that is on no list must keep its links. A native sender can read a wakeup target before its port is
disarmed. Native child exit clears its registry slot and
releases its context reference. The last release can run cleanup.
A request a child leaves outstanding holds only that child's storage until
those slots are collected, released or resubmitted after completion, or
until context teardown; another task's in-flight request does not hold back
an exiting child's storage, and stuck I/O or a retained engine domain at
teardown keeps the program arena allocated. Audio
writeback matches the native binding and in-range program address.
The program must keep the original request allocation and buffers live
through completion. The fixture models replies and lock drops with
doubles and quarantines freed allocations.

`DEVICE_IOREQS_CLEANUP_ARGS` and `INPUT_CLOSE_DRAIN_RACE_ARGS` pass runner
options such as `--source-root PATH`. Both runners require the drain,
copy and command preparation helpers. The request cleanup runner also
requires the task-end and handler completion definitions in that tree.

`test-device-ioreqs-cleanup` also checks the clipboard change hook and post port,
trackdisk change interrupts and keyboard reset controls through `DoIO()`,
`SendIO()` and quick and non-quick `BeginIO()`. A recording device accepts
the open and records the data pointer without following it. The fixture
checks the program's memory, reply collection, close with an unread reply,
null `TD_REMOVE` and ordinary commands through the same entry points.
It reuses the trackdisk request for removal and ordinary I/O without
collecting the add reply, with both a program port and a null reply port.
`TD_MOTOR` shares its number with `CBD_POST` and must still reach trackdisk.

## Intuition window, screen and prop hooks

Run from the repository root

```sh
make -C developer/debug/test/m68kemu_host test-intuition-callbacks
make -C developer/debug/test/m68kemu_host test-intuition-callbacks-sanitize
```

`run_callbacks.py intuition` extracts the installed vectors in manual
then generated order. The ordinary target is part of `test`. The
sanitized target adds ASan and UBSan.

The runner extracts the window open path, native BOOPSI hook filter,
shape, decorator and screen notification vectors. The fixture checks
NULL shape and compositor controls, native superclass hooks and both
alternatives to hook-only notification.
Without the Intuition filters the window, class, shape,
notification and decorator doubles receive the program's pointers.

## Layer backfill and shape hooks

Run from the repository root

```sh
make -C developer/debug/test/m68kemu_host test-layers-callbacks
make -C developer/debug/test/m68kemu_host test-layers-callbacks-sanitize
```

`run_callbacks.py layers` extracts the installed vectors in manual
then generated order. The ordinary target is part of `test`. The
sanitized target adds ASan and UBSan.

The fixture checks the six constructors, both hook installers, clip
rectangles, shape changes and pixel collection. It checks both literal
backfill values on input and return, a native hook given back through its
handle, a released handle, default drawing for program hooks, one of them
at the address of an old shadow entry, and a shape
change without a callback. A `Layer_Info` in program memory starts with
a hook address in its `BlankHook`. The constructors must find one of the
two literal values there, and that of a native screen must stay as it is.
Without the layers overrides the doubles receive program hooks
and the generated pointer conversion also changes the value one.

## DOS shell exit and scan hooks and locale date input

Run from the repository root

```sh
make -C developer/debug/test/m68kemu_host test-dos-callbacks
make -C developer/debug/test/m68kemu_host test-dos-callbacks-sanitize
```

`run_callbacks.py dos` extracts the installed vectors in manual
then generated order. The ordinary target is part of `test`. The
sanitized target adds ASan and UBSan.

The shell double records an asynchronous command, a duplicate stream
and the task number reply across skipped and chained items. Scan and
date input must return zero without calling the native functions.
Without these filters the shell receives both exit tags and
the scan and parser doubles receive the program's hooks.

## Exec task entry points and AVL comparisons

Run from the repository root

```sh
make -C developer/debug/test/m68kemu_host test-exec-callbacks
make -C developer/debug/test/m68kemu_host test-exec-callbacks-sanitize
```

`run_callbacks.py exec` extracts the installed vectors in manual
then generated order. The ordinary target is part of `test`. The
sanitized target adds ASan and UBSan.

The fixture passes entry, final and prelaunch addresses through both
task creation calls. It checks the stack function, both neighbouring
key searches and the names at all ten AVL vectors.
Without the Exec overrides the task, stack and comparison
doubles receive program addresses. The lookup stub also occupies the
removal slot and its own slot is empty.

## Graphics and cybergraphics callbacks

Run from the repository root

```sh
make -C developer/debug/test/m68kemu_host test-graphics-callbacks
make -C developer/debug/test/m68kemu_host test-graphics-callbacks-sanitize
```

`run_callbacks.py graphics` extracts the installed vectors in manual
then generated order. The ordinary target is part of `test`. The
sanitized target adds ASan and UBSan.

The fixture checks the compositor hook, a following reply, the next
buffer boundary, NULL clears, both private rendering results and the
cybergraphics drawing hook.
Without these filters the video, driver, rendering, pixel and
drawing doubles receive program addresses.
