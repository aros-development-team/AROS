# m68kemu Internals

**Author:** Fabian Schmieder ([@metaneutrons](https://github.com/metaneutrons))

Deep technical reference for the m68kemu.library implementation. For an overview,
see [README.md](README.md). Every number below names the constant or table it
comes from; the source files are in `rom/m68kemu/`.

## Table of Contents

- [Memory Model](#memory-model)
- [CPU Integration](#cpu-integration)
- [Tasks and the Program Lock](#tasks-and-the-program-lock)
- [Semaphores, Ports and Messages](#semaphores-ports-and-messages)
- [Thunk System Details](#thunk-system-details)
- [Shadow Struct Engine](#shadow-struct-engine)
- [Shadow Struct Layouts](#shadow-struct-layouts)
- [68k Libraries and Relocations](#68k-libraries-and-relocations)
- [Device I/O Path](#device-io-path)
- [Custom Chip and CIA Emulation](#custom-chip-and-cia-emulation)
- [Thunk Generator Toolchain](#thunk-generator-toolchain)
- [Diagnostics](#diagnostics)
- [Test Infrastructure](#test-infrastructure)
- [Known Bugs and Limitations](#known-bugs-and-limitations)

## Memory Model

### Containment Buffer

`M68KEmu_CreateContext()` (`m68kemu_memory.c`) allocates a single 32 MB buffer
(`M68KEMU_MEM_SIZE`) with `AllocMem(MEMF_CLEAR | MEMF_31BIT)`. All m68k addresses
are byte offsets into this buffer:

```c
host_ptr = ctx->mem + m68k_addr;    // m68k → host (m68k_to_host)
m68k_addr = host_ptr - ctx->mem;    // host → m68k (host_to_m68k)
```

`m68k_to_host()` returns NULL for address 0 and for anything at or past
`mem_size`. `m68k_to_host_or_shadow()` resolves in three steps: a native BPTR
handle (see below), then the shadow registry, then containment.

### Bounds Checking of Guest Addresses

Guest addresses are 32-bit and arrive from program data, so every accessor in
`m68kemu_intern.h` checks the whole access before adding to the base pointer:

| Accessor | Behaviour |
|----------|-----------|
| `m68k_in_mem(ctx, addr, len)` | TRUE only if `addr != 0`, `addr < mem_size` and `len <= mem_size - addr`; used by the thunks before reading a structure of `len` bytes |
| `m68k_read16/32` | 0 when the 2 or 4 bytes do not fit inside `mem_size` |
| `m68k_write16/32` | dropped when they do not fit; while `ctx->low_guard` is set, writes below 0x400 are dropped and reported by `m68k_low_write_trap()`, except to 0x10, 0x28, 0x2C, 0x6C and 0x140–0x18F (the emulator's own cells) |
| `m68k_write32_raw` | the unguarded form, for the emulator's own writes to low memory |

The CPU side (`AROSMoira::read8/read16/write8/write16` in `m68kemu_moira.cpp`)
checks the same way and, under `low_guard`, drops program writes to addresses
below 8 and to 0x100–0x17F. The regression `test_memory_bounds` compiles these
functions verbatim (see [Test Infrastructure](#test-infrastructure)).

### Native BPTR Handles

A native BPTR or opaque native pointer is 64 bits wide and cannot travel through
a 32-bit register. `m68k_bptr_out()` hands the program an index instead:
`M68KEMU_HANDLE_BASE` (0x7F000000) + 4 × slot, from a table of
`M68KEMU_MAX_HANDLES` (1024) entries allocated on first use; the same native
value always maps to the same handle. `m68k_bptr_in()` translates back, and
treats values outside the handle range as m68k BPTRs into containment
(`MKBADDR(m68k_to_host(v << 2))`). The dispatcher applies the same rule to every
thunk result whose upper 32 bits are neither 0 nor all ones: a pointer into
containment becomes its m68k address, anything else a handle.

That test cannot tell a pointer from a number when native memory lies below
4 GB, as on raspi-aarch64, so a thunk whose native function returns a pointer
translates it itself with `m68k_native_out()`: a pointer into containment
becomes its m68k address, anything else a handle, at any address. The
generated thunks do so for every pointer the native function returns, except
a shadow copy, a BPTR and the functions of `returns_arg_pointer()`; the
hand-written ones for `RemHead`/`RemTail` of a native list, `AllocDosObject`
(except the `DOS_FIB`, `DOS_EXALLCONTROL` and `DOS_RDARGS` shadows),
`WaitPkt`, `CxBroker` and `CreateCxObj`.

### Address Map

The ranges below show the default 64 KB root stack. A larger requested root
stack lowers `stack_bottom` and the Fast region's end together.

```plain
0x000000 - 0x0003FF   Exception vectors (M68KEMU_VECTORS_SIZE)
  0x000004              AbsExecBase (restored every instruction if a program changes it)
  0x000028              LINEA vector (M68K_VEC_LINEA) → RTE_ADDR
  0x000064 - 0x000078   Level 1-6 autovectors → M68KEMU_IRQ_STUB
  0x000100              RTE instruction (RTE_ADDR)
  0x000108              Supervisor trampoline: ADDQ.L #8,SP; JMP (A5) (SV_TRAMP_ADDR)
  0x000140 - 0x00014F   Interrupt stub (M68KEMU_IRQ_STUB, 16 bytes):
  0x000140                movem.l d0-d7/a0-a6,-(sp)
  0x000144                NOP, the host picks the first call (M68KEMU_IRQ_FIRST)
  0x000146                jsr (a5) (M68KEMU_IRQ_CALL)
  0x000148                NOP, the host picks the next call (M68KEMU_IRQ_RETURN)
  0x00014A                movem.l (sp)+,d0-d7/a0-a6; rte (M68KEMU_IRQ_EXIT)
  0x000180              addq.l #4,2(sp); rte (M68KEMU_SKIP4_STUB)
  0x000188              A-line $A0FF, the "unhandled exception" marker (M68KEMU_FAULT_STUB)
0x000400 - 0x0103FF   Library base region (M68KEMU_LIBBASE_REGION, M68KEMU_LIBBASE_SIZE 64 KB)
                        Each library: num_vectors × 6 bytes (A-line + 2×NOP) below its base
0x010400 - 0x1FFFFF   Heap, "chip memory" region (M68KEMU_HEAP_BASE .. M68KEMU_CHIP_END)
0x200000 - 0x1FEFFFF  Heap, "expansion fast memory" region (M68KEMU_CHIP_END .. stack_bottom)
  0xF80000 - 0xFFFFFF   Kickstart ROM area, left out of the Fast region (M68KEMU_ROM_BASE/SIZE)
0x01FF0000 - 0x01FFFFFF Supervisor stack of the program (M68KEMU_STACK_SIZE 64 KB minimum, grows downward)
0x7F000000 + 4n       Native BPTR handles (M68KEMU_HANDLE_BASE)
0xFFDEAD00            Return address of the program (SENTINEL_ADDR), outside memory
0xFFDEAE00            Return address of a nested call (NEST_SENTINEL), outside memory
```

Exception vectors 2–47, except LINEA (10) and the level 3 autovector (27), point
at `M68KEMU_FAULT_STUB`. The ROM area holds a ROM header (`0x11144ef9`,
`0x00f80002`, `0x0000ffff`, exec's `lib_Version`/`lib_Revision`), the ROM size at
`M68KEMU_ROM_END - 20` and a copy of exec's `lib_IdString` at `ROM_BASE + 0x100`,
so programs that read the Kickstart version find one.

`M68KEmu_CreateContextWithStack()` reserves the requested root stack before
any HUNK or heap allocation. Sizes below `M68KEMU_STACK_SIZE` use that minimum;
other sizes round up to eight bytes, matching the heap's chunk alignment.
The size is checked before rounding and before native allocations. The stack
must leave the ROM and a terminal free chunk of at least
`M68KEMU_HEAP_MIN_SPLIT` bytes below it. `M68KEmu_CreateContext()` retains the
old minimum for callers without a request. The root task shadow publishes
these context bounds through `tc_SPLower` and `tc_SPUpper`.

`M68KEmu_Execute()` also allocates from the heap a 16 KB user stack (USP), an
8 KB interrupt stack (`irq_stack_top`), and, on first use by `M68KEmu_Call68k()`
without a 68k caller, a 32 KB callback stack (`cb_stack_top`).

### Heap Allocator

Two regions (`ctx->rgn[RGN_CHIP]`, `ctx->rgn[RGN_FAST]`), each with its own free
list and its own 68k `MemHeader` in the ExecBase `MemList` ("chip memory",
priority -10; "expansion fast memory", priority 0). The free lists are the
MemHeaders' chunk lists, so a program that walks `MemList` sees the real state;
`heap_publish()` updates `mh_First`/`mh_Free` after every operation.

- **Free block**: an Amiga `MemChunk` (`FB_NEXT` 0, `FB_SIZE` 4)
- **Allocated block**: 8-byte header (`M68KEMU_HEAP_HDR`) holding the size
- **Alignment**: `MEM_BLOCKSIZE` (8 bytes) for chunks and ordinary allocations
- **Strategy**: first fit; a block is split when the remainder is at least
  `M68KEMU_HEAP_MIN_SPLIT` (16) bytes, allocating from the end of the free block
- **Requirements**: `MEMF_CHIP` allocates from the Chip region only, `MEMF_FAST`
  from the Fast region only, anything else tries Fast first, then Chip;
  `MEMF_CLEAR` is honoured
- **Free**: `M68KEmu_HeapFree()` ignores addresses outside the heap or in the ROM
  area, blocks with a bad header, and blocks already on the free list (the
  program's `FreeMem()` takes any pointer); then address-ordered insertion with
  forward and backward coalescing
- **AvailMem**: `M68KEmu_HeapAvail()` handles `MEMF_CHIP`, `MEMF_FAST`,
  `MEMF_TOTAL` and `MEMF_LARGEST`
- **AllocAbs**: `M68KEmu_HeapAllocAbs()` carves an aligned block spanning a fixed
  address and its requested bytes, then returns that exact address
- **Allocate/Deallocate**: `thunk_exec_Allocate_m`/`thunk_exec_Deallocate_m`
  work on a `MemHeader` in the program's memory
- **Pools**: `CreatePool` returns a 12-byte header in containment
  (`requirements, 'POOL', first`); every `AllocPooled` block carries a 16-byte
  header (`POOL_HDR`) linking it into the pool, so `DeletePool` frees them all

### Limits

| Resource | Limit | Constant / location |
|----------|-------|---------------------|
| Containment memory | 32 MB | `M68KEMU_MEM_SIZE` |
| Root program stack | Requested size, 64 KB minimum | `M68KEMU_STACK_SIZE` |
| Chip RAM region | 0x010400–0x1FFFFF | `M68KEMU_CHIP_END` |
| Library bases | 64 | `M68KEMU_MAX_LIBS` |
| LVOs per library | 512 | `M68KEMU_MAX_LVO` |
| Shadow entries | 1024 | `M68KEMU_MAX_SHADOWS` |
| Native BPTR handles | 1024 | `M68KEMU_MAX_HANDLES` |
| Tasks in the fixed table | 32, further ones on `more_tasks` | `M68KEMU_MAX_TASKS` |
| Nested 68k calls per task | 8 | `M68KEMU_MAX_NEST` |
| Methods in flight per task | 16 | `M68KTaskState.msgstack` |
| Gadget map | 256 | `M68KEMU_MAX_GADGETS` |
| Menu/MenuItem map | 512 | `M68KEMU_MAX_MENUITEMS` |
| Live `CreateMenusA` results, including item chains | 32 | `M68KEMU_MAX_GTMENUS` |
| IORequests | 64 | `M68KEMU_MAX_IOREQS` |
| BOOPSI objects / classes / lists | 512 / 64 / 64 | `M68KEMU_MAX_BOBJS`, `M68KEMU_MAX_BCLASSES`, `M68KEMU_MAX_BLISTS` |
| Class libraries | 32 | `M68KEMU_MAX_CLIBS` |
| Classes written in 68k code | 1024 (32 blocks of 32, the first in the context) | `M68KEMU_CLASS_BLOCK`, `M68KEMU_CLASS_BLOCKS` |
| Registered 68k libraries | Grows on demand up to 65535 records | `ctx->m68klibs` |
| Public 68k semaphores | 16 | `ctx->pubsems` |
| Native processes started from seglists | 8 | `ctx->native_procs` |
| ReadArgs result blocks | 16 | `M68KEMU_MAX_RDARGS` |
| Pattern-match anchors / FIBs | 16 / 16 | `ctx->anchors`, `ctx->fibs` |
| File notifications | 64 | `ctx->notify` |
| Icons in 68k layout | 64 | `ctx->icons` |
| Grown windows | 32 | `M68KEMU_MAX_GROWN` |
| Tracked graphics pens | 256 | `M68KEMU_MAX_PENS` |
| Hunks per file | 100 | `M68KEmu_LoadHunksFromMemory()` |
| PC history / library call history | 512 / 2048 | `ctx->pc_ring`, `ctx->callring` |

## CPU Integration

### Moira Subclass

`AROSMoira` (`m68kemu_moira.cpp`) extends `moira::Moira` with:

- **Memory callbacks**: `read8/read16/write8/write16` intercept the CIA range,
  the custom chip range (`CUSTOM_BASE` $DFF000, `CUSTOM_MASK` $FFF000), the two
  sentinel addresses and out-of-bounds accesses; `write8/write16` also call
  `m68k_planar_touch()` while a program screen has bitplanes in containment
- **`read16OnReset` / `read16Dasm`**: plain bounds-checked reads
- **Exception dispatch**: `willExecute()` handles LINEA (thunk dispatch) and the
  other exceptions (below)
- After `DIVU.W` or `DIVS.W`, `executeInsn()` clears C and, if V is clear,
  sets Z for a zero quotient and takes N from bit 15 of the destination.
  `DIVS.W` of the most negative dividend by -1 becomes an overflow with
  the register as it was. X and every other result keep the core's
  values. `willExecute()` and `willInterrupt()` cancel the correction on
  exception or interrupt entry, including division by zero (vector 5).
- **`didChangeCACR`**: keeps only bits 31 and 15 of CACR, as a 68040 does
- **Halt handler**: `cpuDidHalt()` calls `m68k_program_stop(ctx, TRUE)`

The CPU model is `Model::M68LC040` for every CPU the emulator creates: Moira
executes no FPU instructions, so F-line instructions trap as on an LC040 and a
program's own FPU emulator can take them. With an engine that has the FPU
profile (The Optional Engine, below), the engine executes them instead and
only the instructions it declines trap. Once root CPU selection
is final, `M68KEmu_Execute()` sets `AttnFlags` once for the program.
The active FPU profile gives `M68K_ATTNFLAGS_040FPU` (0x007F, 68010 through
68040 plus `AFF_68881`, `AFF_68882` and `AFF_FPU40`). The interpreter and
BASE alone give `M68K_ATTNFLAGS_LC040` (0x000F).

### Run Loop

```plain
M68KEmu_Execute(ctx):
  1. Start the watchdog if M68KEMU_TRACE is set; m68k_ts_main() makes this task tasks[0]
  2. Construct AROSMoira on the stack, model M68LC040
  3. Write stack_top → vector 0, entry_point → vector 4; cpu.reset()
  4. Restore AbsExecBase at address 4; clear the interrupt mask in SR
  5. Allocate a 16 KB user stack and set USP
  6. Plant RTE at 0x100, the Supervisor trampoline at 0x108, LINEA vector → 0x100
  7. Push SENTINEL_ADDR as the program's return address
  8. A0 = argptr, D0 = argsize, A6 = m68k SysBase
  9. Plant the SKIP4 (0x180) and FAULT (0x188) stubs, point vectors 2–47
     (except 10) at the FAULT stub, then plant the interrupt stub (0x140) and
     point the level 1–6 autovectors (25–30) at it; allocate the 8 KB interrupt stack
  10. running = TRUE, low_guard = TRUE, m68k_gil_obtain(); attach engine if
      selected; set AttnFlags; if still running, bind the main Process with m68k_process_of()
      if its shadow exists and the running task is a Process, then use
      m68k_wbstartup_queue() to put wb_startup on pr_MsgPort (after all host
      setup DOS calls such as watchdog and chipset settings have finished)
  11. while (ctx->running):
        record PC in pc_ring[512]
        raise the vertical blank (level 3) when due and not Disable()d
        put AbsExecBase back if the program overwrote it
        stop with a message if PC is outside memory
        cpu.execute()
        every 65536 instructions (1024 with input handlers): m68k_gil_yield()
  12. exit_code = D0; m68k_chipset_irq_task_drop(); m68k_ts_drop();
      m68k_gil_release(); stop the watchdog
```

`setup_and_execute()` in `m68kemu_run.c` runs this either inline (`stackSize ==
0`) or in a child process created with `CreateNewProc(NP_Synchronous)`, named
"m68kemu", inheriting Input/Output, current directory, `PROGDIR:` (RunFile) and
the caller's CLI status. `stackSize` retains that launch-mode choice and is
also forwarded to context creation to reserve the root 68k stack before
loading code. The native process stack and the separately allocated user,
interrupt, callback and child stacks are unchanged.

### Other CPUs

- `M68KEmu_RunTask()` runs a process the program created on a CPU of its own
  (heap-allocated `AROSMoira`), returning to `NEST_SENTINEL`, yielding the
  program lock every 65536 instructions, until its code returns, `Exit()` is
  called or the program faults.
- `M68KEmu_Call68k()` calls 68k code from native code (hooks, BOOPSI
  dispatchers, the library-init tail of a 68k library). Each task keeps one CPU
  per nesting level (`nest_cpu[M68KEMU_MAX_NEST]`), made once; the code runs on a
  stack 256 bytes below the calling CPU's SP, or on the callback stack when there
  is no 68k caller, with D0–D7/A0–A6 from `regs[15]` and D0 as the result.
- `M68KEmu_StopCpu()` implements dos `Exit()`: a nested CPU finishes, the main
  CPU stops the program.

### The Optional Engine

`M68KEMU_CPU` can put an engine under the interpreter: a separate library that
implements the interface of `m68kemu_engine.h`, which `ENGINE.md` specifies.
`m68kemu_engine.c` names the library it looks for (`m68kjit.library`) and
has the selection, the engine's map of the program's memory and the end; the
slice is in `m68kemu_moira.cpp`. Without the variable none of it runs.

Only standalone aarch64, riscv64 and x86_64 builds install `ENVARC:M68KEMU_CPU`
containing `auto` alongside `m68kjit.library`. Setting `M68KEMU_CPU` to
`interpreter` selects the interpreter.

- **Selection** (`m68k_engine_select()`, called by `RunHunk` and `RunFile` before
  the loader, local variable first, then global): unset or empty is the
  interpreter and nothing else, the caller's `IoErr()` included; `interpreter`
  says so in a line; `jit` is the engine, or the call returns -1 with
  `ERROR_INVALID_RESIDENT_LIBRARY` and a line, before any 68k instruction;
  `auto` is the engine when the library opens and takes the program, the
  interpreter otherwise, with the reason in the line; anything else, or a value
  of 31 characters or more, is -1. The engine's domain is made with the
  MC68040 FPU profile when the engine offers it (`ENGINE.md`, section 2),
  otherwise with the base profile, and with the delivery of the enabled
  arithmetic FPU exceptions (interface 1.2) when the engine offers that
  too.
- **Every CPU stays an `AROSMoira`.** It keeps the registers the thunks use and
  takes every exception, interrupt and library call. With the engine it also has
  an engine CPU (`eng_cpu`), made by the task that holds the program lock. Child
  tasks (`M68KEmu_RunTask()`) and callbacks (`call68k()`) attach their engine
  CPU lazily on their first engine slice or FPU instruction rather than at
  entry. Ordinary integer callbacks and child startup can run on the
  interpreter while another task is blocked inside an engine MMIO write.
  A callback keeps a pointer to its suspended caller on the same task's stack
  only for the duration of `call68k()` (cleared on return or fault), and walks
  past intermediate callbacks whose FP state has yet to be set up. A same-task
  caller with no engine CPU has reset FP state. Its callback starts with a
  fresh engine CPU and a null frame, replacing any engine CPU in the reused
  slot. A callback without a same-task caller keeps any engine CPU in its
  slot and imports an all-zero register bank and controls.
  A failed optional create is retried once when an FPU instruction needs it.
- **The slice** (`AROSMoira::engSlice()`), tried by the three loops before
  `execute()`: only when nothing is pending in the core (`flags == 0`), no
  interrupt level is asserted or raised and not yet taken, SR is supervisor
  without trace and master bit, the PC is even, at or above 0x1000 and inside
  memory, and the task holds the program lock. D0-D7, A0-A7, SR and PC go to the
  engine, it runs with a budget of 1024 instructions, and they come back. The PC
  comes back through `read16()`, so a return to a sentinel ends the loop as
  without the engine.
- **What the engine does not execute is the interpreter's**: an A-line opcode
  (a library call, through `willExecute` with its frame and RTE), an instruction
  the engine declines, one that raises an exception, a fetch outside memory. So
  `Supervisor()`, ordinary RTE, MOVEC, the 68040 cache instructions, PFLUSH, PTEST and
  the interrupts are the code of this chapter, unchanged.
  The exception: with the FPU profile, a taken `FTRAPcc` (vector 7, format
  2 frame) or BSUN (vector 48, format 0 frame) that the engine reports is
  entered by `engFPUException()` before `engSlice()` prefetches from the
  stopped PC, without running the instruction again.
  With the 1.2 delivery so are vectors 49 to 54: format 3 after a move out
  (the PC after it, the address written), format 0 for an exception the
  engine held from an earlier instruction (this instruction, not run).
  Without it they stop the program. `engDeliverFPU()` builds the frame for
  all of them as the 68040 does. `engEnterHandler()` uses the existing
  `vectorSlot()` lookup described below. An unset vector goes to the
  fault stub, where eligible vectors can enter `tc_TrapCode`. An odd vector
  handler address stops the program.
- **The Line-F step** (`engFallback()`): when the interpreter's Line-F
  entry reaches the host, the engine's `fpu_step` can complete the
  instruction or report an enabled arithmetic exception. The host then
  takes the Line-F entry back.
  The engine also completes its software FPU operations at this
  boundary, including `FSCALE`, `FGETEXP`, `FGETMAN`, `FMOD` and `FREM`.
  The step also completes `FETOX`, `FETOXM1`, `FTENTOX`, `FLOGN`,
  `FLOG10` and `FLOGNP1` with the same FPCR controls as `run()`.
  The same holds for the trigonometric, inverse and hyperbolic
  instructions. `FSINCOS` stores cosine before sine when it writes
  results and takes its condition codes from sine.
  `FGETEXP` and `FGETMAN` return exact extended results without setting
  INEX2.
  `FMOD` and `FREM` update the FPSR quotient byte, clearing it for an
  invalid operation or NaN propagation, as described in `ENGINE.md`.
  `FSCALE`, `FMOD` and `FREM` leave nonzero single- and double-precision
  denormal results normalized in the register. A finite `FSCALE` factor
  leaves an infinite destination with a zero significand.
  A step that reports one of vectors 49 to 54 is delivered by
  `engDeliverFPU()` after that, through the existing handler lookup.
  For format 0 nothing ran, so
  `runGuestInstructions()` counts no instruction.
  The interpreter's RTE takes a format 3 frame as a format error; inside
  this fallback, in a domain made with the 1.2 delivery
  (`ctx->eng_caps`), `engRTEFormat3()` notices it, the entry is taken back
  in the same way and `engReturnFormat3()` returns from the 12-byte
  frame. A task handler first drops the vector longword with
  `addq.l #4,sp` so RTE sees the CPU frame at SP.
  The fallback uses the existing `vectorSlot()` and
  `pokeVectorSlot()` helpers to borrow and restore slot 11 for Line-F or
  slot 14 for the format error. The writer reaches slots at VBR 0 under
  the low-memory guard and retains the protection for the reset cells
  and library stubs described below. A refused borrow leaves the format
  error in place or stops the program after a Line-F step.
  A program whose supervisor stack overlaps its vector table is not
  supported: the temporary 8-byte frame can overwrite the Line-F or
  format error vector before the interpreter reads it.
  A held exception stays in the engine CPU of the task, so it survives
  slices, interrupts, the change between slice and step, and nested
  callbacks; a callback and a child start with none.
- **Memory**: the engine reads and writes the containment buffer itself except
  in the ranges of its map, where it calls `M68KEmu_EngineRead()` and
  `M68KEmu_EngineWrite()`, which call `read8/read16/write8/write16` of that CPU:
  the first page (writes), the CIA and custom chip pages (reads and writes) and
  the bitplanes of a mirrored screen (writes; `m68k_engine_map()` follows the
  range). When an instruction that stores into a range routed for both reads
  and writes (CIA and custom chips, including ignored custom writes, CIA-page
  backing writes, and partial transfers overlapping such a range) completes
  without aborting, the engine slice ends at that instruction's boundary; a
  trapping FPU move-out delivers its synchronous FPU exception first, and
  otherwise the outer loop calls `pollChipsetIRQ()` before the next
  instruction runs. Direct RAM writes, write-only host ranges (first page and
  bitplanes), and transfers wholly outside memory do not request this stop.
- **Changed code**: `m68k_engine_invalidate()` after the loaders have written, when
  a library base or a stub is written, at exec `CacheClearU`, `CacheClearE` and
  `CacheControl`, and at CINV and CPUSH. Stores into code that already ran,
  without one of those, take effect at the next block lookup in `m68kjit`.
  A store to a translated word makes the current instruction the last
  in its block. Lookup resumes at its continuation, so a change later
  in the block takes effect on the same pass.
  Each run also checks for changes since the last run as it enters each
  block for the first time (ENGINE.md, section 8).
- **Concurrent engine busy wait**: both `ops->run()` and `ops->fpu_step()` are
  bracketed by `engEnter()`/`engLeave()` (`ctx->eng_active`, `ctx->eng_caller`).
  When a host MMIO write drops `ctx->gil` (Paula audio I/O), another task may
  run integer instructions on the interpreter; before calling into the engine
  (`cpu_create`, `fpu_get_state`, `fpu_set_state`, `fpu_step`) or entering a
  `Forbid()`/`Disable()` scope, that task waits on `ctx->eng_waiters`
  (`m68k_eng_wait_idle()`, releasing the full lock depth around
  `Wait(SIGF_M68KEMU)`). `m68k_gil_obtain()` waits before restoring a saved
  `Forbid()`/`Disable()` scope for a live task other than `ctx->eng_caller`.
  `engLeave()` clears `eng_active`/`eng_caller`, drains `eng_retired`, flushes
  `eng_invalidate_pending`, moves `eng_waiters` onto the lock queue, and sets
  `ctx->eng_yield_needed` if it moved any. The main and process loops check it
  so the caller yields at its next boundary where it may yield. A callback,
  `Forbid()`, `Disable()`, an interrupt the task serves, or a nested hold of
  the lock can delay that boundary. The waiters then get the lock in arrival
  order behind any task already queued, and the caller queues behind all of
  them. `engLeave()` also wakes chipset waiters if an interrupt was held
  back. Each interrupt level
  in service records the task that serves it (`irq[level].owner`), so a
  handler that waits does not keep another task from yielding or from
  dropping the lock across audio I/O.
  Remote removal moves a stopped AddTask runner from the engine waiter list
  to the program lock queue so it can unwind while the engine is busy.
  Stopped waiters join the queue in removal order. The remover waits with its
  saved nesting suspended until the final restore. Host read and write return
  1 when they see the stop, including after a host wait releases the lock.
  The slice and FPU wrappers discard the backend result if the runner has stopped.
- **Failure**: an engine `run()` that fails or ends with a fault stops the
  program (`m68k_program_stop(ctx, TRUE)`) with a diagnostic. The enclosing run
  returns 20 for an engine fault. A failed `run()` has no backend exit detail.
- **The end**: each runner destroys its `AROSMoira` before dropping task state.
  If another engine call is active, the backend CPU goes onto `eng_retired`
  for destruction at `engLeave()`. `M68KEmu_DestroyContext()` destroys the engine's
  domain after the last CPU and before the memory is freed, then closes the
  library.
- **Lines**: with the variable set, one line says what runs the program; after
  a run on the engine one more gives the engine's counters and the number of
  instructions the interpreter ran. `m68k_engine_note()` records both as
  Information in `log.resource` through `m68k_log_info()`.

### Termination

- **Sentinel**: an RTS to `SENTINEL_ADDR` makes `read16()` return the STOP opcode
  (`M68K_OP_STOP` 0x4E72) and clear `ctx->running`; `NEST_SENTINEL` does the same
  for a nested CPU (`nested_done`)
- **Fault**: `m68k_program_stop(ctx, TRUE)` on HALT, on an unhandled exception,
  on a jump outside memory, or on `dos Exit()` with `fault = FALSE`; a faulted
  program takes its child processes with it (`ctx->faulted`)

### A-Line Dispatch (willExecute, LINEA)

1. The LINEA slot is `vectorSlot(10)`, where the core reads it. When dispatch is
   done it is borrowed for `RTE_ADDR`, or `SV_TRAMP_ADDR` after `Supervisor()`:
   the value there is saved and put back as soon as the core has jumped through
   the vector (`didJumpToVector()`). Nothing is written when the slot already
   holds that address. A slot on the stubs at 0x100–0x1BF is not borrowed, and
   a slot inside the supervisor stack is not supported
2. If PC0 is `M68KEMU_FAULT_STUB`: log "unhandled exception N at PC", dump
   registers and the last instructions when tracing, stop the program
3. Scan `ctx->libs[]` for the jump table containing PC; LVO = `lib->m68k_addr - pc`
4. `m68k_sync_windowptr()` copies the program's `pr_WindowPtr` to the native process
5. Search the manual table (`lib->thunks[]`), then the generated one
   (`lib->gen_thunks[]`); the first entry with that LVO and a non-NULL function wins
6. Pop the JSR return address, record `ts->cur_cpu`, call the thunk, record the
   call in `callring` when `M68KEMU_TRACE=end`
7. If `ts->sv_redirect` is set: `dispatchSupervisor()` (below) instead of returning
8. Translate a 64-bit result (containment pointer → address, else handle); for a
   generated thunk in `returns_arg_pointer()` (FGets, FilePart, PathPart, IDtoStr,
   NextPubScreen, BumpRevision) a pointer into containment becomes its address
9. If a manual thunk sets `ts->tail_pc`, push the return address and continue at
    `tail_pc` with `tail_d0/tail_a0/tail_a6` (68k library init, character hooks),
    leaving the result and condition codes to that 68k code
10. Otherwise `setThunkResult()` sets D0 for a manual or generated thunk and
    saves the flags of `TST.L D0` on this CPU. N is bit 31, Z means all 32 bits
    are zero, V and C are clear. If `ts->ccr_valid` is set, use the thunk's
    `ts->ccr_val` for NZVC instead and clear `ccr_valid`. X is unchanged in both cases
11. Set PC0/PC for the return through RTE. Moira sampled SR before `willExecute()`,
    so `didExecute()` replaces only NZVC in the stacked SR once the frame exists.
    RTE restores that SR and the return PC
12. Unimplemented LVO: pop the return address, D0 = 0, `m68k_log()` reports
    "`<lib>` function -N is not supported yet"

Both the interpreter and the JIT use this dispatch. The input callback CPU
uses `inputThunk()` for `Signal()` and the same result rule without a task state.
A disk library or a 68k replacement installed by `SetFunction()` returns its
own flags. A call to a displaced native entry still gets the native result flags.
An LVO without a thunk returns 0 by the same rule.

Outside the fault stub, jump tables and saved thunk entries, Moira stacks
the opcode PC in a format 0 frame and follows the program's vector 10 at
`(VBR & ~1) + 0x28`. A handler can add 2 to the PC at 2(SP) before RTE to
skip the word. For zero or the startup RTE address, the bridge borrows the
slot for `M68KEMU_FAULT_STUB` and restores it on entry. The stub reports
exception 10 at the opcode and stops the program. The separate input
callback CPU still rejects an unrecognized A-line instruction.

### Other Exceptions (willExecute, non-LINEA)

The vector is read where the core reads it, `vectorSlot()`: VBR with bit 0
clear, base 0 on a 68000 (programs may install their own table).

- In supervisor mode, a program using **68040 MMU MOVEC** reads back what it wrote
  to TC, ITT0/1, DTT0/1, MMUSR, URP and SRP. Enable and reserved bits read 0.
  CPU reset clears the registers. In user mode, MOVEC raises a privilege violation.
  The core runs its own MOVEC with the USP selector, and the wrapper restores USP
  and the prefetched extension if an exception or interrupt is taken instead.
- The emulator skips **MOVEC with an unsupported selector** if the program has no
  illegal instruction handler. A skipped read returns 0.
- **PFLUSH and PTEST** do nothing in supervisor mode. PTEST preserves MMUSR.
  In user mode, both raise a privilege violation.
- **LINEF**: `emulate040()` executes CINV and CPUSH as no-ops and MOVE16 as a
  16-byte copy (both the `(Ax)+,(Ay)+` and the absolute forms); other F-line
  instructions go to the program's handler, or to the fault stub. The fault
  stub is used even if an earlier emulated instruction left vector 11 pointing
  at the return stub
- For other exceptions, the bridge attempts to fill an unset vector slot
  with `M68KEMU_FAULT_STUB`. The task trap dispatch below can handle or report
  the exception at entry. Other unhandled exceptions report when the stub executes.

These stub writes (`pokeVectorSlot()`) are the emulator's own: they reach a
program's table below 0x400 while `ctx->low_guard` is set. They never touch 0–7
or the stubs at 0x100–0x1BF; such a write is dropped and reported by
`m68k_low_write_trap()`.

### The Task's Trap Code (tc_TrapCode)

When an exception reaches `M68KEMU_FAULT_STUB`, `didJumpToVector()` and the
engine's `engEnterHandler()` can enter the running task's `tc_TrapCode`.
The engine also resolves a zero vector to the stub. `m68k_task_shadow()`
finds the existing Task shadow without refreshing fields or allocating.
The handler runs in supervisor mode with the vector number pushed as a
longword above the CPU exception frame. Eligible vectors are 2 to 9, 11,
14 and 32 to 54. The core does not raise bus or address errors (2 and 3).
Vectors 49 to 54 are delivered by the engine with the 1.2 delivery capability.
Line-A (10) still dispatches thunks, and 25 to 30 are chipset autovectors.

The handler must be even, and both prefetch words must fit in program
memory outside the CIA and custom-chip pages. The bridge checks the
supervisor SP before stacking the frame. It checks room for the delivered
format (8 bytes for format 0, 12 for formats 2 and 3), the four-byte vector
and the saved stub's eight-byte Line-A frame. The full span must fit in
program memory outside the device pages and pass the program write guard. If the original SP is
inside the task's declared stack, including a child's own stack, this
span must stay at or above `tc_SPLower`. A program whose supervisor SP
was already outside the declared bounds can use a private stack,
subject to the same memory checks.

When an exception going to the stub has insufficient stack space, the
interpreter drops its frame writes and the engine skips its frame. The
bridge reports the fault directly for a live runner without stacking
another Line-A frame.
For eligible vectors other than Line-F, dispatch reports the recorded
exception and PC when there is no usable task handler, including the
default stub or a missing Task shadow. It reports with the CPU frame in
place and no vector longword pushed, before the fault stub executes.
A stopped AddTask runner can finish exception entry for an instruction already
in progress. The bridge suppresses its exception fault report and the CPU
loop leaves before executing the handler or fault stub.

While a temporary Line-F entry is pending for an engine step, the
bridge skips task-trap dispatch so it can unwind that entry. If the
bridge cannot borrow the vector slot after a completed step, the program
stops.
When the frame fits and leaves the vector slot intact, an unconsumed
Line-F with no task handler or the default task handler reports from
the stub with its original frame.
This path needs room for the original Line-F frame and the stub's
Line-A frame. Only entry to a task handler adds the vector longword.

An overlapping Line-F frame can overwrite a relocated vector slot
before the CPU reads it. If the slot becomes the faulting PC, the CPU
retries the instruction and the next Line-F skips the stack-room check
because the slot now holds a program vector.

Preflight reads the slot through `vectorSlot()`. If a relocated zero slot
overlaps reserved low memory, `pokeVectorSlot()` cannot restore the stub.
The interpreter can then jump to address 0 and bypass the task handler.

The root Process and Task or Process shadows allocated by the bridge
start with the fault stub in `tc_TrapCode`. ExecBase starts with the same
address in `TaskTrapCode`. `AddTask()` copies its current value if the program
leaves `tc_TrapCode` zero. A nonzero value is kept at creation and checked at
dispatch. A handler can chain to the saved default to reach
the fault report. The space reserved at entry covers an immediate chain.
A handler that uses stack of its own can still push the stub's Line-A
frame below the floor if it chains without restoring SP. Nested
callbacks use their calling task's shadow. Input callbacks have no task
state: an exception there fails the callback and enters no task handler.

A program starts in supervisor mode. If it switches to user mode, the
exception frame goes on the supervisor stack and the saved SR records
user mode.

### Supervisor() Support

`thunk_exec_Supervisor` stores the user function address in `ts->sv_redirect`.
After the thunk returns, `willExecute` calls `dispatchSupervisor(ret_addr)`:

1. Pushes a 68020-format frame (vector offset 0, return PC, SR = the caller's
   current SR) onto the stack; the program already runs in supervisor mode from
   reset, so an RTE into user mode would hand it the user stack pointer
2. Has the LINEA slot borrowed for `SV_TRAMP_ADDR` instead of `RTE_ADDR`
3. Sets PC0/PC to the user function, so Moira's own frame lands on the
   trampoline, which skips it (`ADDQ.L #8,SP`) and does `JMP (A5)`
4. The user function (typically `MOVE.W SR,D0; RTE`) returns through the
   manually pushed frame to the caller

`SuperState()` answers with the current stack pointer and `UserState()` does
nothing, for the same reason. `StackSwap()` exchanges SP with `stk_Pointer`.

### Exec Interrupts

`SetIntVector()` records one handler per Paula source and `AddIntServer()`
inserts a server, by priority, in the chain of its source
(`m68k_chipset_set_int_vector()`, `m68k_chipset_add_int_server()`); CIA
resource vectors hang off the PORTS and EXTER chains. `vbl_clock()` opens
`timer.device` (`UNIT_ECLOCK`) on first use and starts a 50 Hz grid at that
64-bit E clock reading. `m68k_vbl_due()` returns true on the first poll
at or after a boundary. A late poll advances to the last boundary crossed,
keeping the fractional E tick. `poll_vblank()` latches VERTB in INTREQ
once even if several periods elapsed. For an eligible VERTB server or
vector, `m68k_chipset_wait_us()` uses the same next boundary, rounding
the remaining E ticks up to microseconds.

The run loop advances the chipset clocks every 1024
instructions and checks the interrupt level before every instruction:
`m68k_chipset_poll_irq()` raises the IPL of the highest pending and
enabled level, except a level at or below one already in service
(`irq_active`). A poll that reports no level also clears the CPU's previous
sample. When the CPU takes the autovector, `didJumpToVector()` asks
`m68k_chipset_irq_vector()` where to go: a guest vector stays in control; at
the stub, a level already in service or with nothing pending returns through
the RTE at 0x100, and
a pending PORTS, COPER, VERTB or EXTER request with no handler is an empty
server chain, acknowledged before the same RTE. An unhandled SOFTINT also
gets acknowledged there. Other unhandled vector sources go to the FAULT
stub. Otherwise the stub runs. At IRQ_FIRST and
IRQ_RETURN `stepChipsetIRQ()` asks `m68k_chipset_irq_next()` for the next
call and loads D1 = the pending request mask, A0 = $DFF000, A1 = `is_Data`,
A5 = `is_Code`, A6 = SysBase before `jsr (a5)`. As in Exec, a server returning
with the Z flag clear ends its chain; a sole vector handler gets its request
already acknowledged, and a chain acknowledges its request at the end. The
stub jumps to IRQ_EXIT when no call is left or when another task owns the
level in service. A task parked in a native `Wait()`
runs the same chains on a nested CPU (`M68KEmu_ServiceWaitIRQs()`). ExecBase's
`VBlankFrequency` and `PowerSupplyFrequency` read 50.

A parked task takes an enabled audio request (AUD0 to AUD3, level 4) as
soon as it is pending, also when the program set the bit in `INTREQ` itself
and the library holds no audio allocation of its own (`paula_wait_pending()`
in `m68kemu_chipset.c`).

VERTB and SOFTINT initially read enabled in INTENAR. Only a successful
`AddIntServer()` or an INTENA write takes over the selected startup bit.
`SetIntVector()` alone leaves the enable unchanged. Clearing VERTB masks
delivery to the chain while INTREQ still latches frames. Removing the
last server masks the source unless a vector owns it or it is PORTS or EXTER.
A startup bit the program had left set then reads enabled in INTENAR again,
as on an Amiga, where the system's own servers keep the chain enabled.
`Cause()` calls the software interrupt synchronously, independent of the
SOFTINT enable and request. It neither sets nor clears INTREQ.

If a task ends in a handler, its active shared request is acknowledged and
the rest of its chain is skipped. Other pending requests can still be served,
including CIA sources. A nested call drops only levels it took and still owns.

No interrupt service starts while another task's engine call is out (see
the engine section): `m68k_chipset_poll_irq()` and `m68k_chipset_wait_irq()`
report nothing and leave the request pending, a server chain that gave up
the lock waits before it takes its next server, and `Cause()` and the
QBlit/QBSBlit callbacks wait before they start. `engLeave()` wakes the tasks
that wait on the chipset, so a request held back is taken at once.

## Tasks and the Program Lock

A program is no longer one task: it may `CreateNewProc()` processes of its own,
and native code may call back into it (hooks, dispatchers). Every task that runs
the program's code has a `struct M68KTaskState` (`m68kemu_intern.h`,
`m68kemu_tasks.c`):

| Field | Purpose |
|-------|---------|
| `task` | the native task; NULL marks a free slot |
| `cur_cpu`, `nest_cpu[8]`, `nest_depth` | the CPU whose library call is running, and the CPUs for nested calls into 68k code |
| `msgstack[16]`, `msgdepth` | BOOPSI methods passed to 68k dispatchers, so a superclass call gets the native method back |
| `tail_pc`, `tail_d0/a0/a6` | 68k code to run after a thunk, as if the caller had called it |
| `ccr_valid`, `ccr_val` | condition codes set by a thunk |
| `sv_redirect` | pending `Supervisor()` user function |
| `forbid`, `disable` | the task's Forbid()/Disable() nesting while it does not hold the lock |
| `cia_port`, `cia_req`, `delay_req` | native timers for chipset deadlines and Delay waits |
| `running` | cleared by remote AddTask removal. The main CPU uses `ctx->running`. |
| `exec_task` | identifies the task state of an AddTask runner |
| `stash[16]`, `nstash` | tag data translated for a BOOPSI object not made yet |

Normal runner return and self-removal use nested CPU flags.

`m68k_ts_drop()` drains
eligible device requests before freeing the task's nested CPUs, timer requests
and stash (see [Device I/O Path](#device-io-path)).
It also releases any chipset interrupt levels the task still owns.
Idle task timer requests have a zero message node type after setup or reply collection.

`m68k_ts()` returns the calling task's state, creating it on first use. Setup
uses `tasks[0]` while `emu_task` is NULL and `main_task_reused` is clear. The
first task takes over that slot. Other tasks use a free slot from index 1,
or an `AllocMem()`ed state on
`more_tasks`, or `ctx->orphan` when even that fails.
When a [process creation call](#processes-of-the-program) records reuse,
it clears `emu_task` and sets `main_task_reused`, keeping slot 0 reserved.
Engine and nested callback checks use `ctx->running` only for a non-NULL
`emu_task` match. Other states use their own `running`, including the orphan.

The reply port belongs to the native task in that state and uses the
Exec-reserved `SIGB_M68KEMU`. Guest semaphore handovers use the same bit and
check the queued request for the grant. Native Exec semaphores use
`SIGB_SINGLE` independently.

### The Program Lock

The emulator's state (memory, shadow registry, maps) is shared, so a CPU runs
68k code only while its task holds `ctx->gil`. Its FIFO wait queue uses
`SIGF_M68KEMU`. Each waiter checks its own grant after a wake because chipset
timers and guest semaphore handovers share the bit. Guest `Signal`, `SetSignal`
and `Wait` mask the bit at the thunk boundary.

Chipset waits register under the GIL before releasing it for native `Wait()`.
An arming change or the release of an abandoned interrupt level detaches and
signals those waiters once. After taking the GIL again they serve any due IRQ
and recompute the deadline. The native wait mask includes the private bit even
when there is no timer deadline.

- `m68k_gil_obtain()` takes the lock and moves the task's saved Forbid()/Disable()
  nesting into `ctx->forbid/disable`; `m68k_gil_release()` saves it back. Exec
  keeps a task's own nesting while it waits; the program's nesting travels with
  the task that owns it, so the other tasks are not forbidden by it. If a task
  other than `ctx->eng_caller` has saved `Forbid()`/`Disable()` nesting while
  an engine call is out on a host MMIO wait, `m68k_gil_obtain()` waits on
  `ctx->eng_waiters` (releasing only the raw lock so `ts->forbid/disable` stay
  intact and `ctx->forbid/disable` stay zero) before restoring them.
- `m68k_gil_yield()` releases and re-obtains the lock between instructions
  (every 65536, or every 1024 while an input handler is installed) when
  another task is queued and the program
  has not called Forbid() or Disable().
- `m68k_gil_try_hold()` takes a free lock for a native task outside the
  program (the input.device task running a 68k input handler): the lock
  alone, as `m68k_gil_hold()`, without nesting, `ThisTask` or a wait. It is
  given back with `m68k_gil_unhold()`. On failure the queue guard protects
  the owner while the bridge reads its Intuition wait and native stack bounds.
  When a bid is possible, `m68k_gil_hold_until()` waits in the FIFO queue
  for a handoff, withdrawing on timeout or on seeing the owner wait for
  input. A separate timer wakes the bidder to recheck the owner under
  the guard without changing the bid's place or deadline. A
  grant that races the timeout is handed on to the next waiter.
- Calls that wait release the lock around the native call: `Wait`, `WaitPort` on
  a native port, `Delay`, `DoIO`, `WaitIO`, `ObtainSemaphore` on a native
  semaphore, and the 68k semaphore and port waits.
  A serviced timer request releases the lock for each sleep. The completed
  reply of any request is collected under the lock.
  `RemTask` of another AddTask runner releases the lock while waiting for
  teardown or detachment.
- `Forbid`/`Permit` count `ctx->forbid`; `Disable`/`Enable` count both
  `ctx->forbid` and `ctx->disable`. `Disable()` also suspends the vertical blank.
  Native interrupts are never turned off for the program.
- `IDNestCnt` and `TDNestCnt` in the program's ExecBase follow these counts
  (`m68k_nest_counts()`): -1 with no nesting, `Disable()` and `Forbid()` shown
  apart. The four calls write them, and `m68k_gil_obtain()` writes them for the
  task that takes the lock.
- `ThisTask` follows the task that runs guest code. A handoff publishes its
  existing shadow without refreshing the Task fields. A task whose shadow
  is still missing gets zero until its shadow is created. The same task
  can release and reacquire the lock without rewriting `ThisTask`.

### Processes of the Program

Before the first instruction, the native process running the program takes
over the main Process published in `SysBase->ThisTask`. Its `pr_MsgPort` is
registered against the running process's native port, so a direct read of
`ThisTask` gives the program a port it can use without calling `FindTask()`.

`m68k_dos_CreateNewProc` (`m68kemu_tasks.c`) reads the tag list from the
program's memory (up to 12 tags are passed on):

- `NP_Entry`: 68k code. A native process (stack 65536, `child_entry`) obtains the
  lock, gives itself an m68k Process stand-in (`m68k_process_of`) and runs the
  entry on its own CPU with `M68KEmu_RunTask()`, on a 68k stack from the heap
  (`NP_StackSize` rounded up to 16, at least 16384). `NP_ExitCode`/`NP_ExitData`
  run as 68k code afterwards unless the program faulted.
  The child gives up its chipset dispatches before its exit code runs.
- `NP_Seglist`: a seglist the program got from `LoadSeg()`. If
  `GetSegListInfo(GSLI_68KHUNK)` says it is a hunk file, `M68KEmu_LoadHunks()`
  copies it into this program's memory and it runs as above. The copy is given
  back at once when the child cannot be started, and inside the call when the
  child is cancelled (below). Otherwise the child owns it when the first active
  `NP_FreeSeglist` is TRUE, the one dos goes by (`FindTagItem`), and
  `CreateNewProc` defaults to TRUE: `child_entry` gives it back after the entry
  and the exit code, still holding the program lock, before its stack. With
  `NP_FreeSeglist` FALSE, and always for `CreateProc`, the copy stays in the
  program's memory until the arena is freed, since the program may have
  published addresses inside it (an interrupt server, a timer vector, a
  semaphore). The native seglist itself is not unloaded on this path.
  If the child itself leaves a device request outstanding at exit (a drain
  that timed out, a binding retained on its Process port, or a queued
  submission task exit leaves in place, such as one on a private queue, on
  a `PA_IGNORE` or peer-signaling port, on an input handler request, or
  already marked `waiting` or `draining`), its owned copy, owned seglist
  record and stack are held on `ctx->held_children` until those slots are
  collected, released or resubmitted after completion, or until context
  teardown. Requests kept in flight by other tasks do not hold back an
  exiting child's storage.
  Otherwise it is a native program (Directory Opus starting the WBStartup programs): it is started
  natively with `NP_Seglist`, a stack of at least 65536, `NP_ExitCode =
  m68k_native_proc_exit`, and recorded in `ctx->native_procs[8]`.
- `NP_Name` is copied; `NP_Input/Output/Error/CurrentDir/HomeDir` are translated
  with `m68k_bptr_in()`; `NP_Priority`, `NP_Close*`, `NP_Cli` and
  `NP_FreeSeglist` pass through (every `NP_FreeSeglist`, in its order; only the
  first active one decides who owns a copied 68k seglist).

The parent counts the child in `ctx->num_children` before it runs and takes a
hold on the context (below). `Cli()` decodes the caller's guest `pr_CLI` BPTR
to the byte address of its CLI structure. `FindTask()` returns one m68k
Process stand-in per native task, re-synced
on every call, with `pr_MsgPort` registered as a shadow of the native port and a
68k CLI structure when the task has one. For a task still registered by `AddTask()`
it returns the program's own `Task`, which is not re-synced.

The library's `CreateProc` and `CreateNewProc` calls confirm reuse when the
new process takes the first task's native address and slot 0 is empty.
This covers wrappers that call these entries, 68k entry code, and 68k or
native seglists. A shell from `System` or `Execute`, a task added natively,
or a process created outside these calls can still be mistaken for the
first task if it takes the address.

When `m68k_process_forget` records reuse, the first Process and its port
remain available by saved 68k address while their registry entries remain.
`FindTask()`, `ThisTask` and `CurrentDir()` use the new child's shadow when
it is published. Native port lookup can still select a separate port shadow
ahead of the child's embedded port.

An inline `RunHunk` caller that stays alive keeps its task and port bindings.
On reuse of a later child's native address, its Process and port entries are
forgotten. The ended one's structure
stays in the program's memory. `GetArgStr` and `SetArgStr` act on the m68k
Process of the task that calls them. A child's argument field starts NULL:
`NP_Arguments` is not passed on.

When no m68k Process can be made for a new 68k child (no room in the program's
memory or in the registry), `CreateNewProc` returns 0 although its native
process exists already. `create_proc` then cancels the child while it still
waits for the lock: its entry and its exit code are cleared, and `child_entry`
runs nothing of the program for it, makes no m68k Process for it, and gives
back its stack, its count in `ctx->num_children` and its hold on the context.
A 68k seglist copied for it is given back inside the call, before
`CreateNewProc` returns.
Publishing a fresh Process and its port needs two free registry rows and
space for the Process in the program's heap. If a native-seglist launch
reuses the first task's address without that room, the launch goes ahead.
The call keeps the first task identity and returns the first Process if
one exists (`CreateProc` returns its port), or zero if projection fails.

`AddTask()` starts a 68k `Task` in a native runner process (`exec_task_entry`)
sharing the program lock, counted in `ctx->num_children` with a hold on the
context. `AddTask()` leaves `tc_TrapData` and any nonzero `tc_TrapCode` untouched,
fills a zero `tc_TrapCode` from the current 68k ExecBase, copies its current
`TaskTrapAlloc`, and clears `tc_TrapAble`. The 68k `Task` is then registered as the runner's
shadow (`exec_task` flag set) until the runner leaves or is detached.
On ordinary exit, after dropping the CPU, task state and shadow, the runner collects
blocks from `tc_MemEntry` that match live program heap records by exact
address and requested size. A structurally invalid list or a chain with
more than 64 MemLists frees nothing. A MemList with more than 256 entries
or without an exact allocation is skipped, as are individual entries
without an exact record. At most 512 spans are collected. A growing
snapshot can stop early if allocation fails. Direct frees through the
published MemHeader can leave stale records. The record establishes
allocation identity and size only.

An accepted `RemTask(other)` marks the program's registered AddTask runner
stopped under the program lock and signals it with `SIGF_M68KEMU`. A runner awaiting its
first turn skips its entry. A live runner without an allocated task state
can still run with the CPU loop's fallback state. A stopped runner executes
no further 68k instructions, including inside a callback. Native frames
unwind before the CPU and task state are dropped. A stopped runner skips
an unstarted `finalPC`.
A callback retaining a nested lock hold across a native wait can keep a peer
from starting removal.

The private signal wakes the bridge wait after a full lock release and
scheduling of the target. This covers `Wait()`, timer-backed `Delay()`, and
`WaitPort()` on a program port or a native port with `mp_Flags == PA_SIGNAL`
signalling the target. A stopped timer-backed Delay reaps its timer request.
A serviced timer request also wakes, then resumes the device's native stop
and collection path.
An AddTask runner with its own task state normally uses its `UNIT_MICROHZ`
timer even without a chipset deadline and checks for removal between fallback
ticks. On the orphan task state, Delay can take the older native route and
wait its full duration. A stopped runner leaves a sliced `WaitSelect()` on
an internal timeout instead of retrying.
The program lock queue grants the stopped runner the lock so it can unwind.
An engine waiter moves to the lock queue for that grant. Paula detaches a
waiter at wakeup or the stopped runner unlinks it. The blitter ownership
waiter unlinks its pending request. A 68k semaphore waiter withdraws its
request or returns an unreported grant. Polling `WaitIO()` aborts when
eligible and collects the request before teardown.

The remover drops the lock while waiting for cleanup and normally returns
after the runner publishes completion. Teardown normally drops the task
state, removes the shadow and frees validated allocations under the lock.
The runner publishes completion before releasing its context hold and
exiting the native process. Peers pin the same record until completion or
detachment, even if the Task address is reused.
A remover abandons the wait if it is itself removed or
the program faults. Its target stays marked to exit when it can unwind.
As with other bridge waits, restoring the remover's saved Forbid or Disable
nesting can wait for an active engine call even after detachment.

An ended address or an address outside the program's AddTask registry
keeps the existing unsupported-target log and returns. The bridge logs a
refusal and leaves the target's state unchanged if the caller lacks task
state or sole program-lock ownership at depth one, is in a callback or
interrupt, or has raised IPL. The remover counts 50 one-tick native delays
from samples taken under the program lock. It resets the count on samples
before CPU entry, after CPU exit, in a known bridge wait or on the lock queue.
A full plain release marks a native call as countable even after the runner
retook the lock following an earlier call. A full bridge-wait release marks
the wait as exempt. On timeout the bridge logs the native wait and
detaches the runner. A call returning at the last
sample can still be reported before the runner registers for the lock.
Native device I/O, native semaphore acquisition and native `WaitPort()`
outside the bridge's signal path can ignore the private signal.

At either this bound or the polling `WaitIO()` bound, the bridge removes
the shadow and clears the runner's Task address under the lock. `RemTask()`
returns and the program can call `AddTask()` at that address again. The old
runner stays stopped. Its record on `ctx->detached` keeps the stop flag
available by native Task even on the orphan state. The runner keeps its
task state, child count and context hold until it unwinds, possibly
indefinitely. Late teardown never reads or frees through `tc_MemEntry`.
Even saved addresses and sizes could match replacement allocations.
Those blocks remain allocated until the program frees them or the arena
is released. Keep any stack still used by exception entry and any native
I/O buffers live until their users finish.

The main task can return while an AddTask runner keeps the context alive.
When the main task's native process exits, its Task and Process port
mappings can still point to that process. The same applies to a DOS child
that outlives the main task. A native port that still signals an ended
task can retain its native Task pointer. This also applies to the program's
other tasks.
A task that ends can leave a semaphore held, including grants already
obtained in an unfinished `ObtainSemaphoreList()`. The program must release
its semaphores before ending the task. An interrupted blitter drain can leave
queued blit nodes and skip the current node's remaining callbacks.
A native audio allocation can complete without a Paula attachment. An audio
close can defer while Paula still holds the request and leave the attachment
in place. A Paula stop already reclaiming native I/O can continue to issue
native reclaims and `CMD_FLUSH` as it unwinds.

A program fault wakes tasks registered in the bridge's `Wait()` and
`WaitPort()` loops, which exit when they see the fault. A normal stop of
the main task leaves those waits registered and lets its runners
continue. A running engine slice stops when its host memory callback
returns to it after seeing the fault.

### Context Lifetime

`ctx->alive` counts the users of a context: the caller of `RunHunk`/`RunFile`
(taken by `M68KEmu_CreateContext()`), each process of the program and each native
program it started. `m68k_context_hold()` increments it and the library's
`lib_OpenCnt`; `m68k_context_release()` decrements, and the last release calls
`M68KEmu_DestroyContext()`, which drains and closes eligible device requests
before it closes the VBL timer. It frees all CPUs and task
states, frees the system requesters the program left open (`FreeSysRequest`,
then their converted texts), frees the ASL requesters it left allocated
(`m68k_asl_cleanup()`), ends file notifications, frees FIBs, pattern-match
anchors (`MatchEnd`), releases still-held graphics pens on open screens
(`m68k_pens_cleanup()` under `LockIBase(0)`), frees handles, BOOPSI state, the `gfx_owned` list, native
RastPort twins. It frees the memory buffer if neither the engine nor a
device request still holds the arena. The library stays open while any of them
runs, so a child process can still execute the library's code after `RunHunk`
has returned.

## Semaphores, Ports and Messages

### 68k Semaphores

A `SignalSemaphore` the program initialises lives in its memory in 68k layout
(`ss_NestCount` 14, `ss_WaitQueue` 16, `ss_Owner` 40, `ss_QueueCount` 44) and is
operated on there by `m68k_sem_init/obtain/release/list()` in `m68kemu_tasks.c`,
under the program lock, so the fields change as if in Forbid(). `sem_native()`
decides: an address that is inside containment and not a shadow is a 68k
semaphore; anything else (a shadow or a handle) is a native semaphore and is
used natively, with the lock released while waiting.

- `ObtainSemaphore`/`ObtainSemaphoreShared`: taken at once when free, owned by
  the caller, or shared with no owner and no queue; otherwise a 12-byte
  `SemaphoreRequest` (`sr_Waiter` = the caller's 68k Task or Process, bit 0 set for a
  shared request) is queued and the task waits on `SIGF_M68KEMU` with the lock
  released until the request is granted. `AttemptSemaphore` and
  `AttemptSemaphoreShared` return FALSE instead.
  A removed AddTask runner unlinks its pending request or releases a grant
  that arrived before it could return to 68k code.
- `ReleaseSemaphore`: when the nest count reaches 0, `sem_handover()` grants the
  head of the queue (one exclusive request, or every shared request in a row)
  and signals those tasks.
- `ObtainSemaphoreList`/`ReleaseSemaphoreList` walk the program's list (guard 1024).
- `AddSemaphore`/`RemSemaphore` keep up to 16 public 68k semaphores
  (`ctx->pubsems`) for `FindSemaphore`, which looks there by `ln_Name` first and
  then returns a native `FindSemaphore()` result as a handle.

### Ports and Messages

A message the program makes lives in its memory in 68k layout. `m68k_deliver()`
(`PutMsg`, `ReplyMsg`) distinguishes two kinds of port:

- a **native port** (a shadow: `CreateMsgPort`, a window's `UserPort`, a process's
  `pr_MsgPort`): the message travels in a small native carrier
  (`struct M68KCarrier`, `ln_Name` "m68kemu carrier") holding the m68k address and
  type; `m68k_msg_from_native()` unwraps it in `GetMsg`
- a **port in the program's memory** (`m68k_port_is_68k()`: inside containment,
  no shadow): the message is queued on `mp_MsgList` as exec queues it and the
  port's task (found through the shadow of `mp_SigTask`) is signalled when
  `mp_Flags` says `PA_SIGNAL`; `WaitPort` waits on `1 << mp_SigBit` with the lock
  released

A port the program built itself and passes to a native call (a reply port for
`OpenDevice`, a commodities `CX_SEND` object) gets a native twin on the same task
and signal bit (`m68k_port_twin()`), registered as its shadow under tag 19
(`SHADOW_PORT_TWIN`). When `M68KEmu_HeapFree()` frees the guest block holding
such a port, `m68k_port_twins_freed()` drops its shadow entry and atomically
disarms the old native port (`PA_IGNORE`, `mp_SigTask = NULL`) so a later port
at that address gets a fresh twin for the new task while any in-flight reply
still lands safely without signalling the old task; unpinned retired twins stay
on `ctx->retired_twins` until `M68KEmu_DestroyContext()` frees those no longer
named by an open `IORequest`, while twins adopted by untracked native holders
(`Window->UserPort`, commodities objects, `WBStartup`, `SendPkt`) stay pinned.
For a broker or sender, the bridge pins a twin only when native creation
succeeds. A failed call leaves any existing pin in place.
A sender with a NULL destination needs no native port.
A binding retained on a departed Process port refuses submission.
An open device request picks up the new twin the next time it is submitted
(see Device I/O Path). `ctx->num_port_twins` counts the twin entries, so
`M68KEmu_HeapFree()` walks `shadow_map[]` for them only when there are some.
Each walk recounts them, so a twin a plain `shadow_remove()` dropped leaves
the count too high until then, never too low.

A `WBStartup`
message sent to a native program the program started is rebuilt natively with
its lock, segment and up to 64 `WBArg`s (`deliver_wbstartup()`), and the reply
comes back as the program's own message.

For a 68k program started from Workbench, `RunHunk()` takes the `WBStartup`
message from the caller. The emulator queues it on the running process's
native port after binding the main Process shadow. `WaitPort()` on the port
from `SysBase->ThisTask` sees the pending message, `GetMsg()` projects it in
68k layout, and `ReplyMsg()` returns the original message to Workbench.

The exec list functions (`Insert`, `AddHead`, `AddTail`, `Remove`, `RemHead`,
`RemTail`, `Enqueue`, `FindName`) operate on 32-bit big-endian links in the
program's memory, unless the list is a shadow of a native list, which is left to
exec. `GetMsg` on a native port also recognises replied I/O requests
(`m68k_ioreq_of`), file notifications (`NotifyMessage`) and IntuiMessages.

## Thunk System Details

### Calling Convention

A thunk has the signature `IPTR thunk(struct M68KEmuContext *ctx, void *cpu)` and
is registered as `struct M68KThunkEntry { ULONG lvo; thunk }` (`m68kemu_thunks.h`).
Register access macros:

| Macro | Purpose |
|-------|---------|
| `THUNK_D(n)` | Read data register Dn as ULONG |
| `THUNK_A(n)` | Read address register An as ULONG (raw m68k address) |
| `THUNK_PTR(n)` | Read An and translate via `m68k_to_host_or_shadow` |
| `THUNK_DPTR(n)` | Read Dn and translate via `m68k_to_host_or_shadow` |
| `THUNK_SET_D(n, v)` | Write data register Dn |
| `THUNK_SET_A(n, v)` | Write address register An |

The return value is placed in D0 by the dispatcher, after the handle/address
translation described under [A-Line Dispatch](#a-line-dispatch-willexecute-linea).
`M68KEmu_GetSR/SetSR/SetPC` exist for the few thunks that need them.

### Library Registration

`exec.library` (lib_id 0) and `dos.library` (lib_id 1) are set up before the
program starts, with `M68KEMU_MAX_LVO` vectors each. Every other base is made on
the program's first `OpenLibrary()` by `M68KEmu_OpenLibrary()`
(`m68kemu_thunks.c`), in this order:

1. an existing base of that name (`M68KEmu_FindLibBase`)
2. `workbench.library`, `rexxsyslib.library` and the six math libraries: manual
   tables only
3. one of the 17 generated libraries (`m68kemu_all_gen_libs[]`), paired with its
   manual table where one exists (intuition, graphics, gadtools, diskfont,
   utility, icon, locale, layers, commodities, iffparse, asl)
4. a native BOOPSI class library (`.class`, `.gadget`, `.image`;
   `m68k_open_class_library`)
5. a 68k library already loaded from disk (re-opened through its own Open vector)
6. a 68k library loaded from disk (`M68KEmu_LoadM68KLibrary`)

`M68KEmu_SetupLibBase()` sizes the jump table from the highest LVO in both tables
(`m68k_lib_vectors()`: `max/6 + 4`, capped at `M68KEMU_MAX_LVO`), fills every slot
with `A-line, NOP, NOP`, reports the native library's `lib_Version`/`lib_Revision`,
and gives `graphics.library`, `intuition.library` and `dos.library` their full
m68k base layout synced from the native base (`GfxBase`, `IntuitionBase`,
`DosLibrary`), since programs read `ActiView`, `DefaultFont`, `FirstScreen` and
`dl_Root` from them. For `graphics.library`, `m68k_publish_gfxbase()` opens
`GfxBase->DefaultFont` via `OpenFont()` under `Forbid()`/`Permit()`, creates a
68k `TextFont` shadow for it, and holds that reference until
`M68KEmu_DestroyContext()` releases it via `m68k_gfxbase_cleanup()`.
`m68k_publish_base()` names the base and links it into the ExecBase
`LibList`, `DeviceList` or `ResourceList`. Devices get a base with 16 vectors at
`OpenDevice()`, class libraries one with 24, the BOOPSI pseudo-library one with 8.
The base of a device or of a CIA resource is built by
`M68KEmu_SetupDeviceOrResource()`, which never opens the name as a library:
a device is not on `LibList`, and the search would load a file of that name
found next to the program. Both CIA resources read version 0 and revision 0.
Each successful open copies `lib_Version` and `lib_Revision` from the native
`io_Device` to the new or reused 68k base when both exist. If no 68k base can
be set up, the open can still succeed with the program's `io_Device` zero.

### Guest library patches

The Exec `SetFunction` thunk (LVO -420) installs a `JMP abs.l` at a
valid negative vector offset in the supplied guest base. A 68k library
returns the address from its previous jump instruction. The first patch
of a projected vector returns a callable A-line entry in a per-library
table of original thunks. The dispatcher uses that entry to reach the
same original thunk even after subsequent patches of the vector.

The patch and the guest checksum update run under `Forbid()`. As in
`SumLibrary()`, a library with `LIBF_SUMUSED` and no `LIBF_SUMMING`
gets a new `lib_Sum` and has `LIBF_CHANGED` cleared. The engine
invalidates the modified guest code ranges.

68k calls through the guest base use the patched vector. Calls from native
code into the native library are not redirected. The guest decides when
to restore its patch and must do so before freeing the replacement code.
The guest base and the original thunk entries are released with the emulation
context.

### Manual Thunk Priority

When both tables hold the same LVO, the manual thunk wins: `willExecute` searches
`lib->thunks[]` before `lib->gen_thunks[]`. Within a table the first matching
entry wins (dos registers LVO -198 twice; the first entry, `thunk_dos_Delay_m`,
is used).

### Manual Thunk Tables

Counts exclude the `{ 0, NULL }` terminators, which the dispatcher skips.

| Table | Library | Entries | File |
|-------|---------|---------|------|
| `m68kemu_thunks_exec` | exec.library | 96 | `m68kemu_thunks.c` |
| `m68kemu_thunks_dos` | dos.library | 81 | `m68kemu_thunks.c` |
| `m68kemu_thunks_intuition_manual` | intuition.library | 52 | `m68kemu_thunks.c` |
| `m68kemu_thunks_graphics_manual` | graphics.library | 47 | `m68kemu_thunks.c` |
| `m68kemu_thunks_gadtools_manual` | gadtools.library | 15 | `m68kemu_thunks.c` |
| `m68kemu_thunks_utility_manual` | utility.library | 20 | `m68kemu_thunks.c`, `m68kemu_tags.c` |
| `m68kemu_thunks_locale_manual` | locale.library | 5 | `m68kemu_thunks.c` |
| `m68kemu_thunks_layers_manual` | layers.library | 11 | `m68kemu_thunks.c` |
| `m68kemu_thunks_diskfont_manual` | diskfont.library | 4 | `m68kemu_thunks.c` |
| `m68kemu_thunks_iffparse_manual` | iffparse.library | 38 | `m68kemu_thunks.c` |
| `m68kemu_thunks_asl_manual` | asl.library | 8 | `m68kemu_thunks.c` |
| `m68kemu_icon_manual` | icon.library | 15 | `m68kemu_icon.c` |
| `m68kemu_cx_manual` | commodities.library | 2 | `m68kemu_math.c` |
| `wb_tab` | workbench.library | 15 | `m68kemu_math.c` |
| `rexx_tab` | rexxsyslib.library | 10 | `m68kemu_rexx.c` |
| `ffp_tab`, `sb_tab`, `db_tab` | mathffp, mathieeesingbas, mathieeedoubbas | 12 each | `m68kemu_math.c` |
| `fft_tab`, `st_tab`, `dt_tab` | mathtrans, mathieeesingtrans, mathieeedoubtrans | 17 each | `m68kemu_math.c` |
| `dev_std_tab`, `dev_timer_tab`, `dev_console_tab` | device bases | 2, 7, 3 | `m68kemu_devices.c` |
| `boopsi_tab` | "boopsi" pseudo-library | 1 | `m68kemu_boopsi.c` |
| `clib_plain`, `clib_layout`, `clib_nodes`, `clib_listbrowser` | class libraries | 1, 3, 5, 6 | `m68kemu_boopsi.c` |

The library tables together hold 479 entries.

### Handling Families

**exec.library** (`m68kemu_thunks.c`, `m68kemu_tasks.c`, `m68kemu_devices.c`)

- Memory: `AllocMem`/`FreeMem`/`AllocVec`/`FreeVec`/`AllocAbs`/`AvailMem` on the
  containment heap; `Allocate`/`Deallocate` on a program `MemHeader`;
  `AllocEntry`/`FreeEntry`; pools as described above; `TypeOfMem` answers from
  the region's `MemHeader` attributes (0 for the ROM area and outside memory);
  `CopyMem` and `CopyMemQuick` within the program's memory: both spans must
  lie wholly in it, or the copy is refused with a line in the log (a shadow is
  copied as the program's own copy, a handle is refused); under `low_guard` the
  destination follows the rule of the program's own writes
  (`m68k_guest_write_guarded()`, the two ranges the CPU's `write8`/`write16`
  drop): a span that touches the reset vectors (0-7) or the emulator's stubs
  and cells (0x100-0x1BF) is refused whole, any other is copied to, so a vector
  the program may write with `MOVE.L` it may also copy to;
  `CacheClearU` no-op;
  `CacheControl` keeps the bits in `ctx->cacr`;
  `InitStruct` clears the number of bytes in the low word of D0, as the 68k
  exec does, then applies the init table with the routine that reads a 68k
  library's init table (`M68KEmu_InitStruct()`, `m68k_init_struct`), which may
  write up to the end of the program's memory; under `low_guard` a structure
  below 0x400 is refused and reported by `m68k_low_write_trap()`
- Lists: `Insert`..`Enqueue`, `NewMinList`, `FindName` in the program's memory (`FindName` on
  the ExecBase `LibList` first compares the whole name, case sensitive as exec
  does, with the node names of the 68k libraries the program loaded from disk
  or added with `AddLibrary()`, and returns a matching base without opening it:
  no open count, no init; with no match it falls back to `M68KEmu_OpenLibrary()`,
  the lookup `OpenLibrary` uses, which returns the thunked base of a library the
  bridge provides, set up on first use, or 0; on
  `DeviceList`/`ResourceList` it returns 0, since those have no m68k base; on
  `PortList` it is the `FindPort` thunk and on `SemaphoreList` the
  `FindSemaphore` thunk: the program's own first, then exec's, which take
  exec's locks; `IntrList`, `TaskReady` and `TaskWait` are empty lists)
- Tasks: `FindTask`, `Forbid`/`Permit`/`Disable`/`Enable`, `Wait`, `SetSignal`,
  `Signal`, `SetTaskPri`, `StackSwap`, `SuperState`/`UserState`, `Supervisor`,
  `AllocTrap`/`FreeTrap` (on the task's own mask, see Missing Structs);
  `AddTask` validates the 68k `Task` and stack in program memory (defaulting a
  cleared `ln_Type` to `NT_TASK`), sets up its trap defaults, and runs it in
  a native runner process, where a normal return of the entry goes on to
  `finalPC` if supplied and the runner is still eligible to execute it;
  `RemTask` of the calling task or NULL ends that task as `Exit()` does.
  An accepted `RemTask` of another registered AddTask runner stops its 68k code
  and returns after teardown or detachment at the native call or polling
  `WaitIO()` bound. A program fault or the remover's own removal ends the
  wait early. The bridge logs a refusal and leaves the target's
  state unchanged if the caller lacks task state or sole lock ownership at
  depth one, is in a callback or interrupt, or has raised IPL.
- Messages: `PutMsg`, `GetMsg`, `ReplyMsg`, `WaitPort`; `AddPort` makes the
  message list of a port in the program's memory empty and names the port in
  `ctx->pubports[16]`, where `FindPort` looks before the system's ports;
  a shadow of the `MsgPort` layout, as `CreateMsgPort()` gives, is named
  there too, by the name the program put in its copy, and its native message
  list is left alone (native `FindPort()` callers do not see it: that would
  need a native copy of the name); a port registered by hand (type 4: a
  window's `UserPort`, the twin of a reply port) is left alone; `RemPort`
  takes it out
- Semaphores: 11 functions (see above)
- Libraries: `OpenLibrary`, `OldOpenLibrary`, `CloseLibrary` (no-op),
  `OpenResource` (only a base that already has thunks; a native resource base
  cannot be called from 68k code); `MakeFunctions` and `MakeLibrary` build the
  jump table and the base in the program's memory, as exec does, and the
  library's init runs as 68k code
- Per-source interrupt servers via `AddIntServer`/`RemIntServer`
- Devices: `OpenDevice`, `CloseDevice`, `DoIO`, `SendIO`, `CheckIO`, `WaitIO`,
  `AbortIO` (see [Device I/O Path](#device-io-path))
- `RawDoFmt`: the m68k datastream is repacked by specifier
  (`translate_fmt_args`); flags, width, precision and `l` are accepted; the result
  is formatted into a 1024-byte buffer and copied to the `PutChData` buffer (A3).
  The `PutChProc` (A2) is not called.
- `AVL_AddNode`, `AVL_RemNodeByAddress`, `AVL_RemNodeByKey`, `AVL_FindNode`,
  `AVL_FindPrevNodeByKey`, `AVL_FindNextNodeByKey`: stubs returning 0

**dos.library** (`m68kemu_thunks.c`, `m68kemu_tasks.c`)

- File handles, locks and seglists travel as native BPTR handles
  (`Open`, `Close`, `Read`, `Write`, `Seek`, `Lock`, `UnLock`, `CurrentDir`,
  `LoadSeg`, `UnLoadSeg`, `NewLoadSeg`, `Input`, `Output`)
- After checking for a `LoadSeg()` or `NewLoadSeg()` record, `UnLoadSeg()`
  leaves the image with m68kemu and logs an Information entry only for a
  nonzero BPTR below `M68KEMU_HANDLE_BASE` with room for its four-byte
  link in the program's memory. For other nonzero values without a record
  or a live aligned native BPTR handle, including released or misaligned
  handles and BPTRs outside program memory, it logs an Error entry.
- `FileInfoBlock` translation: `Examine`, `ExNext`, `ExamineFH` keep a native FIB
  behind the program's (`ctx->fibs[16]`); `ExAll`/`ExAllEnd` with an
  `ExAllControl` shadow and per-type record sizes; `AllocDosObject(DOS_FIB)`
  returns a shadow
- Pattern matching: `MatchFirst`/`MatchNext`/`MatchEnd` with native `AnchorPath`s
  (`ctx->anchors[16]`)
- `DosList` entries: `NextDosEntry`/`FindDosEntry` hand out 44-byte m68k copies
  (one per native entry) including `FileSysStartupMsg` and `DosEnvec`; `Info`
- Notifications: `StartNotify`/`EndNotify` with a native `NotifyRequest` copy;
  the `NotifyMessage` arrives as a shadow through `GetMsg`
- Processes: `CreateNewProc`, `CreateProc`, `Cli`, `Exit`, `Delay`,
  `GetProgramName`, `SetProgramName`, `SetPrompt`, `SetCurrentDirName`,
  `CliInitNewcli`/`CliInitRun`, `Execute`, `SystemTagList`, `RunCommand`
- Formatting: `VPrintf`, `VFPrintf`, `VFWritef` through
  `m68k_to_native_fmt_stream()`; `FPuts`, `PutStr`; `StrToLong`
- Dates: `DateStamp`, `CompareDates`, `DateToStr`, `StrToDate`, `SetFileDate`
- `ReadArgs`/`FreeArgs`: the result array is built natively and copied into a
  containment block (`rdargs_blocks[M68KEMU_MAX_RDARGS]`); strings and arrays are
  copied by template kind. Each live result is keyed by the handle returned
  when D3 is zero or by the address of the `RDArgs` the program supplied.
  `AllocDosObject(DOS_RDARGS)` returns a writable 32-byte shadow. A program
  can also supply its own structure. Both forms return the same address
  on success. Native DOS reads the supplied `CSource` or the command line
  when `CS_Buffer` is NULL. The bridge passes `RDA_ExtHelp` and the public
  flags, keeps `RDA_DAList` private and writes back `CS_CurChr` and
  `RDA_Flags` even on a parse error, preserving native `IoErr()`.
  `FreeArgs` releases the result and leaves a supplied structure reusable.
  `FreeDosObject(DOS_RDARGS)` releases any live result before freeing the
  shadow and native object. A later `FreeArgs` finds no result to release.
- Packets: `DoPkt`, `SendPkt`, `WaitPkt`, `ReplyPkt`, `GetDeviceProc`/`FreeDeviceProc`.
  `SendPkt`, `ReplyPkt` and `FreeDosObject` (for types other than
  `DOS_FIB`, `DOS_EXALLCONTROL` and `DOS_RDARGS`) hand native DOS only native objects (a
  handle or a 68k copy); an object, packet or port in the program's memory
  has the 68k layout, so the call is refused with a line in the log. The
  one exception is `SendPkt` of a packet that lives in the program's
  memory and is not a copy of a native one (`m68k_sendpkt_program()`): it
  is checked, prepared as native `SendPkt` prepares it, and goes on as
  `PutMsg` of its message would. A packet for the port of an `Open()`
  FileHandle is served on the caller before `SendPkt` returns
  (`ACTION_READ`, `ACTION_WRITE`, `ACTION_SEEK` and
  `ACTION_SET_FILE_SIZE`; any other action is answered with
  `ERROR_ACTION_NOT_KNOWN`). One for a port that lives only in the
  program's memory, a native port from the program's own `CreateMsgPort`
  or a port of its own with a device twin is queued there. A packet for
  any other native port (a handler's, a process's `pr_MsgPort`), and a
  native packet with a port in the program's memory, are refused with a
  line in the log. `SendPkt` also refuses a process's `pr_MsgPort` as the
  reply port, because `WaitPkt` there would take the carrier. A file
  packet sent with `PutMsg` may name the program's own `pr_MsgPort` as
  its reply port, as before; the program collects the reply with
  `WaitPort` and `GetMsg` before that process calls DOS again, because
  `WaitPkt` there returns the carrier's name instead of the packet. For
  both calls a native reply port that would signal a task outside the
  program is refused; one that signals no task is accepted.

**intuition.library** (`m68kemu_thunks.c`, `m68kemu_boopsi.c`)

- Screens and windows: `OpenScreen`/`OpenScreenTagList`/`CloseScreen`,
  `OpenWindow`/`OpenWindowTagList`/`CloseWindow`, `ModifyIDCMP`, `MoveWindow`,
  `SizeWindow`. The bridge takes the native size and depth from the default
  public screen when one is available. With a source mode ID other than
  `INVALID_ID`, the bridge tries an explicit `SA_DisplayID` first, including
  an ID on another display. Without a usable explicit ID it asks
  `BestModeIDA()` once if both requested dimensions are positive and the
  size differs from the public screen's. It accepts the result only if it
  has the exact nominal size and belongs to the source display. Both choices
  require an available mode with complete display and dimension data, support
  for the public screen's depth, and a nominal size of 1 to 32767 per axis.
  The bridge asks for a different mode at its nominal size and uses the public
  screen's mode and size as fallback before opening. If Intuition refuses the
  request, the bridge returns failure without a retry. It omits
  `SA_DisplayID` if there is no public screen or its mode is `INVALID_ID`.
  Intuition can adjust the requested size and depth. The bridge reads
  `NewScreen.Font` only when the full 32-byte structure fits in program
  memory. `SA_Font` can override it
  or supply a font on its own. A zero `SA_Font` selects the fallback.
  A plain 8-byte `TextAttr` and its nonempty, NUL-terminated name must fit
  in program memory. The bridge clears `FSF_TAGGED` and tries `OpenFont()`
  before `OpenDiskFont()`. It requests the font's registered name and holds
  its reference through the native open, or requests `topaz.font` at size 8
  if no font opens.
  The screen gets a 346-byte shadow with registered ViewPort
  and RastPort, an `sc_BitMap` with up to eight real planes sized from the
  program request (writes are mirrored onto the native screen by
  `m68k_planar_touch()`), and is noted in
  `IntuitionBase->ActiveScreen/FirstScreen` and `GfxBase->ActiView`. When the
  program supplies a classic planar BitMap in program memory (`SA_BitMap` or
  `CUSTOMBITMAP` with `ns_CustomBitMap`), the bridge uses the opened native
  screen's size for each omitted or non-positive axis. The BitMap must have
  depth 1-8 and cover the resulting rectangle, with both axes at most 16384.
  An interleaved plane must fit the word-rounded width within its own row,
  and successive rows are read at the full stride. If the BitMap qualifies,
  `sc_Flags` includes `CUSTOMBITMAP`, `sc_BitMap` carries its header and plane
  pointers, and `GetBitMapAttr()` answers from that header. Otherwise the bridge
  uses fresh planes. `m68k_screen_bitmap_flush()` compares the planes against
  a last-shown copy at open and at the shared wait hook
  (`m68k_window_flags_in()`), pushing only changed word runs. The native screen
  keeps its own bitmap, so the bridge paints from the top left of the
  program's BitMap, within both the requested rectangle and the native
  screen. The copy can use a BitMap that native Intuition would reject for
  that display. A `CloseScreen()` that native accepts drops the copy and leaves
  the program's planes intact. A window
  gets a 148-byte shadow (`M68K_SIZEOF_WINDOW_SHADOW`) with RPort, WLayer,
  UserPort and WScreen; with `classic_borders` (default, `M68KEMU_CLASSICBORDERS=0`
  turns it off) a window sized from the outside grows by what the decoration
  takes beyond the AmigaOS 3 borders, and the program sees the size it asked for

  `setup_window_shadow()` allocates a cleared copy and fills in the native
  `IDCMPFlags`, size limits, requester count, pens, pointer dimensions and
  offsets, GZZ coordinates and dimensions, and `MoreFlags` at open.
- Gadgets: `AddGList`, `AddGadget`, `RemoveGList`, `RemoveGadget`,
  `RefreshGList`, `RefreshGadgets`, `ModifyProp`, `NewModifyProp`, `OnGadget`,
  `OffGadget`. The program's 44-byte m68k Gadgets are translated into native
  copies kept in `ctx->gadmap`, so `IntuiMessage.IAddress` names the program's own
  gadget; `GFLG_SELECTED`/`GFLG_DISABLED` and prop pots are copied back when a
  message arrives

  `NewWindow.FirstGadget`, `WA_Gadgets` and both add calls follow the
  program's `NextGadget` links. Each mapped gadget contributes one position
  plus any native children recorded by GadTools. List calls start at the
  first child, even when the program starts at the owner. Positive counts
  include the children of every requested gadget, also for the trailing
  refresh in `NewModifyProp`. Negative counts retain their Intuition meaning.
  Add positions expand on entry and add and remove positions contract on
  return. System gadgets keep their native positions in the count.
  `window_gadgets_sync()` writes only mapped addresses into the program's list.
- Menus: `SetMenuStrip`, `ResetMenuStrip`, `ClearMenuStrip`, `ItemAddress`,
  `OnMenu`, `OffMenu`. The m68k Menu/MenuItem strip is copied into native
  structures (`ctx->menumap`); `MENUPICK` syncs `Flags` and `NextSelect` back
  to the mapped nodes; a copy needs room in the map for that. For a detached
  GadTools strip, Set and Reset follow the program's `NextMenu`, `FirstItem`,
  `NextItem` and `SubItem` links through the map, and a zero link clears the
  native link. They return `FALSE` for a GadTools item given as the strip, and
  restore the links if the native call fails. `ItemAddress` follows the
  program's strip with the code of the `IDCMP_MENUPICK` message: keep both
  orders identical until queued picks have been consumed.

  On success, `SetMenuStrip` and `ResetMenuStrip` store the program's strip
  address in `Window.MenuStrip` (offset 28) for `ItemAddress`. A null menu
  leaves the attachment and the copy unchanged. A failed replacement after
  detaching the old strip leaves zero, as do `ClearMenuStrip` and `CloseWindow`.
  Only menu calls through the bridge update the field: a native class that
  attaches a strip itself leaves it as it was.
- Images, borders, text: `DrawImage`, `DrawBorder`, `DrawImageState`,
  `PrintIText`, `AutoRequest`, `EasyRequestArgs`; `struct Image`, `Border` and
  `IntuiText` chains are translated per call; plain images handed to native
  classes are cached for the run (`ctx->imgcache[64]`)
- BOOPSI: `NewObjectA`, `DisposeObject`, `SetAttrsA`, `GetAttr`,
  `SetGadgetAttrsA`, `DoGadgetMethodA`, `MakeClass`, `AddClass`, `RemoveClass`,
  `FreeClass`, `NextObject`, `FindClass` (see below)
- Misc: `CurrentTime`, `QueryOverscan`, `GetScreenData`, `GetScreenDrawInfo`/
  `FreeScreenDrawInfo`

**BOOPSI** (`m68kemu_boopsi.c`)

A program's hook is not handed to a native class, which would call its 68k
code as native code, the edit hook from the input handler. On the way to a
native class, including a forwarded superclass call, `native_hook_tags()`
turns `STRINGA_EditHook` and `WINDOW_IDCMPHook` into `TAG_IGNORE`, and a
program hook in `GA_BackFill` (also `LAYOUT_BackFill`) or `WA_BackFill`
becomes the default backfill. `gt_tags_in()` does the same for
`GTST_EditHook` (also `GTIN_EditHook`) and `STRINGA_EditHook` in
`CreateGadgetA` and `GT_SetGadgetAttrsA`. The gadget then edits with the
native default and the program's edit hook never runs. A 68k dispatcher still
receives the program's own tag list. The GadTools slider display function
is a stack call with a separate bridge, described below.

A native object is handed to the program as an m68k stand-in: a 12-byte
`_Object` header whose class is an m68k `IClass` (52 bytes + the class ID), and a
64-byte body mirroring the Gadget fields. Every m68k `IClass` has its dispatcher
hook pointing at vector -30 of the "boopsi" pseudo-library, so amiga.lib
`DoMethod()` lands in `thunk_boopsi_dispatch`, which runs the method on the native
object: `do_method()` handles `OM_SET`, `OM_UPDATE`, `OM_GET`, `OM_DISPOSE`,
`OM_ADDTAIL`, `OM_REMOVE`, the window class methods `WM_OPEN`, `WM_CLOSE`,
`WM_HANDLEINPUT`, `WM_NEWPREFS`, `WM_ICONIFY`, `WM_RETHINK`, and the listbrowser
methods `LBM_ADDNODE`, `LBM_EDITNODE`, `LBM_REMNODE`, `LBM_SHOWCHILDREN`,
`LBM_HIDECHILDREN`; a method that is passed on to a superclass is handled in
`thunk_boopsi_dispatch` itself (`OM_NEW`, `OM_SET`, `OM_UPDATE`, `OM_NOTIFY`,
`OM_GET`, `OM_DISPOSE`). `MakeClass()` gives the program an m68k
`IClass` whose dispatcher it fills in; behind it is a native class whose
dispatcher (`m68k_class_hook`) runs that hook as 68k code with
`M68KEmu_Call68k()`, the method passed in 68k layout; a method the 68k code hands
to its superclass is mapped back to the native method it came from
(`ts->msgstack`). Class libraries (`layout.gadget`, `chooser.gadget`,
`clicktab.gadget`, `radiobutton.gadget`, `speedbar.gadget`, `listbrowser.gadget`
and any other `.class/.gadget/.image`) get m68k bases whose `GetClass`,
`Alloc/Free/Set/GetXxxNode`, `RethinkLayout`, `PAGE_GetClass` and
`FreeListBrowserList` are thunked; label nodes are m68k Nodes standing in for the
native ones, and a native copy of a list of them is built when it is passed to
a gadget.

For `OM_NEW`, a mapped `GA_Previous` still names the native predecessor.
For a four-byte list head in the program, the bridge gives the class a
temporary native predecessor whose `NextGadget` is NULL or the mapped old
head. If the class links the new gadget and mapping succeeds, the bridge
mirrors its successor at offset zero and writes the new 68k address to the
head as one big-endian long. Failure leaves the head alone. This applies to
`NewObjectA`, including superclass dispatch, and to `NewDTObjectA`, which
forwards its tags to `NewObjectA`. Gadgetclass ignores `GA_Previous` on
`OM_SET` from `SetAttrsA` and `SetGadgetAttrsA`.

For native calls to a program's class, `m68k_class_hook` passes the tag list
and `GadgetInfo` for `OM_NEW`, `OM_SET`, `OM_UPDATE` and `OM_NOTIFY`, the flags
for the latter pair, and the attribute and result storage for `OM_GET`.
`IM_DRAW` carries the RastPort, signed offsets, state and optional `DrawInfo`.
`IM_ERASE` carries the port and offsets. `IM_HITTEST` carries only the point.
`IM_DRAWFRAME`, `IM_ERASEFRAME` and `IM_HITFRAME` add width and height to
their respective messages.

`GM_RENDER` carries `GadgetInfo`, the actual render port and the redraw mode.
`GM_GOACTIVE` and `GM_HANDLEINPUT` pass the information and mouse coordinates,
`GM_GOINACTIVE` the information and abort flag, and `GM_LAYOUT` the information
and initial flag. `method_ginfo()` fills in the domain, pens, `gi_RastPort`
and `gi_DrInfo`. Screen, window, requester and layer use existing mappings
or zero. `DrawInfo` uses the normal screen draw information cache.

`m68k_method_rp()` reuses a mapped RastPort or registers a temporary native
RastPort shadow and copies its state with `rp_state_out()`. The render port
can be a clone distinct from `gi_RastPort`. Graphics calls through
`resolve_rp()` use the exact native port and its layer. Only the call that
created a temporary port or `GadgetInfo` shadow removes it on return.
If a required shadow cannot be made, the native superclass handles the
original message, as it does for calls outside the program's tasks.

**graphics.library** (`m68kemu_thunks.c`)

- RastPorts: `resolve_rp()` returns the native RastPort behind a shadow, or
  gives a RastPort in the program's own memory (`InitRastPort` on its own BitMap)
  a native twin (`SHADOW_OWNRP`, counted in `ctx->num_own_rps`) whose fields are
  copied in before each call and back afterwards (`rp_state_out()`: pens, draw
  mode, pen position, font, text metrics); when `ctx->num_own_rps` is nonzero,
  `M68KEmu_HeapFree()` calls `m68k_own_rps_freed()` to evict and free twins
  whose guest memory was released (also freeing any `RP_Extra` owned by the
  twin), and `M68KEmu_DestroyContext()` calls `m68k_own_rps_cleanup()` to free
  all remaining `SHADOW_OWNRP` entries in `shadow_map[]`. Limit: a RastPort on
  the stack or in the program's static data never passes through
  `M68KEmu_HeapFree()`, so its twin stays until the context ends and a later
  structure at that address still resolves to it
- BitMaps: `m68k_bitmap_in()` accepts a native BitMap (shadow or handle), a
  screen's `sc_BitMap`, or planes in the program's memory, for which a native
  planar BitMap is built; `BltBitMap`, `BltBitMapRastPort`,
  `BltMaskBitMapRastPort`, `ClipBlit`, `BltTemplate`, `AllocBitMap`, `InitBitMap`,
  `InitRastPort`, `GetBitMapAttr`, `UpdateBitMap`, `ChangeVPBitMap`.
  `FreeBitMap` frees only the guest BitMap that `AllocBitMap` returned, with
  its registry entry and its guest structure; any other argument is not passed
  to the native call. `UpdateBitMap` forwards only HIDD BitMaps
  (`HIDD_BM_PAD_MAGIC`), refreshes mirrored screen planes via
  `planar_refresh()`, and ignores non-HIDD planar BitMaps and NULL.
  `ChangeVPBitMap` forwards only a native ViewPort (handle or type-6 ViewPort
  shadow), a native HIDD BitMap (including a screen's `sc_BitMap`), and a
  native DBufInfo handle, ignoring structures in program memory, shadows of
  other types, non-HIDD planar BitMaps, and NULL (handles are untyped, so a
  handle of the wrong type cannot be told apart)
- Text and fonts: `Text`, `TextLength`, `TextExtent`, `TextFit`, `SetFont`,
  `OpenFont`, `AskFont` (and diskfont `OpenDiskFont`, `AvailFonts`,
  `NewFontContents`, `DisposeFontContents`); `TextAttr` is read from the
  program's memory, `TextExtent` written back, `AvailFonts` fills a native
  scratch buffer and translates records, names, and `TA_DeviceDPI` tags into
  the 68k layout (writing the longest prefix that fits on shortage, or count 0
  on bridge failure), and `NewFontContents` validates `fontName` within
  `MAXFONTNAME`, copies the header, entries, and non-indirect embedded tags into
  program memory (disposing the native copy immediately), and records each copy so
  `DisposeFontContents` frees only bridge-owned copies
- Area fill: `InitArea`, `InitTmpRas`, `AreaMove`, `AreaDraw`, `AreaEllipse`,
  `AreaEnd`, `Flood` with native `AreaInfo`/`TmpRas` twins; `PolyDraw`
- Regions: `AndRectRegion`, `OrRectRegion`, `XorRectRegion`, `ClearRectRegion`
- Colours: `LoadRGB4`, `LoadRGB32`, `GetRGB32`; `ObtainBestPenA`, `ObtainPen`,
  and `ReleasePen` count successful obtains per `(ColorMap, pen)` (up to
  `M68KEMU_MAX_PENS` distinct pairs), `CloseScreen()`, `CloseWorkBench()`, and
  `FreeColorMap()` forget records for a `ColorMap` that is going away via
  `pens_forget()`, and `M68KEmu_DestroyContext()` releases any pens still held
  on open screens under `LockIBase(0)`; display info: `GetVPModeID`,
  `FindDisplayInfo`, `GetDisplayInfoData`
- `VideoControl` (-708) writes each native SET or CLR reply into the program's
  original GET item, even if another tag caused an error. It pairs the native
  array with `m68k_next_tag()` across `TAG_MORE`, `TAG_IGNORE` and `TAG_SKIP`.
  Scalars and NULL pass through. `VTAG_VIEWPORTEXTRA_GET` returns a shadow
  with signed `DisplayClip` bounds, `Flags`, `Origin` and the ViewPort link.
  `VTAG_ATTACH_CM_GET` reuses a screen's embedded ViewPort or creates a
  ViewPort shadow. Normal and coerced display info use `FindDisplayInfo` handles
- `Move`, `Draw`, `RectFill`, `ScrollRaster`, `SetAPen`, `SetBPen`, `SetDrMd`,
  `SetABPenDrMd`
- GELS (VSprites, Bobs, AnimObs): the bridge has no native counterpart for a
  program's GEL list, so nothing is drawn and no collision routine is called.
  `InitGels` links the head and tail VSprites and the `GelsInfo` in the 68k
  layout, in the program's memory, and refuses odd, overlapping or
  out-of-memory structures, and structures below 0x400 while the low-memory
  guard is on. It clears the first entry of the collision table when
  `GelsInfo` points at one inside the program's memory. The other fourteen
  calls (`AddBob`,
  `AddVSprite`, `DoCollision`, `DrawGList`, `InitMasks`, `RemIBob`,
  `RemVSprite`, `SetCollision`, `SortGList`, `AddAnimOb`, `Animate`,
  `GetGBuffers`, `InitGMasks`, `FreeGBuffers`) are ignored and never reach
  native graphics: `InitMasks` and `InitGMasks` compute no masks and
  `GetGBuffers` returns FALSE

**cybergraphics.library**: the `LBMI_` tags of `LockBitMapTagList` are result
cells. Native fills cells of its own, and the thunk then writes each value
to the program's cell as a big-endian long. `LBMI_BASEADDRESS` is given as a
program address when the pixels lie in the program's memory. When they do
not, the lock is released again and the call returns NULL: the program has
no address for a native pixel buffer.

**gadtools.library**: `CreateGadgetA`, `FreeGadgets`, `CreateContext`,
`GT_SetGadgetAttrsA`, `GT_GetGadgetAttrsA` build native gadgets and give the
program a 44-byte m68k mirror of each (in `gadmap`, flagged `gt`);
`STRING_KIND` and `INTEGER_KIND` gadgets also get a 68k `StringInfo` mirror
with `Buffer` and `UndoBuffer` in `SpecialInfo`, synced on creation, attribute
updates, `GT_GetGadgetAttrsA` (returning the 68k `Buffer` for `GTST_String`),
and `IntuiMessage` delivery, and freed with the gadget in `FreeGadgets`.
`GTST_String` returns 0 if the mirror could not be allocated. The mirror
keeps its creation-time `MaxChars` and stops updating while either native
buffer pointer differs from the one recorded at creation.
Values flow from native to 68k only. Writing `Buffer` or `LongInt` and
refreshing has no native effect. `Extension` and `AltKeyMap` stay 0.
The contents are a snapshot from the last successful message or attribute sync.

`CreateGadgetA` returns the last native gadget it creates. At creation
`gt_mirror()` records the first child and the number of unmapped gadgets
between the previous gadget and that result. A level display precedes its
slider. The increment and decrement arrows precede their scroller. A
listview has both arrows and the scroller before it. A show-selected string
has its own mirror. Relinking moves each prefix with its owner and cuts
the link after the last requested owner. Classic copies have no prefix.
Removal keeps detached GadTools groups linked across released classic
copies and cuts the link back into the window. `FreeGadgets` follows the
native list, starting at the first child if present.

For `SLIDER_KIND`, `gt_tags_in()` reserves a 68k gadget before installing
the native bridge for `GTSL_DispFunc`. During `CreateGadgetA` the bridge
finds the pending registration by task. Its first stack argument is the
address that creation will return. The mirror already contains `GadgetID`,
`UserData` and the geometry from the program's `NewGadget`. On success
`gt_mirror()` fills the same block from the native slider and links it
into the list. Later calls find the registration by native slider. The
second stack argument holds the sign-extended level. The bridge reads D0
as a signed long. Failed creation releases the reservation and removes
the pending registration. `FreeGadgets` and context teardown remove live
registrations.

The bridge supports numeric results only. With a display function and a
`GTSL_LevelFormat` containing a C or BCPL string conversion (`%s` or `%b`,
including modifiers), GadTools receives no function and a static `%ld`
format for the plain level. An escaped `%%` is literal. The same fallback
applies if a non-null format cannot be read as a terminated string in
program memory. The native level text passes a single `ULONG` to `RawDoFmt`,
which cannot supply a native string pointer on 64-bit targets.
`GT_SetGadgetAttrsA` can change the level. Both the display function and
the slider's level format are fixed at creation.

Creation, updates and knob drags use the bounded input callback CPU and
stack under the program lock. A program task already holds the lock.
The input task tries it once without waiting or publishing itself as
`ThisTask`. Context teardown takes the lock and removes the registrations
before freeing the CPU.

`gt_tags_in()` rebuilds `GTLV_Labels` as a native Exec list on every attachment,
including reuse of the same program address. Each gadget keeps its own nodes
and copies of the names until replacement, detach, `FreeGadgets` or context
teardown. Detach with `~0` before editing, then attach again to show changes.
`NULL` clears the list. An attached empty list keeps its identity.
`GT_GetGadgetAttrsA` returns the program address for an attached list,
`~0` after detach and zero after clearing. `GTLV_ShowSelected` resolves a
`STRING_KIND` mirror to its native gadget and preserves `NULL` and `~0`.

`CreateMenusA`, `FreeMenus`, `LayoutMenusA`, `LayoutMenuItemsA` build the strip
natively and mirror it item by item with the `UserData` slots
(`ctx->gtmenus[M68KEMU_MAX_GTMENUS]`); `ctx->menustrips[]` records strip
ownership explicitly and `FreeMenus()` detaches any window still carrying the
strip with `ClearMenuStrip()` before freeing the native menus; `GT_GetIMsg`,
`GT_ReplyIMsg`, `GT_FilterIMsg`,
`GT_PostFilterIMsg`; `GetVisualInfoA`/`FreeVisualInfo` return handles.
`FreeMenus` clears `MenuStrip` in every attached Window copy before freeing the mirror.
A titleless text or bar-label result is an item or sub-item list for
`LayoutMenuItemsA`. Both layout calls synchronize detached GadTools links
and copy back geometry and flags even after partial native layout.
`LayoutMenuItemsA` translates `GTMN_Menu` for a mapped GadTools title only.
Items retain a valid translated `GTMN_TextAttr` while their text uses it.
The program must keep the font name alive.
`CreateMenusA` returns zero when the result table, the node map or the heap
cannot hold the mirror, and releases the partial mirror and the native result.
Pass the original result to `FreeMenus`. It detaches every tracked window
whose native strip uses any part of that GadTools allocation, cuts incoming
native links and frees only that allocation and its mirrors. The program
maintains its own links.

**iffparse.library** (`m68kemu_thunks.c`): `AllocIFF()` creates a 12-byte
`IFFHandle` in guest memory. `InitIFFasDOS()` and `InitIFFasClip()` select
which kind of live handle `OpenIFF()` accepts in `iff_Stream`. The bridge
preserves the opened stream through internal buffering and writes back
`iff_Depth` and `iff_Flags`. Before opening a DOS stream the program may
change `IFFF_FSEEK` and `IFFF_RSEEK`. The `OpenIFF()` argument selects read
or write mode, and the library owns the remaining flag bits. The four chunk
I/O calls check the full guest buffer, including the low-memory write guard
on reads. `IDtoStr()` checks its five-byte output span and returns its guest
address. The single-chunk registrations require a bridge `IFFHandle`.
`PropChunks`, `StopChunks`, and `CollectionChunks` copy big-endian `(type, id)`
longs to a native array, return zero for non-positive counts, and refuse
out-of-bounds arrays with `IFFERR_NOMEM`.

`CurrentChunk`, `ParentChunk`, `FindPropContext`, `FindProp`, and
`FindCollection` return guest copies tied to the owning `IFFHandle`. Parser
and chunk I/O calls refresh held `ContextNode` copies. Parsing and popping
drop copies whose native records are no longer found. Close, free, and
teardown release the remaining copies. `AllocLocalItem()` gives custom items
guest data via `LocalItemData()`. Stores accept unlinked bridge items with
custom identifiers and, for `StoreItemInContext()`, a live context of the
same `IFFHandle`. The bridge purge hook releases stored items and their
copies. Native parser items and custom guest hooks are private to their
respective sides of the bridge. `InitIFF()` installs no stream hook,
`EntryHandler` and `ExitHandler` return `IFFERR_NOHOOK`, and
`SetLocalItemPurge()` leaves the bridge's purge hook in place.

A FileHandle from `Open()` counts as live while its record in `ctx->files`
has the token it had at `OpenIFF()`. Any other stream counts as live while
its handle slot holds the same native stream and has not been released
since: every release of a slot (`m68k_bptr_drop()` and the lock releases in
`m68kemu_runtime.c`) counts in `ctx->handle_releases[]`. When the program closed the stream before
`CloseIFF()`, the bridge puts its own stream hook in with
`InitIFF(iff, 0, hook)`; that hook answers every command with success, so
native `CloseIFF()` pops the contexts (and purges their items) without
touching the closed stream. The stream's own hook and the program's flag
bits go back afterwards, and the handle opens again on a new stream. The
limit: while the library buffers a chunk of unknown size (a DOS stream
without `IFFF_RSEEK`), the pop that ends the chunk writes the buffer to
the stream and no library call drops it, so then the contexts stay and the
handle refuses every call but `FreeIFF()`.

At context teardown `m68k_iffparse_cleanup()` calls `CloseIFF()` on a live
stream and closes a dead one the same way as above. It frees all remaining
guest `IFFHandle` copies and their native handles, then closes leaked
clipboard handles. `CloseClipboard()` takes only a handle from
`OpenClipboard()`.

**asl.library**: `AllocAslRequest`, `AllocFileRequest`, `AslRequest`,
`RequestFile`, `FreeAslRequest`, `FreeFileRequest`, `AbortAslRequest`, and
`ActivateAslRequest` back each `FileRequester`, `FontRequester`, and
`ScreenModeRequester` with a program shadow in containment (`ctx->asl_requesters`).
After allocation and after every request (accepted or cancelled), public numeric
fields and `UserData` (when set by tag) are written into program memory; each
bounded string copy (`ASL_STRING_LIMIT` 4096) keeps its existing program block and
address when the block still holds the same text as the native
string, and is replaced only when it differs. Multiselect `fr_ArgList` `WBArg`
arrays (sized for the real
`fr_NumArgs` count, preserving `NULL` `wa_Name`) and their borrowed drawer-lock
handle (`m68k_lock_borrowed()`) are replaced only on an accepted request and
left intact across a cancelled request; old blocks and borrowed handles are
retired via `m68k_lock_retire()` after an accepted request (the handle stays
when the new selection has the same native lock), at `FreeAslRequest()`, or at
context teardown. The borrowed handle stays while another requester still
uses the same native lock. Retirement leaves any program-owned lock handle
intact. DOS calls such as `Examine()` accept the borrowed `wa_Lock`;
`UnLock()` refuses it unless the program also holds the lock as its own. New
allocations and lock borrows are staged before swapping, so an
out-of-memory or handle-table failure returns `FALSE` with
`ERROR_NO_FREE_STORE` while keeping previous shadow values and the bridge's
string blocks intact; on an accepted request whose sync fails, the previous
`fr_ArgList` is still cleared because native ASL has already released that
requester's hold. The same retirement rule applies (on a cancelled request
`fr_ArgList` and its borrowed lock stay intact). `m68k_to_native_asl_taglist()`
converts ASL tags explicitly: numeric tags stay raw regardless of value,
string tags require a NUL terminator inside program memory (unterminated ones
are dropped), object
tags (`Window`, `Screen`, `Locale`) resolve through shadows or handles and are
dropped when they do not,
`ASLFO_FrontPens`/`ASLFO_BackPens` and `ASLFO_MaxFrontPen`/`ASLFO_MaxBackPen`
(default 32, matching native ASL) are tracked per `FontRequester` across
`AllocAslRequest()` and later `AslRequest()` calls so any table whose effective
count exceeds program memory is dropped (or cleared in native ASL when a later
call raises the count), and program hook/filter tags, 68k-layout tags
(`ASL*_TextAttr`, `ASLFO_ModeList`, `ASLSM_CustomSMList`), and host-endian
`ASLFR_GetSort*` out-pointers are stripped. Without the program's
hook and filter functions the requester applies only the native filters
(patterns, icon rejection), and a shared-IDCMP window is not refreshed while it
is open. The native `AslRequest()` call holds the bridge
lock, so other 68k tasks of the program wait and `AbortAslRequest()` or
`ActivateAslRequest()` from another task cannot act while the requester is open
(as before). Only tracked requester addresses reach native ASL, and unfreed
requesters are released by `m68k_asl_cleanup()` on context teardown.

**utility.library**: the tag item functions (`FindTagItem` .. `FilterTagItems`,
12 functions in `m68kemu_tags.c`) work directly on tag lists in the program's
memory; `CallHookPkt` calls a 68k hook; `SDivMod32`, `UDivMod32`, `SMult64`,
`UMult64` return their second result in D1; `Amiga2Date`, `Date2Amiga`,
`CheckDate` translate `ClockData`.

**locale.library**: `FormatDate` and `FormatString` use the character-hook
mechanism (the native call collects the characters; a 68k stub run through
`tail_pc` calls the program's hook once per character, NUL included);
`FormatString` reads its template with locale's own grammar (positions
`%n$`, lengths `l`, `ll` and `i`), lays the arguments out by position in the
program's stream and in a native one, returns the program's stream behind the
highest position, and does not format a template with `%b`, `%L` or mixed or
missing positions; `GetCatalogStr`/`GetLocaleStr`
copy the native string into containment (`ctx->strcache[64]`).

**icon.library** (`m68kemu_icon.c`): a native `DiskObject` is given to the
program in 68k layout (78 bytes plus gadget images, tool types, drawer data) and
its changes go back to the native icon on `PutDiskObject`/`PutDefDiskObject`/
`PutIconTagList`; 15 functions including `GetDiskObject(New)`, `DupDiskObjectA`,
`IconControlA`, `DrawIconStateA`, `GetIconRectangleA`, `LayoutIconA`,
`FindToolType`.

**commodities.library** (`m68kemu_math.c`): `CreateCxObj` and `CxBroker`
translate `NewBroker` and the per-type arguments (`CX_FILTER`, `CX_TYPEFILTER`,
`CX_SEND` with a translated port or NULL, `CX_SIGNAL` to the program's task,
`CX_TRANSLATE` as a NULL translation, `CX_DEBUG`); the rest is generated.
A NULL sender destination goes directly to native, which skips sending
messages for that object.

Both creation thunks reserve a shared handle slot before calling native, so
that an object native has made always has a handle. If reservation fails,
creation returns 0 and `CxBroker` reports `CBERR_SYSERR` through the optional
error pointer. When native returns, the thunk releases the reserved slot. On
native failure `CxBroker` passes back the native error. On success
`m68k_native_out()` hands the object out, in the released slot or under the
handle its address already has, and any destination twin is pinned. The
program lock stays held from the reservation to the returned handle.

**workbench.library** (`m68kemu_math.c`): `AddAppWindowA`, `AddAppIconA`,
`AddAppMenuItemA`, `AddAppWindowDropZoneA` return a token, the `Remove*`
functions TRUE, `OpenWorkbenchObjectA` is real, the others return FALSE.

**rexxsyslib.library** (`m68kemu_rexx.c`): `CreateArgstring`, `DeleteArgstring`,
`LengthArgstring`, `CreateRexxMsg`, `DeleteRexxMsg`, `ClearRexxMsg`,
`FillRexxMsg`, `IsRexxMsg` build argstrings and RexxMsgs in the program's memory
in 68k layout; `LockRexxBase`/`UnlockRexxBase` are no-ops.

**Math libraries** (`m68kemu_math.c`): mathffp/mathtrans (Motorola FFP),
mathieeesingbas/trans (IEEE single in D0) and mathieeedoubbas/trans (IEEE double
in D0/D1) are computed natively; the Z and N condition codes the caller expects
are set through `ts->ccr_val`.

### Auto-Generated Thunk Type Translations

`m68kemu_thunks_gen.c` holds 763 thunks for 17 libraries
(`m68kemu_all_gen_libs_count`): asl 8, commodities 29, cybergraphics 22,
datatypes 30, diskfont 3, dos 111, exec 74, expansion 22, gadtools 17, graphics
164, icon 21, iffparse 40, intuition 124, keymap 4, layers 29, locale 24,
utility 41. The generator (`m68kemu_thunkgen.py`) classifies each parameter from
the NDK prototype:

| Classification | Translation | Used for |
|---------------|-------------|----------|
| shadow | `m68k_to_host_or_shadow()`; `resolve_rp()` for `RastPort` | the 21 types in `SHADOW_LOOKUP_TYPES` (Window, Screen, MsgPort, IORequest, Gadget, Menu, TextFont, BitMap, Layer, Region, DiskObject, IFFHandle, ...) |
| string | `m68k_to_host()` | `STRPTR`, `CONST_STRPTR`, `char *`, `UBYTE *` |
| taglist | `m68k_to_native_taglist()` + `FreeVec` | `struct TagItem *` |
| bptr | `m68k_bptr_in()` | `BPTR`, `BSTR` |
| rawarg | `m68k_to_native_fmt_stream()` | a `RAWARG` datastream following a format string |
| input_struct | no thunk generated | `NewWindow`, `NewScreen`, `EasyStruct`, `ExtNewScreen` |
| scalar | `THUNK_D(n)` as ULONG | `ULONG`, `LONG`, `WORD`, `BOOL`, `Tag`, `IPTR` ... |
| pointer | `THUNK_PTR(n)` / `THUNK_DPTR(n)` | remaining pointer types; `DPTR_OVERRIDES` names D-register pointers when no prototype is known |

Return values: the 425 names in `VOID_FUNCTIONS` return 0; the 21 functions in
`SHADOW_RETURNS` (`CreateMsgPort`, `CreateIORequest`, `OpenFont`, `AllocBitMap`,
`LockPubScreen`, `CreateGadgetA`, `CreateMenusA`, ...) wrap the result with
`shadow_create_by_name()`; a `BPTR` result goes through `m68k_bptr_out()`;
anything else is cast to IPTR and translated by the dispatcher. `SKIP_LIBRARIES`
(78 names) and `SKIP_FUNCTIONS` (179 names, the manually implemented and the
private ones) are left out.

## Shadow Struct Engine

### API

| Function | Purpose |
|----------|---------|
| `shadow_create(ctx, layout, native)` | One shadow per native structure: returns the existing one for the same `(native, shadow_type)`, skipping entries marked `saved_addr_only`, otherwise allocates `layout->m68k_size` bytes and registers it; then syncs native→m68k. A library base keeps its 14-byte node. Runs the extras for `Screen`, `DrawInfo` and `TextFont`. |
| `shadow_sync(ctx, layout, m68k_addr, native)` | Re-sync all fields native→m68k. |
| `shadow_destroy(ctx, layout, m68k_addr)` | Remove from the registry, free the m68k block. |
| `shadow_find_layout(name)` | Linear scan of `shadow_gen_layouts[]`. |
| `shadow_create_by_name(ctx, name, native)` | `shadow_find_layout` + `shadow_create`. |
| `shadow_init_execbase(ctx, m68k_base, native)` | ExecBase init: syncs the layout, leaves the unmapped `AttnFlags` to `M68KEmu_Execute()`, sets `VBlankFrequency`/`PowerSupplyFrequency` = 50, `ThisTask` → a 228-byte Process stand-in with a 64-byte CLI (`cli_DefaultStack` 4096, `cli_CommandName`), `pr_CIS`/`pr_COS`, `ex_EClockFrequency`, `lib_IdString` -> ROM copy, the `MemList` with the two region MemHeaders, empty `LibList`/`DeviceList`/`ResourceList` (then publishes the bases made so far), and, through `m68k_execbase_private()`, five empty lists in the program's memory (`IntrList`, `PortList`, `TaskReady`, `TaskWait`, `SemaphoreList`) and the scheduler fields with values the emulator owns (`IdleCount`, `DispCount` 0, `Quantum`, `Elapsed` 4, `SysFlags`, `AttnResched` 0, `IDNestCnt`, `TDNestCnt`). Exec keeps these per CPU, for its scheduler alone or behind its own locks, so nothing of them comes from the native ExecBase. |
| `shadow_register(ctx, m68k_addr, native, type)` | Append to `shadow_map[]`; when full, logs once which two types fill it and returns 0. |
| `shadow_lookup(ctx, m68k_addr)` | Linear scan by m68k address, returns the native pointer or NULL. |
| `shadow_remove(ctx, m68k_addr)` | Linear scan + swap-with-last removal. |
| `m68k_to_native_taglist(ctx, m68k_addr)` | Convert an m68k TagItem list (8 bytes per entry, `TAG_MORE`/`TAG_SKIP`/`TAG_IGNORE` followed, at most 256 items) to a native one. Known flag and display-mode tags stay numbers; a value in the handle range maps to the native object; a value in `[M68KEMU_HEAP_BASE, mem_size)` is resolved with `m68k_to_host_or_shadow`. `m68k_to_native_asl_taglist()` converts ASL tag lists explicitly by tag type (numeric tags raw, NUL-checked string tags, shadow/handle object tags, stripped hook/68k-layout/`ASLFR_GetSort*` tags). |
| `m68k_to_native_struct(ctx, name, m68k_addr)` | Reverse sync m68k→native into an `AllocMem` block of `3 × m68k_size` bytes. |
| `m68k_task_stack(ctx, mtask, task)` | Writes `tc_SPReg/tc_SPLower/tc_SPUpper` and Process `pr_StackSize/pr_StackBase` from the task's emulated or swapped stack (keeping native `pr_StackSize` when no emulated stack exists). |
| `m68k_screen_extras(ctx, ms, scr)` | Screen fields the generated layout leaves out, `sc_Font` as a 68k `TextAttr`, ViewPort/RastPort/ColorMap registration, an AGA-like palette for the free pens of a deep screen. |
| `m68k_sync_windowptr` / `m68k_restore_windowptr` | `pr_WindowPtr` of the program → native process before each call, restored at the end. |

After generic tag conversion, BOOPSI handles a `GA_Previous` list head
with `previous_in` before construction and `previous_out` after mapping.

### Field Types

```c
enum { SF_END=0, SF_BYTE, SF_WORD, SF_LONG, SF_PTR };
```

| Type | Sync behaviour |
|------|----------------|
| SF_BYTE | direct byte copy |
| SF_WORD | 16-bit big-endian via `m68k_write16/read16` |
| SF_LONG | 32-bit big-endian via `m68k_write32/read32` |
| SF_PTR | NULL → 0; an existing shadow of the same `native_ptr` + `shadow_type` → its address; a `sub_layout` → recursive create; otherwise 0 (never a dangling native pointer) |
| SF_END | terminator |

### Type Detection Heuristic (in the generator)

| m68k size | AROS size | Classification |
|-----------|-----------|---------------|
| 1 | any | SF_BYTE |
| 2 | any | SF_WORD |
| 4 | 8 | SF_PTR (pointer widening 32→64 bit) |
| 4 | 4 | SF_LONG |
| other | other | skipped |

### Registry

A flat array in `M68KEmuContext`:

```c
struct {
    ULONG m68k_addr; void *native_ptr; UWORD type;
    UBYTE streams_valid;        /* a Process entry: its streams were written once */
    UBYTE saved_addr_only;      /* the first Task or port after native address reuse */
    BPTR  stream_native[3];     /* the native pr_CIS, pr_COS, pr_CES last written ... */
    ULONG stream_handle[3];     /* ... and the handles they had */
    UBYTE exec_task;            /* a Task the program started with AddTask() */
    UBYTE program_window;       /* opened through an OpenWindow vector */
    UBYTE idcmp_owed;           /* published, gadget state not copied back yet */
    ULONG idcmp_port;           /* program port holding this linked IntuiMessage */
} shadow_map[M68KEMU_MAX_SHADOWS];  /* 1024 */
UWORD num_shadows;
```

- **Register**: O(1) append of a cleared entry; a full table is reported once
  through `m68k_log()` ("more than 1024 live library objects (messages not
  replied?)") and further registrations fail. A guest Process is only
  published when it was registered; otherwise its guest block is released
  and there is none. One that `m68k_process_of` makes for another native
  Process is registered together with its port, or not at all. The
  program's first Process is registered by `shadow_init_execbase`, and its
  port is registered by `m68k_process_of()` before execution
- **Lookup**: O(n) scan by m68k address (`m68k_to_host_or_shadow` does the same
  scan inline). Entries marked `saved_addr_only` still translate by m68k
  address. Native Task and IntuiMessage reply port lookups, stack lookup,
  ColorMap projection and BOOPSI native value readback skip them.
- **Remove**: O(n) scan + swap-with-last; the whole entry moves, with its
  stream state
- **Process streams**: `m68k_process_streams()` writes `pr_CIS`, `pr_COS` and
  `pr_CES` of a guest Process when it is first seen, and again only when the
  native stream or its handle is no longer the one last written, so a value
  the program stores in a field stays; `SelectInput` and `SelectOutput` write
  their field at once. `Input()`, `Output()` and the native DOS calls keep
  using the native Process: a value stored directly in a field is kept and
  read back, it does not redirect native input or output
- **Process current directory**: `m68k_process_curdir()` projects
  `pr_CurrentDir` (`+0x98`) with `m68k_lock_current_unchanged()` for the
  program's own processes (`ctx->emu_task` at `m68k_ts_main()` before the first
  68k instruction, child processes in `child_entry()` after `m68k_ts()`, and
  tasks with a task state in `m68k_process_of()`), leaving native processes
  that never run the program's code at 0 so looking up another native process
  does not allocate an unretired borrowed handle. It returns early before
  looking up a handle when the native lock matches what was already projected,
  preserving direct guest writes while unchanged. Accepted `CurrentDir()` calls
  update the guest field immediately through `m68k_process_curdir_selected()`,
  which skips `saved_addr_only` entries,
  while refused calls leave it alone; on spawned processes, exchanging out an
  unseen starting lock promotes its handle from borrowed to owned (or counts
  the additional hold on shared-lock handlers), whereas an exchanged-out
  installed lock whose slot is already gone returns a borrowed handle so
  `UnLock(CurrentDir(x))` cannot double-free it. On the caller's process
  (`stackSize == 0`), `m68k_home_caller_set()` records `curdir_kept` so the
  caller's directory stays borrowed, and `m68k_home_caller_done()` restores it
  on exit while freeing the program's own installed directory if it still owns
  a hold. `CreateProc()` passes `NP_CurrentDir = 0`, `NP_HomeDir = 0`,
  `NP_Input = 0`, `NP_Output = 0`, `NP_CloseInput = FALSE`, and
  `NP_CloseOutput = FALSE` as native `rom/dos/createproc.c` does, so a
  `CreateProc()` child starts with `pr_CurrentDir = 0` and
  `PRF_FREECURRDIR = 0`. In `CreateNewProc()`, `NP_CurrentDir` and `NP_HomeDir`
  transfer one hold for an owned handle, pass a `DupLock()` copy for a borrowed
  or unmarked lock handle passing the `FileLock` layout check while leaving the
  caller's slot intact, and refuse non-handles instead of passing them as native
  BPTRs (the child then gets no directory). `UnLock()` and
  `ACTION_FREE_LOCK` call `m68k_curdir_before_free()` (using `m68k_ts_find()`
  so foreign callers do not allocate task state) to detach the calling
  process's `pr_CurrentDir` to `BNULL` before freeing the last owned hold of a
  lock it installed via `CurrentDir()`; relative names after that detach
  resolve against the boot volume, and other processes are not detached. At
  process exit on `PRF_FREECURRDIR` processes, `m68k_home_done()` leaves a
  program-installed `pr_CurrentDir` for `DosEntry` only when
  `m68k_lock_take_owned()` consumes a live owned hold (detaching to `BNULL` if
  the lock was borrowed, unmarked, or its slot is missing, barring address
  reuse). A handler can return one lock structure for all shared locks on an
  object (RAM: does), so a lock the program takes a hold on can be one it was
  lent (a borrowed handle: the projected `pr_CurrentDir`, `GetProgramDir()`, a
  Workbench argument, a match level, a DevProc lock). Such a handle is marked
  lent (`handle_lent`) when the program takes its first hold, or when its
  lender hands it out again while the program holds it, and the last of the
  program's holds gives it back as borrowed; the lender giving it back
  (`m68k_lock_retire()`, `m68k_lock_native_freed()`) ends the mark. A lock a
  process gives up to the program (`m68k_lock_taken()`, for the exchanged-out
  current and program directory) is not lent. A slot that ends otherwise stays,
  borrowed, while `m68k_lock_in_use()` finds the lock in use: as `pr_HomeDir`
  or `pr_CurrentDir` of a process of the program (its main process or a child
  it started, until its end, never a native task that only ran the program's
  code; a current directory the program put in with `CurrentDir()` counts only
  when native DOS took the program's last hold, `m68k_bptr_drop_native()`), or
  as a Workbench argument not yet given back. Limit: a program that dereferences `pr_CurrentDir` as a `FileLock`
  (`BADDR(pr_CurrentDir)->fl_Volume`) reads outside guest memory, as with any
  lock handle
- **Dedup**: `shadow_create` and `sync_fields` look for an existing entry with the
  same native pointer and type, skipping `saved_addr_only` entries.

Hand-assigned type tags: 1 Window, 3 RastPort, 4 MsgPort, 5 Screen, 6 ViewPort,
9 DrawInfo pen table, 12 DosList copy, 13 font glyph block, 14 program-owned
RastPort twin, 17 ExecBase list, 18 ExAllControl, 19 port twin, 30 Layer, 31 BOOPSI object,
32 BOOPSI class, 33 BOOPSI label node, 34 DiskObject, 36 DevProc, 40 AreaInfo,
41 TmpRas, 42 TextAttr. The generated layouts are numbered 20–316 in table order
(`gen_shadow_layouts.py` reserves 0–19), so the hand-assigned tags from 30 up
share their numbers with generated layouts (30 is also `AppWindowDropZoneMsg`,
31 `AreaInfo`, 32 `AssignList`, 33 `BadBlockBlock`, 34 `BadBlockEntry`, 36
`BitMapHeader`, 40 `BootNode`, 41 `Border`, 42 `CDInfo`). Lookups by address
are unaffected; the dedup by `(native_ptr, type)` would only be confused if the
same native object were registered under both. No hand-assigned tag may share
the number of a layout whose entries a thunk tells by their type: `BitMap` (35,
`FreeBitMap`), `Task` (258) and `MsgPort` (193, the Process and its port).

### Recursive Sub-Shadows

`M68KFieldMap.sub_layout` allows `sync_fields` to create and sync a pointee
recursively, but every generated layout sets `sub_layout = NULL`, so an SF_PTR
field is either an already registered shadow or 0. The embedded structures a
program needs are wired by hand: `setup_window_shadow()` (RPort, WLayer,
UserPort, WScreen), `open_screen()` and `m68k_screen_extras()` (ViewPort,
RastPort, ColorMap, BitMap), `m68k_drawinfo_extras()` (pens, font),
`m68k_textfont_extras()` (glyph data for programs that render text themselves),
`m68k_process_of()` (`pr_MsgPort`, CLI).

## Shadow Struct Layouts

`m68kemu_shadow_layouts.h` is generated and holds 297 layouts
(`SHADOW_GEN_LAYOUT_COUNT`) with 3,163 field mappings; on a 64-bit target 1,290
are `SF_PTR`, 574 `SF_LONG`, 751 `SF_WORD` and 548 `SF_BYTE`. Only the m68k
offsets are numbers. Each row is `SHADOW_FIELD(m68k offset, m68k size, Struct,
member)`, and the compiler of the target fills in the native side: the offset by
`offsetof()`, and for a 4-byte field whether the native member has 8 bytes and
so is a pointer. A structure that embeds a `spinlock_t` (Library, Task,
MemHeader, MsgPort, SemaphoreRequest, SoftIntList, and whatever contains one of
them) thereby has the layout of the build. Format of the header comments: Name
(m68k size, field count).

### Most Thoroughly Mapped

| Struct | m68k | Fields | Domain |
|--------|------|--------|--------|
| GfxBase | 552B | 102 | graphics |
| ExecBase | 632B | 63 | exec |
| Screen | 346B | 62 | intuition |
| Process | 228B | 51 | exec |
| Preferences | 232B | 48 | intuition |
| Locale | 168B | 42 | locale |
| ConUnit | 296B | 42 | devices, dedicated one-way copy for console units |
| MonitorSpec | 160B | 41 | graphics |
| PrtInfo | 128B | 37 | devices |
| PrinterData | 6842B | 31 | devices |
| ColorTextFont | 96B | 29 | graphics |
| Task | 92B | 23 | exec |

### Complete List

The full list is the `shadow_gen_layouts[]` table at the end of
`m68kemu_shadow_layouts.h`.

### Missing Structs

`m68k_offsets.txt` describes 298 structs in 3,318 field lines. 3,163 of them name
a native member and are mapped. The other 155 include the six of
**RegionRectangle**, the one struct without a layout.

The program owns `tc_TrapData`, `tc_TrapCode` and `tc_UserData` in its Task and
Process shadows, and `TaskTrapCode` in its ExecBase. These fields have no
layout rows. `shadow_init_execbase()` sets `TaskTrapCode` and the root
Process's `tc_TrapCode` to the fault stub and clears the root's
`tc_TrapData` and `tc_UserData` explicitly. `m68k_process_of()` and
`shadow_create()` set `tc_TrapCode` when they create a Task or Process
shadow. The native fields belong to AROS and m68kemu.

`TaskTrapAlloc` in ExecBase and `tc_TrapAlloc` and `tc_TrapAble` in Task
and Process also have no layout rows. On native tasks with `TF_ETASK`,
the two Task fields share storage with the native `ETask *`.
`shadow_init_execbase()` sets the 68k ExecBase and root Process masks to
`0x8000` (trap 15 taken) and clears the root's `tc_TrapAble`. Both creation
paths for other Task and Process shadows start with the same values.
`AddTask()` takes the current `TaskTrapAlloc` from the 68k ExecBase and clears
`tc_TrapAble` before registering the task.
The manual `AllocTrap` (-342) and `FreeTrap` (-348) thunks change only the
calling task's 68k mask. A negative allocation request takes the highest free
trap, so `AllocTrap(-1)` first returns 14 when the mask is `0x8000`, including
for an AddTask runner created with that mask. Native AROS chooses the lowest free trap.
Allocation requests of 16 or above return -1. Freeing a number outside
0 to 15 has no effect, and freeing 15 clears its initial reservation.
Trap dispatch does not consult the mask.

## 68k Libraries and Relocations

### Loading a Program

`RunHunk()` receives a seglist that `LoadSeg()` relocated to its host addresses.
`M68KEmu_LoadHunks()` copies each segment into containment, laid out as
`LoadSeg()` does (`ULONG size`, `BPTR next`, data), links the segments, and
re-applies the relocations that dos kept with the seglist:
`GetSegListInfo(GSLI_68KRELOCS)` returns a `struct HunkRelocTable` of
`struct HunkRelocGroup { hrg_Hunk, hrg_Target, hrg_Kind, hrg_Count, hrg_Offsets }`
(`compiler/include/dos/doshunks.h`), one group per relocation block and target
hunk of the file. For each offset the original value is recovered from the
host-relocated longword and re-based on the containment address of the target
hunk; `HUNKRELOC_ABS`, `HUNKRELOC_REL` (relative to the longword) and
`HUNKRELOC_BASE` (relative to the holding hunk) are handled. A table whose
`hrt_Groups` is `0xFFFFFFFF` means dos could not keep the list; loading fails with
a message, as it does for a group or offset that points outside the segments.

The same copy asks for `GetSegListInfo(GSLI_68KHUNKMEM)` to get DOS's
`HunkMemTable` of memory requirements in seglist order. Chip hunks must fit
below `M68KEMU_CHIP_END` and Fast hunks must fit in Fast RAM. If a required
region is full, the copy fails and gives back the blocks already placed.
A missing table or a count that differs from the chain uses the default
Fast-first heap policy. The common copy serves `RunHunk()`, guest
`LoadSeg()`/`NewLoadSeg()` and child creation from a native seglist.

`RunFile()` and the 68k library loader use `M68KEmu_LoadHunksFromMemory()`
instead, a hunk file parser: `HUNK_HEADER` with resident names skipped, at most
100 hunks, memory requirement bits 30/31 (Chip, Fast, or an explicit requirement
longword) honoured with a fallback to any memory; `HUNK_CODE`, `HUNK_DATA`,
`HUNK_BSS`, `HUNK_RELOC32`, `HUNK_RELOC32SHORT`, `HUNK_DREL32`, `HUNK_RELRELOC32`
(16-bit forms padded to a longword), `HUNK_SYMBOL`, `HUNK_DEBUG` and `HUNK_NAME`
(skipped), `HUNK_END`. Any other block type fails the load with "hunk file: block
type N is not supported". `ctx->load_lo/load_hi` record the span of the file.

`M68KEmu_AutoOpenLibs()` then scans the heap for the C startup pattern (N zero
longwords followed by N consecutive `".library"` names, up to 16) and fills the
slots with fake bases.

### dos.library Integration

`rom/dos/runcommand.c` and `rom/dos/createnewproc.c` ask
`GetSegListInfo(GSLI_68KHUNK)` whether a seglist is a hunk file and, if so, open
`m68kemu.library` and call `RunHunk()` instead of jumping into the segment.

### 68k Libraries from Disk

`M68KEmu_LoadM68KLibrary()` (`m68kemu_m68klib.c`) is the last resort of
`OpenLibrary()`. It looks for a hunk file (magic `0x3F3` checked, so native
libraries in `LIBS:` are never mistaken) in `LIBS68K:`, `SYS:Libs68k/`,
`LIBS:m68k/` and `LIBS:`, or at the given path; a probe for an optional library
sets `pr_WindowPtr = -1` so no requester appears. Then:

1. Loads the hunks and scans every hunk for `RTC_MATCHWORD` (0x4AFC) whose
   `rt_MatchTag` points back at itself
2. Requires `RTF_AUTOINIT`; a Resident with an init function is reported as
   "not M68K_RTF_AUTOINIT, not supported yet"
3. Reads the init table (`dataSize`, `funcTable`, `dataInit`, `initFunc`); the
   function table may hold absolute longwords or, starting with the word -1,
   word offsets from the table (up to 1000 entries)
4. Allocates `jt_size + max(dataSize, 34)` bytes from the heap and builds a
   `JMP abs.l` jump table (`M68K_JT_SLOT_SIZE` 6 bytes per vector): m68k-to-m68k
   calls run without traps
5. Fills the `Library` node (`ln_Type`, `ln_Name`, flags, `lib_NegSize`,
   `lib_PosSize`, `lib_Version`, `lib_IdString`) and runs the `InitStruct()` table
   (`m68k_init_struct`, exec's command byte format)
6. Arranges, through `ts->tail_pc`, for the library's init function and then
   its Open vector (-6) to run as 68k code when `OpenLibrary` returns to the
   caller, with the caller's A6 kept and the Open result as the OpenLibrary
   result. A later `OpenLibrary` of the same name runs only the Open vector
   (`m68klibs[].reopen`) after checking `lib_Version` against the requested one.

Disk-loaded libraries and libraries registered with `AddLibrary()` share a
per-program table (`ctx->m68klibs`). Its first 16 records are allocated on
demand, and capacity doubles as needed up to the 16-bit count limit. A manual
Resident reserves a slot across its init so nested registrations cannot take
it. Growth moves only the host records. The library bases and reopen stubs
stay at their original guest addresses. The table is freed at context teardown.

## Device I/O Path

Device I/O lives in `m68kemu_devices.c`. The program's `IORequest` stays in its
memory in 68k layout (its own allocation, or the one `CreateIORequest` makes
there, of the size asked for); a native twin is kept in `ctx->ioreqs[64]`
(`struct M68KIoMap { m68k, native, kind, refused, pending, queued, result_pending,
waiting, waiters, draining, close_deferred, lost_process_port, retry_reply_port,
private_clip, submitter, departed, ownport, audio_owner, copy_owner, open_device, open_unit,
console_window, console_window_addr }`).
For a submission, `io_prepare()` reads `io_Command` and checks it against
the device kind saved at open. For commands that pass, `io_in()` copies
`io_Flags` and, according to the kind, `tr_time`, the `IOAudio` fields or
`io_Actual/io_Length/io_Data/io_Offset`. `IND_SETTHRESH` and
`IND_SETPERIOD` of `input.device` carry `tr_time` too. The native
`io_Error` starts at zero, since `input.device` leaves it alone for
several commands. After the call `m68k_ioreq_out()` copies back
`io_Error`, `io_Flags` and the count, time or audio key and length, plus
the offset and any clip ID for clipboard requests. A runner stopped
during native `DoIO()` or `WaitIO()`
skips the result copy on return and clears pending on the matching binding.
Before releasing the program lock for native `DoIO()`, the bridge sets
`IOF_QUICK` and clears the node type. A peer closing the device then sees
no abortable operation left over from an earlier quick completion.
After an asynchronous submission the bridge copies `io_Flags` back at
once, so the program sees that a request the device kept was not quick.

`console.device` types a read `NT_MESSAGE` before it links the request
to its queue, and an abort in between would unlink a node that is on no
list. For a synchronous console read the bridge calls the device's
`BeginIO()` before it releases the program lock, then waits.

For an `IOStdReq`, a device that rejects a command by setting only
`io_Error` leaves the program's count intact. If the device sets
`io_Actual` even on error, the program receives that value. A local
refusal leaves the count alone and posts a reply unless the call is quick.

For `clipboard.device`, the open and each copy use a native `IOClipReq`.
The bridge transfers `io_Offset` at byte 44 in both directions. For the
signed `io_ClipID` at byte 48, it checks each request's own `mn_Length`
(big-endian word at byte 18). If the length is zero or at least 52
and the first 52 bytes fit in program memory, `io_prepare()` reads the ID and
`m68k_ioreq_out()` writes it back.

For a nonzero length below 52 or when the first 52 bytes do not
fit, the bridge never accesses the ID in program memory. The native twin
starts with ID zero and keeps the device's ID across commands
(`private_clip`). An ID left by a full request at the same address does
not count. Before the next command, the bridge changes a private ID of -1
to zero. Use the same request for the whole transaction and reset the
offset before starting another one. A separate copy has its own twin.
A copy that holds a live private ID is never evicted.

`SendIO()` and `BeginIO()` release the program lock while the native
clipboard device runs, because it can wait for the unit that another
task of the program holds between commands. The slot is marked
`draining` meanwhile, so nothing reuses it, a close waits for it and
`CheckIO()` reports it unfinished. `WaitIO()` returns at once from a
quick request, as Exec does, and leaves the result to the submitter.

On an accepted clipboard command, the first copy-out returns the fields
with `io_Actual`, including on error, quick completion or collection after
`AbortIO()`. It clears `pending` and `result_pending`. After `CheckIO()`
publishes the result, the reply remains queued but collecting it leaves
the program's new field values alone.

With a full request, a zero ID starts a write or read. The program
keeps the returned ID and offset across chunks. `CMD_UPDATE` ends a write
with ID -1. Reset both fields to zero before reading and continue through
the zero-byte read that ends the read with ID -1. `CBD_CURRENTREADID` and
`CBD_CURRENTWRITEID` both return the native unit's write ID on this device.

For `console.device` units 0, 1 and 3, `io_Data` must identify a Window
mapped in this program. After acquiring the request slot, open looks
up a manual or generated Window entry in the program's shadow table.
The native device gets the native Window. The program keeps its original
address. Missing or wrong-type entries and the DOS -1 sentinel fail with
`IOERR_OPENFAIL`. The native device rejects unsupported unit numbers.
Unit -1 ignores the payload and returns -1 in `io_Unit`.
Window units read and write ordinary byte buffers,
including on a copy of the opened request.

On a window unit, `io_Unit` points to a 296-byte public `ConUnit` in
program memory. The open saves this address in `open_unit` until native
close. A copied request shares it. If allocation fails the bridge closes
the native unit and fails the open.
`m68k_console_unit_out()` in `m68kemu_shadow.c` writes
the program's Window address, both axes of the cursor, grid limits,
cell size, raster origin and extent, minimum shrink and character
cursor, plus tab stops, mask, pens, draw mode, minterms, algorithmic
style, text flags and metrics, modes and raw event bits. It clears
`cu_MP` (no public reply port here), `cu_KeyMapStruct` and `cu_Font`
(no converted pointer tables or font), and the obsolete fields.
Some native fields, including the text metrics, can themselves be zero.

The bridge refreshes the copy on open, when native console writes
return even before reply collection, and on request copy-out. This
includes a `CheckIO` that finds a completed submission, a `WaitIO`
that copies out a result and message collection. Polling an idle or
unfinished request leaves the copy alone. Window synchronization on
`GetMsg`, `WaitPort`, `Wait`, `Delay` and `WaitTOF` refreshes all open
units. Each iteration of the `WaitSelect` loop refreshes them too.
`Wait` also refreshes after waking. A native resize can still finish
after a refresh.

`CloseWindow` drains the console units bound to the native Window
before the existing UserPort and menu cleanup. The bridge collects
copies before their open. If a peer closes a request while the program
lock is released, the scan starts again. Reusing both request addresses
on another Window leaves that open alone. `CloseWindow` rechecks the
Window mapping before native close. A later `CloseDevice` on an
unmapped request does nothing.

`FreeSysRequest` drains the requester window's units and checks the
mapping again. It then detaches device requests from the window's
`UserPort` as `CloseWindow` does, before unlinking the texts or freeing
the requester. At program exit, device cleanup runs first. If a surviving
unit still names a tracked system requester or a request still replies
to its port, its Window and borrowed texts stay allocated.

For `WM_CLOSE`, `WM_ICONIFY` and `OM_DISPOSE` in `do_method`, direct
`DisposeObject` and independent superclass disposal, the bridge looks
for `window.class` in the public class chain. It asks that class for
`WINDOW_Window` directly, bypassing any program subclass for this query
only. It drains the returned Window before dispatch and again when a
program dispatcher forwards the method to its superclass. A dispatcher
can open another unit in between. A refused superclass disposal leaves
the object and Window mapped for the caller. If a peer closes
the Window during disposal, the bridge can still destroy the object.
It checks for a replacement Window and drains it first. After the units,
`m68k_window_detach()` detaches device requests from the window's own
`UserPort`. The native close deletes whatever port the Window still has.
Before the native class runs, the bridge therefore takes the Window off
a port the program made or another mapped window uses, and replies its
input there. Requests that name such a port keep it. Window mappings
remain available to a program dispatcher until the superclass returns.
If the Window is gone by then, the bridge frees its mappings and the
copy of its port before the dispatcher goes on.

`OpenDevice()` takes no command payload from the program for clipboard,
trackdisk or keyboard. On both the opened request and its copies,
`DoIO()`, `SendIO()` and the device's `BeginIO()` refuse the
commands listed under [Known Bugs and Limitations](#known-bugs-and-limitations)
before `io_in()`. A copy inherits its owner's device kind. Its own native
message carries the reply to the port selected for the copy.

On a local refusal the bridge leaves the program's hook, interrupt or
clipboard post port alone. The `refused` flag keeps completion from
copying an old count, clipboard offset or clip ID out of the twin.
Only `io_Error`, `io_Flags` and the message type are updated. The error is
`IOERR_NOCMD` for unsupported commands and `IOERR_BADLENGTH` for the
console key map commands and for clipboard ID queries without a result
field.
`DoIO()` returns the error immediately. `SendIO()` posts a reply.
`BeginIO()` preserves the supplied flags and replies unless `IOF_QUICK`
is set. `CheckIO()` reports completion without consuming the reply.
`WaitIO()`, `GetMsg()` or the normal close or exit drain can collect it.
An unread refusal follows the same reuse rule as any completed non-audio
reply, including on a private queue.

The main task and 68k children drain eligible async submissions as they
leave. The drain checks both native reply destinations for the embedded
Process port, including submissions by peers. It can remove a start
reply from that port and leave the final reply queued for a different
signaling task. The slot stays marked across lock drops. The drain
checks the native binding and the in-range program address before
writing audio completion fields without starting Paula. The drain itself
leaves non-audio completion fields alone at task exit and teardown, while
`CloseDevice()` writes them back to the 68k request. The program must keep
the request allocation and buffers live through completion and must not
reuse the address during the drain.

`CloseDevice()`, task exit and teardown cap the completion poll per request
at 50 one-tick delays. If neither reply names the departing Process port,
task exit skips requests on private queues and requests whose final reply
port signals another task. On timeout it can disarm a reply port outside
the Process that signals the departing task. Total cleanup time can be
longer. Input handler commands can leave a reply type on an unlinked
message. Automatic cleanup leaves a possible handler reply and its request in
place. Only the port of a departing Process is given up, as described below:
a handler reply that is found on its list moves with its type. DOS could
otherwise take it for a packet when it closes a stream during exit.

Non-audio `CloseDevice()` polls within a shared 50 one-tick delay bound.
When `waiting`, `waiters` or `draining` is nonzero at entry, it aborts under the
unit rule (`DEV_TIMER` or `io_Unit != NULL`, excluding a possibly linked
input handler reply) if the request has not completed, with the program
lock still held, sets `close_deferred`, and waits for the mark to clear so
a waiting `WaitIO()` or `DoIO()` caller can collect the reply. The mark
poll sends that abort once; a drain that follows can abort again. If only
late waiters remain, `close_deferred` is set as well. After handler removal and each
delay it rechecks the native request and program address. If no mark is
set and the request is still in flight (`queued` and incomplete), close
sets `close_deferred` and runs `io_drain_bounded()` with the program lock
released within the same 50-tick bound: it aborts when the device has a
unit (`DEV_TIMER` or `io_Unit != NULL`), polls completion, collects the
reply, writes the completion fields the device kind carries (`io_Error`
and `io_Flags`, `io_Actual` or the time of a timer request,
`io_Offset` and any `io_ClipID` for clipboard requests, and
`NT_FREEMSG` in `ln_Type`) back to the 68k request, and closes the device
immediately so native units such as `console.device` dispose while
resources like the program's window are still open. If a peer marks the
slot `waiting` or `draining` or enters a wait during the drain lock drop, close returns to
the mark poll within the same bound instead of deferring immediately.
Close defers only when the request does not complete within the bound,
when a waiter or a `waiting` or `draining` mark present at entry or appearing during
the drain does not clear within the bound, when an input handler reply
may be linked, or on a binding retained on a departed Process port
(`lost_process_port`, in which case the drain returns without calling
`WaitIO()` on the lost port). On a close-drain timeout `m->submitter`
stays set so a later exit of the submitting task still recognizes the
request, can disarm its reply port and can hold child storage. A close
that defers past the bound stays deferred until the program retries
`CloseDevice()` after completion and mark clearance (while the binding is
still usable) or until context teardown; `GetMsg()` and `WaitIO()` do not
close a deferred binding implicitly. For `audio.device` a close defers at
once while a waiter remains. A deferred binding refuses new
submissions, and a deferred audio open is skipped when looking for the
owner of a submitted copy. Native audio close can use a current-task
queue for its close command; if the queue is needed and allocation fails,
close defers.

A program can copy an opened non-audio request byte for byte and submit the
copy. When `BeginIO`, `DoIO` or `SendIO` finds no binding for the address and
its `io_Device` and `io_Unit` equal those `OpenDevice` wrote into one of the
program's open requests (`DEV_STD`, `DEV_TIMER`, `DEV_INPUT`, `DEV_CONSOLE`,
`DEV_KEYBOARD`, `DEV_TRACKDISK` or `DEV_CLIPBOARD`) whose close is not
deferred, the copy gets a binding of its own
(`copy_owner` names the open): a native request of the open's size with the
open's native `io_Device` and `io_Unit`, and a reply port chosen as
`OpenDevice` chooses one. An audio copy is bound by its allocation key
instead; any other unbound request is refused.
`CheckIO`, `WaitIO` and `AbortIO` find the copy by its address like any
other binding. The slot saves the published device base and unit handle at
open. Overwriting the original program fields cannot change a match.
`OpenDevice()` fails if a non-null unit gets no handle.
The opening address stays bound until close. Opening again there fails,
and submitting another device's copy at that address uses the original
binding. `CloseDevice()` on a copy does nothing.

Copies cannot distinguish equal opens. When an open closes, a surviving
open of the same kind with the same native device and unit inherits its
copies, outstanding work and unread replies intact. A handler installed
through a copy follows that rule even after the copy is freed. A handler
installed directly stays with its own open. The last matching open collects
each remaining copy within a separate drain bound. A stalled copy defers
close and blocks new work on the closing open. An open made later can
still inherit it. The copy can resume work unless it lost its Process port.
Close publishes the completion fields of a reply it collects but never
repeats a completed copy-out to an old frame.

After the last waiter returns, a completed copy can be deleted with
`DeleteIORequest()`, replaced by an open at the same address or rebound
on submission. Deletion frees the
native request and any private queue before the thunk frees the program
block by its message length. A busy copy stays bound and logs that the
request is in use. Direct `FreeMem()` does not release a slot. Rebinding
selects the new open and obtains its request and port before dropping
the old reply or saved result. No match or allocation failure returns
`IOERR_NOCMD` from `DoIO()`. Asynchronous submission then posts nothing.
Teardown frees copies before opens.

A full table can evict an idle copy, except a clipboard copy with a live
private ID. An evicted copy answers `CheckIO()` with NULL until
resubmission. Unread replies and results owed to peers (`result_pending`)
are protected. Enough unclaimed results at different addresses can exhaust
the table and prevent new opens and copies until collection, release or
explicit reuse.

After the owner of the Process port exits, a surviving task's
`CloseDevice()` returns without closing a request retained on that
binding, even if the task supplies a new reply port. The device stays
open and the native request stays allocated. Submission, polling,
waiting and Exec-side abort also refuse that binding. The device
vector can still reach native abort. When the context is freed, its
mapping table is freed with it. The native request can remain with
its reply destination still set, and any bridge-owned reply queue for
it remains allocated. DOS frees the Process with its port, so the request
must not reply there. Each native request is allocated with room for a port
behind it. At the end of `m68k_devices_task_end()` `io_leave_port()` makes that
port, which signals nobody, the reply port under `Disable()` and moves a reply
that is already on the old list. If a link of that list does not match before
the reply is found, the message keeps the old port. It does the same for the
start message of an audio write. The request is marked as lost in every case.
This covers the second of two Processes whose ports one request uses, and a
request that a peer sends during the exit. A lost copy can permanently defer
the last matching open's close and block submissions on that open and its
other copies.

A request a child leaves outstanding (a timed-out drain, a binding retained
on its Process port, or a queued submission task exit leaves in place, such
as one on a private queue, `PA_IGNORE` or peer-signaling port, input handler
request, or a slot with waiters or marked `waiting` or `draining`) holds only that child's
stack, owned code copy and owned seglist record on `ctx->held_children` until
those slots are collected, released or resubmitted after completion, or until
context teardown; in-flight requests of other tasks do not hold back an
exiting child's storage. An unread local refusal on a private or peer
port can also retain child storage. Collection can still write the
program's request, even though no native device holds its data pointer.
At teardown, if a stuck request, a retained Process
binding or a retained engine domain (`ctx->eng_kept`) keeps the program arena
allocated, the child's 68k blocks stay untouched in that arena while its
native seglist record and child record are freed.
A native child's exit hook clears its
registry slot and releases its context reference. The last release can
run context cleanup.

For a pending `timer.device` request, `WaitIO()` uses the same sleep and
interrupt dispatch as Exec `Wait()`. It checks the exact request before
sleeping and after each wake. It includes a caller-owned signal port's bit
and probes at least every 20 ms of scheduled sleep, since even a live port
can be disarmed. Native `WaitIO()` removes only that reply. If other messages
remain on the port, the bridge restores a consumed reply signal. A nested
`WaitIO()` on the marked timer returns `IOERR_NOCMD`. Submissions cannot
reuse the slot. If a program `GetMsg()` takes the reply first, it clears the
`queued` mark and leaves the slot hold for the waiter.
Quick or completed requests need no sleep. Without a current CPU, a usable
private timer or a reply port, or with a recursive lock hold, the native
path remains in use. A fault or removal ends service without abandoning
the request. If the Process port is lost during service, the waiter returns
`IOERR_NOCMD` and leaves the binding retained without touching the port.

Timer `DoIO()` sets the flags to `IOF_QUICK`, clears the message type and
calls `BeginIO()` once under the program lock. A quick command returns
directly. Otherwise the request is pending for `AbortIO()`, marked `queued`
until its reply is off the port, and uses the same serviced wait. Its native fallback collects with `WaitIO()`.

Synchronous audio `DoIO()` uses the request's existing destination,
which can fail to wake the caller if it signals another task or has
been disarmed. Native Paula, abort, synchronous I/O and close calls,
input handler removal and reacquisition of the program lock can outlast
the cleanup poll.

A request with a NULL guest reply port owns a private native queue. During
`OpenDevice`, `DoIO` or native close, the queue can wake the current native caller on
`SIGB_M68KEMU`. Otherwise it stays in `PA_IGNORE` mode without a task owner.
For asynchronous replies, `WaitIO` checks completion with the guest lock
released, obtains the lock and calls native `WaitIO` to remove the
completed reply. `DoIO()` does the same after `BeginIO()`. `GetMsg()` runs
under the same lock and marks a reply that it takes from under a waiter as
free, so a waiter returns the result without removing the node again. It does
so for a `draining` request too, because a waiter can still come in then. A
waiter marks the reply that it collects in the same way for a second waiter,
except on `audio.device`, see the limitations. The result has then been
copied out, or `result_pending` is set because that waiter was stopped. If
a late waiter finds the free mark and no result left, it does not write to
the program's request: the program can already have prepared the next
command there. In three other cases it still writes the native fields there,
except on `audio.device` and `timer.device`: if only `CheckIO()` has copied
the result out and the reply was still on the port, if another task's new
`DoIO()` is inside `BeginIO()` with the quick flag set, and if the Process
port was lost during the wait. On `clipboard.device` a late `DoIO()` does so
too, because it sets `result_pending` itself. A late `WaitIO()` there writes
only if the request is refused, `pending` or `result_pending`.
A device can also leave the node of a quick `DoIO()` free. Its result is
copied out if `submitter` shows that no other task has sent a command since.
A `timer.device` request is never marked free there. Its `queued` mark tells
the waiter if the reply is still on the port, and its result is copied out
only if it is still `pending` or from a quick `DoIO()`. The native
`AbortIO()` of a request that the timer has replied loops until the node
has the type `NT_REPLYMSG`, and it can run without the program lock after
another task has collected the reply. If
the Process port is lost in between, the waiter leaves the reply on the port
behind the request.

The first collector clears `waiting`. The separate count `waiters` keeps
the slot, native request and child storage in place until the last
`WaitIO()` or `DoIO()` caller leaves. `submitter` stays set as long,
also on `audio.device`, so a child that has taken its own result still
takes the hold when it exits. The last caller clears it, see the limitations.
At the end of a task no slot keeps its address. A child leaves only a hold:
`departed` has the address from `m68k_devices_task_end()` until
`m68k_devices_take_hold()`, which clears it and `submitter`. A task that takes
no hold, such as one made with `AddTask()`, leaves nothing.
The program can still send the same
request again at that address, but not with another reply port: the late
waiter still uses the first one, and the program could delete it. A waiter that finds a different program
address returns `IOERR_NOCMD` without collecting the other request.

If the Process that owns the reply port exits while such a caller is still
inside, a collected request is not lost. On `timer.device` that is a request
that is complete and not queued. Elsewhere it must also have the native type
`NT_FREEMSG`. Only a running input handler control can look the same. It is
told apart by its `waiting` mark, which a late caller leaves alone. `WaitIO()`
sets the free type when it takes the reply, and `GetMsg()` when it takes the
reply from under a caller. `DoIO()` and a quick `BeginIO()` set it when the
command is done. A `WaitIO()` that finds no reply leaves the type and the
`waiting` mark alone, except on `audio.device` and `timer.device`, because
another task's `DoIO()` can still be inside the device.

The request gives up the port and refuses submissions until the last caller
returns. The child's storage is held until then. After that the request can
be closed. It can also be sent again with a live reply port, except an
`audio.device` open, which must be closed and opened again. These requests
still become lost while a caller is inside:
- a request that is queued, also with an unread reply on the port;
- a request with another node type, except on `timer.device`, because a
  `DoIO()` can still be inside the device;
- an input handler control while it runs;
- an `audio.device` request that Paula is being attached to or freed from, which
  has it marked `draining`;
- an `audio.device` request with a write message port, unless that port and
  the reply port are both the child's.

`timer.device` lets no second caller in while one waits. There the child can
only take the reply of another task's `WaitIO()` or `DoIO()` with `GetMsg()`.

On an idle open or bound copy, `WaitIO()` returns the program's signed `io_Error` at
once. This also applies after collection with `GetMsg()` or `WaitIO()`.
An idle `CheckIO()` returns the address without overwriting fields prepared
for the next submission. A local refusal has already copied out its error,
so draining its reply at task exit leaves no result to publish.
A non-audio task-exit drain or a stopped non-audio waiter can collect the
reply without copying out the result. The slot then has `result_pending`
set. A surviving task's `WaitIO()` copies the native result and returns
its error without another removal, even when a stopped timer `DoIO()`
left the node typed `NT_REPLYMSG`. Copy-out (including through `CheckIO()`)
clears the mark, and collecting that reply later does not set it again.
A new submission discards the previous result.
If a stopped waiter skips copy-out on an original audio request,
`result_pending` preserves the native error for later waits until reuse.
These waits leave the program fields and Paula state alone.

Reopening `input.device` can leave a handler command and an unlinked
`NT_REPLYMSG` on the native request. Both opens and copies stay marked `waiting`
while a handler control releases the program lock. During that interval,
before the control posts its reply, a peer's `CheckIO()` returns NULL and
its `WaitIO()` returns `IOERR_NOCMD`. A non-quick handler control sets
`queued` before posting its reply. `CheckIO()` can clear `pending` while
`queued` still reserves the reply for collection. A completed handler
reply alone does not retain the program arena.

Native `SendIO()` resets the type without removing the previous reply.
A program's `Remove()` on its own request does not collect the native twin.
To avoid linking it twice, the bridge retires a completed main reply
before resubmitting the request. Explicit close, drain and disposal
of a completed non-audio copy use the same removal rule. `io_unlink_reply()` checks
membership from the live port's current head under Exec queue protection.
It never follows stale links from a removed node or an earlier list.
The search examines at most 4096 nodes. If it cannot reach the reply or
the end, the bridge keeps the binding and reply. `DoIO()` returns
`IOERR_NOCMD`, `SendIO()` and `BeginIO()` post nothing, and automatic
collection, deletion or close cannot free the request. Collect the old
reply before retrying. The bound also covers a cycle on a shared port.
Only a queued completion can take that path. An ordinary submission adds
no lock, allocation or table scan. A port in program memory has a separate
native list. Rebuilding the program list alone does not clear the twin.

The program can submit another write on the opened audio request after
`CheckIO()` reports completion or the port signals the reply. If an
`ADCMD_ALLOCATE` or `ADCMD_FREE` result is still pending, the bridge logs
once per refused submission and keeps the reply.
`CheckIO()`, `WaitIO()` or `GetMsg()` applies the result to Paula.
An audio copy still requires collection of its final reply before reuse.

Before freeing a port owned through `CreateMsgPort()`, deletion detaches
completed non-audio replies and releases idle bindings, including both
reply destinations of idle audio requests. Unpublished results stay
available to a peer. A waiter, drain, lost binding, active operation,
outstanding audio request or unread audio start message on that port
prevents deletion. A refused `DeleteMsgPort()` logs once per call. The
port and signal remain allocated until the program retries successfully.
A search that reaches its limit can leave earlier replies collected.

For a private UserPort, `CloseWindow()` detaches device requests and drops
the port copy before Intuition drains and deletes the native port.
A failed detach leaves the window open and logs the refusal.
`ModifyIDCMP(window, 0)` also logs a failed detach and returns false.
On a program-opened window, a program port or a port still shared with
another window survives either operation with its device bindings intact.
The bridge strips the window's messages in one linear pass over the
queue under `Disable()`. It replies after `Enable()`. A long queue can
therefore delay interrupts. For windows the program did not open itself,
clear a shared `UserPort` before closing the window.
Programs must serialize collection, replace stale port addresses before reuse and
keep other foreign destinations alive. The bridge cannot observe a port
freed outside these paths or collection by an independent native consumer.

`OpenDevice` does not follow a non-zero `mn_ReplyPort` that is not 34 bytes
inside the program's memory: a program may store the port only after the
open, and the field can hold stale bytes until then. Such a request gets the
private queue too, marked `retry_reply_port`, and the next submission that
finds a port in the program's memory moves the request to it and frees the
private queue.

Non-audio copies resolve the program port on every submission, switching
between a private queue and a program port in either direction. A failed
allocation preserves the previous binding. Port twins use `PA_SIGNAL` on
the task that creates the twin. They do not inherit the program's port
action or signal task, so a parent waiting for a child's signal can miss it.

`io_in()` leaves `mn_ReplyPort` alone. For non-audio opens, `BeginIO`,
`DoIO` and `SendIO` use `io_submit_map()` to call
`io_refresh_reply_port()`. If the request started with a program port or
has `retry_reply_port` set, the bridge resolves `mn_ReplyPort` again with
`m68k_port_twin()` once `pending` is clear and `CheckIO()` reports completion.
Asynchronous dispatch sets `pending`. Copy-out or collection by a stopped
waiter clears it. A port the program set since, or a
new port built where a freed one was (whose old twin is disarmed), then gets
the reply. A request opened with a zero port keeps its private queue.
A zero or out-of-range program port or a failed lookup leaves a live
destination unchanged. After deletion or window detach, an open with
no usable destination gets a private queue on its next submission and
retries the program port on later submissions. Allocation failure leaves
the request unsubmitted. Audio copies use `audio_copy_reply_port()`.
An audio original normally keeps its open port. After losing a Process
port on task exit it can require close and reopen.

`io_close_ready()` handles the bounded non-audio wait and collection.
Only a successful return lets the caller close and release the open.

Audio `DoIO()` holds a waiting mark through collection and any result
copy. Paula copy-out uses the other mark when it is available, so
it can finish if a peer clears its own mark first. Both audio abort
entry points can abort a pending, incomplete native operation on a
copy marked by a waiter. Exec-side abort skips an audio copy marked
for draining. The device vector keeps its existing pending-request check.
`CheckIO()` leaves native results on a marked copy for the task that
holds the mark. Audio close leaves a marked copy bound, and keeps its
original open while any copy still belongs to it. A later close, release
or context teardown can collect the copy after the mark clears.

The native worker acknowledges startup, command handling and shutdown
independently of the program's reply port. The port still carries ordinary
I/O replies, including when its action is `PA_IGNORE`.
The first open fails if the device cannot register with `task.resource`.
If the first open fails after launching the worker, it waits for the worker's
self-removal notification and unregisters the hook before allowing expunge.
The last native close does the same.
While the last close refuses new commands, supported I/O completes with
`IOERR_ABORTED`. Native `AbortIO()` returns that error without changing the
target. Both 68k abort entry points still return zero.

Submitting a bound request or releasing an audio copy can poll a draining mark
at lock depth one for up to ten one-tick delays. The caller releases the
lock for each delay and checks both the native address and program
address after taking the lock again. At recursive depth or while a
waiting mark is set it refuses without polling. The poll count does not
bound lock reacquisition, Paula queue waits or native device calls.
`OpenDevice()` on a marked audio copy or a copy retained on a departing
Process port returns `IOERR_OPENFAIL` without
polling. It also fails if the address is bound when the slot search ends.

If another task holds a mark on an idle copy through the polling
budget, or a scan of a full table with a marked copy finds no reusable
slot, `SendIO()` and `BeginIO()` can refuse. For a valid, writable 68k
audio request without a shadow, a refusal sets `io_Error` to
`IOERR_UNITBUSY` if the same copy is still draining, with no waiter,
pending work, outstanding start message or queued final reply. If the
address is unbound, this applies when the binding was lost during the
retry or the table is still full with a marked copy. On refusal, D0 holds
the error when the bridge writes it, and zero otherwise. A refused quick
`BeginIO()` completes with that error in program memory. A refused
`SendIO()` or non-quick `BeginIO()` posts no reply, so a program that
waits only for that message can wait indefinitely. The bridge leaves
the fields alone if an older operation may still reply, close is deferred
on the copy or its owner, or the bridge detects that the address was rebound.
A refused `DoIO()` returns `IOERR_NOCMD` without changing
`io_Error`.

The refused operation has no native completion. With no mapping or a
binding retained on a departed Process port, `CheckIO()` returns zero
and `WaitIO()` returns `IOERR_NOCMD`. With
an idle mapped copy and no final native reply to remove, `WaitIO()`
returns the program request's `io_Error` under the lock, including
`IOERR_UNITBUSY` after a refusal. `CheckIO()` returns zero
while the copy stays marked and can return its address when the mark
clears. Neither reports a separate completion for the refused
operation. If the address names live native work, these calls can
observe that work.

An original audio request is visible before its Paula attachment
finishes, and submissions on it check the waiting and draining marks. An
already-dequeued native reply can be returned by a collector while
Paula work is still in progress. The program lock arbitrates between a
program's `GetMsg()` and the `WaitIO()` of a single waiter removing the same
reply, not between two waiters on an audio request. It does not do so either
for the reply of an `ADCMD_ALLOCATE` or `ADCMD_FREE`: Paula can release the
lock during the copy-out, before the collector has marked the reply free.
Another task's `WaitIO()`, or a `CloseDevice()` that was already waiting in
Paula, can then remove the node a second time, which can damage memory.
`WaitIO()` holds the binding across a release of the program lock so task
exit, teardown and close can leave it in place. It does not serialize
native collectors. Waiting for deferred native I/O can
still block when its reply port cannot wake the caller.
Reusing the same native address and program address
in the same slot can pass the identity check. The program must keep
its allocation live until `DeleteIORequest()` returns and serialize
deletion of it.
A live polling caller makes one release and one obtain across the wait and
collection. A recursive release can leave the program lock held. The bridge
classifies the lock release using the reply port under the lock and checks
the port again outside it. If a port is disarmed between those checks, the
remover can count a polling interval as an uncontrolled native wait.
When the poller sees the stop, it calls native `AbortIO()` once if the
request is eligible and still incomplete. The deadline for a native call
applies across the full plain release for this abort. The stopped poller
collects the reply under the lock. The bounded reply poll starts after any abort
returns. If the request is still incomplete at the locked sample after
50 one-tick delays, the poller detaches itself so the remover can return.
It keeps the binding marked and polls until it can collect the reply.
The program must keep the request and its buffers live throughout. Collection
clears pending if the mapping still matches, and a collected reply gets the
type `NT_FREEMSG`, except on `timer.device`. The
runner's `WaitIO()` thunk then skips copy-out.
`DeleteIORequest()` can poll a draining audio copy during release. After the
release attempt, it logs and refuses deletion if a native request is
still bound at that address, including a replacement bound during the wait.
A native sender can already have read the former wakeup
target when the bridge disarms a port.

Only devices in `known_devices[]` open: `timer.device`, `audio.device`,
`console.device`, `input.device`, `keyboard.device`, `gameport.device`,
`trackdisk.device`, `clipboard.device`. `OpenDevice()` requires a 32-byte
request header in program memory. A clipboard copy needs room for a
48-byte `IOStdReq`. It shares the unit with the open. It can exchange IDs
with the program only if 52 bytes fit and its own `mn_Length` is zero or
at least 52. Otherwise the ID stays in that copy's native request.
With a valid header, an unsupported name
fails with `IOERR_OPENFAIL` and the log message "`<device>` is not supported
for 68k programs yet".

On failure, D0 holds the error. The bridge writes only to valid, unbound
requests. It sets `io_Error` to the same error and clears `io_Device` and
`io_Unit` where the low-memory write guard allows.

```plain
m68k: CreateMsgPort()                     generated thunk → MsgPort shadow
m68k: CreateIORequest(port, size)         size bytes in containment, mn_ReplyPort and mn_Length set
m68k: OpenDevice(name, unit, io, flags)   reply port → native port (shadow or twin);
                                          native request of the right size (timerequest,
                                          IOAudio, IOClipReq or IOStdReq); native OpenDevice;
                                          io_Device := an m68k device base (16 vectors) whose
                                          BeginIO/AbortIO (and timer.device's AddTime, SubTime,
                                          CmpTime, ReadEClock, GetSysTime; console.device's
                                          RawKeyConvert) are thunks; io_Unit as a handle
                                          (ConUnit address or -1 for console)
m68k: DoIO / WaitIO                       DoIO retires a completed main reply and refreshes the
                                          reply port if idle. If io_prepare refuses the command,
                                          DoIO returns the refusal's error. Otherwise io_prepare
                                          calls io_in
                                          timer DoIO: BeginIO once, quick returns directly
                                          timer waits: service interrupts while pending
                                          lock released around the native wait,
                                          held again to collect the reply
                                          io_out unless stopped during the wait, the slot
                                          changed, or io_collect left the request to a peer
                                          (audio and timer: only if still pending, or after
                                          a quick timer DoIO; clipboard WaitIO: only if
                                          refused, pending or result_pending)
                                          WaitIO returns IOERR_NOCMD if unmapped, retained on
                                          a departed Process port or already waiting on a timer
                                          Idle open or copy returns the program's signed io_Error
                                          A peer gets the saved non-audio result after a task
                                          drain or stopped wait, without another removal
                                          After a stopped wait on an audio original, a peer
                                          gets the native error without audio copy-out
m68k: SendIO / BeginIO                    retire a completed main reply and refresh the port if idle
                                          io_prepare completes refusals with their error
                                          and replies unless quick. Accepted commands go
                                          through io_in and dispatch, io_out at once if quick
m68k: CheckIO                             zero if unmapped, unfinished, a marked audio copy,
                                          or retained on a departed Process port;
                                          otherwise returns the m68k request (io_out for
                                          non-idle non-audio requests or pending audio results)
m68k: AbortIO                             only for a request in flight; Exec skips draining audio
                                          copies and bindings retained on a departed Process port
                                          Returns zero even if native audio refuses the abort.
m68k: GetMsg(replyport)                   a replied request is recognised (m68k_ioreq_of) and io_out run
m68k: CloseDevice(io)                     ignores non-audio copies, moves them to an equal open
                                          or collects them before the last matching close
                                          aborts an in-flight non-audio request (including one
                                          with waiters or waiting/draining) when the device has a
                                          unit (or timer.device), polls completion and marks
                                          within one bound, writes back completion fields,
                                          collects the reply and closes immediately; defers only
                                          on timeout, an uncleared mark at entry or during drain,
                                          a linked input handler reply, or a retained Process
                                          binding. An audio original stays open if it still has
                                          copies after the close attempt
                                          The last native audio close waits for worker exit.
```

For `IND_ADDHANDLER` and `IND_REMHANDLER` the twin's `io_Data` stays null.
The bridge sends its own request pointing to its own native interrupt.
`IND_ADDHANDLER` installs a native input handler at the guest priority.
The input task tries the program lock and runs the handler on a dedicated
interpreter CPU and guest stack. The handler gets the guest event chain in
A0 and its data in A1, and returns the head in D0. It can call
`RawKeyConvert()` of console.device for that event and the default keymap,
and `Signal()` to wake a task of the program. `AllocMem()` and `AllocVec()`
allocate from the program heap. `FreeMem()` and `FreeVec()` can free
ordinary program memory. `PutMsg()` queues a 68k message to a port in
program memory, a `CreateMsgPort()` port owned by the program, or a native
twin of its port. The port must signal a task of the program on a bit
other than the emulator's private bit.
The instruction budget and the thunk boundary keep device
or library waits off the input task. If the lock is busy, the owner has
stopped, or the handler cannot finish, the chain passes through unchanged.

When a thunk calls Intuition with the program lock held, `DoSyncAction()`
can wait for input.device. The bridge passes any chain on immediately
if the owner is waiting on `SIGF_INTUITION` alone or is ready with that
wait mask and the signal pending. The event sent by `DoIO()` is on the owner's native
stack. A chain containing such an event also passes immediately, even
before the caller sleeps or after Intuition wakes it but before the reply.
This covers handlers above and below Intuition, including a chain with
`IECLASS_EVENT` / `IECODE_NEWACTIVE` from `ActivateWindow()`. The handler
misses that chain. There is no replay. Other deliverable chains, including
null events, still get a bid of up to 20 ms if the lock is busy.
If an earlier handler such as Commodities replaces the stack event before
the caller sleeps, the bid can start. The input task requests a wakeup
every 1 ms and passes the chain on as soon as it sees the Intuition wait.

After confirmed reuse, dispatch for handlers installed by the replacement
task uses that task's own running state.

The bridge projects up to 64 events, including raw-key history and the
scalar fields of pixel, tablet and new-tablet payloads. Opaque native
pointers stay on the native side. The entire returned chain is validated
before its links or fields are applied. A native event keeps the payload
address its owner gave it: when the handler returns it with the same kind
of payload, the scalar fields go into that payload. When the handler adds
a payload, drops it or changes its kind, the event is delivered as a copy
and the native event is left alone. Inserted events, copies and their
payloads are backed by native storage for the rest of the dispatch.
`IND_REMHANDLER`, `CloseDevice`, and task exit wait for the input task to
remove the handler before freeing that storage. `IND_WRITEEVENT` translates
only the `InputEvent` at `io_Data` and passes a null `ie_NextEvent`.

### IORequest Shadow Layouts

| Struct | m68k | AROS | Fields |
|--------|------|------|--------|
| IORequest | 32B | 72B | 12 |
| IOStdReq | 48B | 96B | 16 |
| timerequest | 40B | 80B | 14 |
| IOExtSer | 82B | 136B | 28 |
| IOExtPar | 62B | 112B | 21 |
| IOExtTD | 56B | 104B | 18 |
| IOAudio | 68B | 152B | 18 |
| IOClipReq | 52B | 96B | 17 |

### IDCMP Message Flow

Only the bridge's `OpenWindow` and `OpenWindowTagList` vectors mark
a Window entry as `program_window`. `OpenWindowTags` calls the latter.
A Window entry alone says nothing about who reads the port. System
requesters use native `SysReqHandler` and `window.class` uses native
`WM_HANDLEINPUT`. Their queues stay native, including a port shared
with a known native window. Workbench and screen ports are outside
this mechanism.

1. `window_userport_sync()` copies an Intuition port into a 34-byte MsgPort
   (type 4) at the address stored at Window offset 86. A program can instead
   store its own port there and call `ModifyIDCMP`. `window_userport_in()`
   attaches its native twin or a port from `CreateMsgPort`.
2. On return from graphics `WaitTOF` or DOS `Delay`, `idcmp_publish()`
   checks the calling task, the destination port and the empty program list.
   Under the same exclusion as Exec `GetMsg`, `idcmp_take()` takes only
   the native head. The reply port identifies Intuition and `IDCMPWindow`
   identifies the window. Conversion and replies run outside the port lock.
3. `imsg_to_m68k()` sets `mn_Length` to the 52 bytes of the copy, maps the
   reply port, window and gadget, copies mouse coordinates and timestamps
   and updates menu state. Outside publication it also copies the gadget
   and string state back.
   A classic requester's gadgets stay alive while a message naming them
   is being converted for publication or is still published. Publication
   leaves requesters and gadgets for the collection of the message.
   `idcmp_collected()` then ends the
   requester and copies the gadget and string state back, once, when
   `GetMsg` takes the copy or, if the program unlinked it itself, before
   its reply. The message entry records the program port address.
   `ml_addtail()` links the copy at port offset 20. If the copy or its
   reply port cannot be allocated, the native head is restored and an
   entry just made for the reply port is given back.
4. Publication leaves signals alone. `Wait`, `SetSignal` and `WaitPort`
   publish nothing. `WaitPort` returns a published copy without taking it.
   `GetMsg` unlinks and returns the copy first. For `GT_GetIMsg` the bridge
   puts the original back at the native head for GadTools to filter.
   A program can also unlink the copy itself. It must reply to input it
   takes. `ReplyMsg` replies natively and retires the mapping.
5. On private close the original goes back for Intuition's close drain.
   On disable or shared close the bridge clears the native `UserPort`,
   retires that window's linked copies and strips its input from the
   current queue. It deletes a private port before calling native
   `ModifyIDCMP(window, 0)`, which then sees a null port. Deleting an
   owned port or freeing a twin retires the publication before address
   reuse. Discarding a queued verify request clears its window, code
   and qualifier as in Intuition's close drain.

`OpenWindow`, `OpenWindowTagList` and system requester windows copy the native
`IDCMPFlags` to offset 82, including zero. The `ModifyIDCMP` thunk writes back
the resulting mask. A program can save the opening mask and restore it after
narrowing input without losing its port or signal bit if both masks are nonzero.

## Custom Chip and CIA Emulation

Accesses to `$DFF000-$DFFFFF` (`(addr & CUSTOM_MASK) == CUSTOM_BASE`, with
`CUSTOM_MASK = 0xFFFFF000`) are intercepted in `read8/read16/write8/write16` and
dispatched to `m68kemu_chipset.c` with word offset `reg = addr & 0xFFE` (offsets
`0x200-0xFFE` are not mirrored back to `0x000-0x1FE`). A custom byte read calls
`m68k_chipset_read16(ctx, addr & 0xFFE)` (which still advances the beam by 2
clocks) and returns the high byte on an even address or the low byte on an odd
address. A custom byte write to `DMACON`, `INTENA`, `INTREQ`, `ADKCON`, a
blitter register (`0x040-0x074`), or a Paula channel register (`0x0A0-0x0DF`)
duplicates the byte into both lanes (`(val << 8) | val`) and calls
`m68k_chipset_write16()`, as on the OCS/ECS bus; other custom byte writes are
ignored (and recorded by `M68KEMU_TRACE_CHIPSET=1` only below offset `0x200`).
Input handler callbacks (`!ts`) cannot access custom or CIA registers.

At startup (`m68k_chipset_start()`), DMACONR reads `$03F0` (DMAEN, BPLEN,
COPEN, BLTEN, SPREN and DSKEN), ADKCONR reads `$1100` and INTENAR reads
`$602C`. Only INTEN, EXTER and PORTS are active in `intena`. The startup
bits in `intena_os` (VERTB and SOFTINT) do not raise an interrupt by
themselves. `RemIntServer()` of the last server puts such a bit back
there if the program had not cleared it through INTENA. All four CIA timer counters and latches start at `$FFFF`.

### Read Registers

| Offset | Name | Value |
|--------|------|-------|
| 0x000 | BLTDDAT | read-only; `blitter.data[BLIT_D]` (last computed D result, stored or not) |
| 0x002 | DMACONR | `dmacon` (bits 0-10) OR `0x4000` (`BBUSY`, set on size write until completion) OR `0x2000` (`BZERO`, set on size write and cleared on any nonzero computed result, stored or not) |
| 0x004 | VPOSR | `(beam_lof << 15) \| ((beam_v >> 8) & 1)` (PAL Agnus ID 0) |
| 0x006 | VHPOSR | `((beam_v & 0xFF) << 8) \| beam_h` |
| 0x010 | ADKCONR | stored `adkcon` (bits 0-14; stored bits have no effect yet) |
| 0x016 | POTGOR | `POTGOR_DEFAULT` (`0x5500`, no buttons pressed) |
| 0x01C | INTENAR | `intena` OR `intena_os` (bit 14 enables interrupts, bits 0-13 select sources) |
| 0x01E | INTREQR | syncs CIAs (`cia_sync()`), then returns `intreq` (bits 0-14) |
| other | - | 0 (includes `JOY*DAT`, `CLXDAT`, `DSK*`, `SERDATR`, `POT0/1DAT`, and `0x200-0xFFE`) |

Every read calls `beam_advance(ctx, 2)`: 2 colour clocks per register access.

### Write Registers

| Offset | Name | Effect |
|--------|------|--------|
| 0x02A | VPOSW | sets `beam_lof` from bit 15, merges bit 0 into bit 8 of `beam_v` |
| 0x02C | VHPOSW | sets `beam_v[7:0]` from bits 15-8 and `beam_h` from bits 7-0 |
| 0x040 | BLTCON0 | stores full 16-bit word (`ASH[15:12]`, `USEA/B/C/D[11:8]`, minterm `LF[7:0]`) |
| 0x042 | BLTCON1 | stores full 16-bit word (`BSH[15:12]`, line/area/fill/desc flags) |
| 0x044, 0x046 | BLTAFWM, BLTALWM | stores first-word and last-word masks for channel A |
| 0x048-0x056 | BLTxPTH / BLTxPTL | sets high word (`[31:16]`) or word-aligned low word (`val & 0xFFFE`) of channel C (`0x048/04A`), B (`0x04C/04E`), A (`0x050/052`), D (`0x054/056`) pointer |
| 0x058 | BLTSIZE | OCS start: `height = val >> 6` (`0 -> 1024`), `width = val & 63` (`0 -> 64`), sets `busy = zero = TRUE`, runs `blit_run()` if `DMAEN \| BLTEN` enabled |
| 0x05A | BLTCON0L | writes low byte (`LF[7:0]`) of `BLTCON0`, preserving upper byte |
| 0x05C | BLTSIZV | ECS height: `val & 0x7FFF` (`0 -> 32768`); does not start a blit |
| 0x05E | BLTSIZH | ECS start: `width = val & 0x7FF` (`0 -> 2048`; if `height == 0` uses `32768`), sets `busy = zero = TRUE`, runs `blit_run()` if `DMAEN \| BLTEN` enabled |
| 0x060-0x066 | BLTxMOD | signed 16-bit word-aligned modulo `(WORD)(val & 0xFFFE)` for C, B, A, D (`0x068-0x06E` ignored) |
| 0x070-0x074 | BLTxDAT | stores data word for C (`0x070`), B (`0x072`, also updates shifted `b_hold`), A (`0x074`) |
| 0x096 | DMACON | set/clear (bit 15) on bits 0-10 (`0x07FF`); waits for Paula port idle, runs any pending blit if `DMAEN \| BLTEN` are now set, updates Paula audio DMA channels 0-3. Other DMA bits are stored for readback only |
| 0x09A | INTENA | set/clear (bit 15) on bits 0-14 (`0x7FFF`); wakes chipset waiters if any bit became newly enabled |
| 0x09C | INTREQ | syncs CIAs, set/clear (bit 15) on bits 0-14 (`0x7FFF`), masks `cia_requests &= intreq`, re-asserts active CIA `/IRQ` lines, wakes chipset waiters if any bit became newly set |
| 0x09E | ADKCON | set/clear (bit 15) on bits 0-14 (`0x7FFF`); stored for `ADKCONR` readback only, no hardware effect yet |
| 0x0A0-0x0DF | AUD0-3 LCH/LCL/LEN/PER/VOL | per channel `ch = 0..3` at `0x0A0 + ch * 0x10`: `+0` `LCH` (bits 4-0 -> 21-bit chip addr), `+2` `LCL` (`val & 0xFFFE`; reevaluates DMA start if no guest holder, DMA off, and `LEN` written), `+4` `LEN` (stores raw word, marks valid; submits repeat write if guest-held with DMA on, else reevaluates DMA start if DMA off; `0 -> 65536` words), `+6` `PER` (stores raw word, `0 -> 0xFFFF` in native requests), `+8` `VOL` (`val & 0x7F` clamped to 64); `+0xA` (`AUDxDAT`), `+0xC`, `+0xE` ignored |
| other | - | ignored (includes copper `COP*`, disk `DSK*`, serial `SER*`, `POTGO`, display/bitplane `BPL*`/`DIW*`/`DDF*`/`FMODE`, sprites `SPR*`, `COLOR00-31`, and `0x200-0xFFE`) |

`PER` and `VOL` send `ADCMD_PERVOL` only when the effective stored value changes,
DMA is active, and no reload is pending. Custom register tracing
(`M68KEMU_TRACE_CHIPSET=1`) records offsets below `0x200` only; ignored writes at
`0x200-0xFFE` are not counted.

### Blitter and Paula Audio

- **Blitter**: `blit_run()` completes synchronously when both `DMAEN` (`0x0200`)
  and `BLTEN` (`0x0040`) are set in `dmacon`; if either is clear, `blitter.busy`
  remains set (`DMACONR` bit 14) until a `DMACON` write enables both. Supports
  area mode (ascending/descending, A/B/C/D channels, shifts, masks, minterms,
  inclusive/exclusive fill with `FCI`, `BZERO`) and line mode (`SUD`/`AUL`/
  `SUL`/`SIGN`/`SING`). Out-of-range reads (outside `[0, M68KEMU_CHIP_END - 2]`
  or `ctx->mem_size`) return 0; out-of-range or `low_guard`-protected writes are
  dropped; successful writes call `m68k_planar_touch()` only when
  `ctx->plane_base` is set. Completion sets `INTF_BLIT` in `intreq`.
- **Paula audio**: uses the program's `audio.device` allocation when attached
  via `m68k_paula_attach()`, or opens a private 4-channel `audio.device`
  allocation (node priority `ADALLOC_MINPREC`, request flag `ADIOF_NOWAIT`) for
  register-only players. Both paths submit a `cycles = 1` write on DMA start,
  but `paula_poll()` only polls the private allocation, latching `INTF_AUD0..3`
  in `intreq` after a successful completion.
  A failed write clears that channel's `DMACONR` bit and leaves `INTREQR`
  unchanged. Polling does not retry it. The program can set the channel bit
  again in `DMACON` with or without clearing it first. On the next valid start,
  `ADIOERR_NOALLOCATION` requires a fresh open. After `IOERR_ABORTED`,
  `CMD_READ` checks whether the key still owns the channel. If ownership
  cannot be confirmed, the same private open is attempted again.
  `audio.device` writes one 32-bit stereo stream (`AHIST_S32S`) to shared
  `ahi.device` unit 0 (V6 or later). Each side holds the sum of two channels
  without clipping. The mixer halves each contribution to leave room for
  the other channel. With stereo panning, AHI halves it again at center,
  leaving each channel about 12 dB below a separate hard-panned AHI voice.
  A successful write reply means the worker consumed the samples.
  The nominal delay over a direct AHI write is 65 ms. A late handover can
  cause a gap. ADCMD_PERVOL takes effect at its logical arrival frame, or
  at the next cycle boundary on a playing channel with ADIOF_SYNCCYCLE.
  A period change at that boundary, including an immediate change stamped
  there, starts the next sample with a fresh fractional phase if the step changes.
  Loops and queued writes cross AHI block boundaries. A short refill can
  join an unobserved idle interval. When the ring fills with both AHI slots
  held, the worker drops the oldest unsubmitted PCM and keeps advancing the
  logical timeline. Output resumes from retained PCM when slots return.
  The worker completes earlier commands
  and cycle ends before it applies a collected AHI error. The error fails
  outstanding writes and later audio commands until the device reopens.

### Beam Counter

PAL timing: `PAL_LINES_PER_FRAME` 313 x `PAL_CLOCKS_PER_LINE` 227.
`beam_advance(ctx, ticks)` adds `ticks` to 8-bit `beam_h`, wraps at 227
incrementing `beam_v`, and wraps `beam_v` at 313 toggling `beam_lof`. If
`VHPOSW` writes `$FE` or `$FF` into `beam_h`, the next custom read (`+2`) rolls
8-bit `beam_h` over before the 227 check and leaves `beam_v` unchanged. The beam
only advances on register reads, not per instruction.

### CIA-A and CIA-B

Canonical byte addresses `$BFEx01` (CIA-A, level 2 `INTF_PORTS`) and `$BFDx00`
(CIA-B, level 6 `INTF_EXTER`) are decoded by `cia_decode()`: bits 1-7 are
ignored, so any odd byte in `$BFE000-$BFEFFF` or even byte in `$BFD000-$BFDFFF`
selects register `(addr >> 8) & 15`. Wrong-lane bytes and word accesses in
`$BFD000-$BFEFFF` fall through to guest memory. Native `timer.device`
`ReadEClock()` ticks drive both clocks: timers scale elapsed native ticks to the
PAL E-clock (709379 Hz) when E-clock input is selected, while TOD scales elapsed
native ticks directly to 50 Hz (CIA-A) or 15625 Hz (CIA-B).

| Reg | Name | Read | Write |
|-----|------|------|-------|
| 0 | PRA | `pra` if nonzero, else `0xFF` (no buttons, no disk change) | stores `pra` (no hardware pin side effects) |
| 1-3 | PRB, DDRA, DDRB | stored byte | stores byte (no hardware pin side effects) |
| 4-7 | TALO, TAHI, TBLO, TBHI | syncs CIA, returns current 16-bit counter low/high byte | syncs CIA, writes latch low/high byte; high-byte write in one-shot (`RUNMODE`) always reloads `counter = latch`, sets `START`, and wakes waiters (even if already started), or reloads if stopped in continuous mode; decreasing Timer A latch wakes waiters if `START` is set on both timers and B counts A underflows |
| 8-10 | TODLO, TODMID, TODHI | syncs CIA; reading `TODHI` latches the 24-bit count until `TODLO` is read (50 Hz CIA-A, 15625 Hz CIA-B) | syncs CIA; discards value if `CRB` bit 7 (`ALARM`) is set (no TOD alarm); otherwise writes byte of 24-bit TOD; writing `TODHI` stops TOD, writing `TODLO` resumes TOD with `tod_phase = 0` |
| 11, 12 | unused, SDR | syncs CIA, returns 0 | syncs CIA, discards value (no serial shift register or SP interrupt) |
| 13 | ICR | syncs CIA, returns `icr_pending \| (icr_irq ? 0x80 : 0)`, clears `icr_pending` and `icr_irq` (does not clear Paula `INTREQ`) | syncs CIA, set/clear (bit 7) on enable mask bits 0-4 (`m68k_cia_able()`), asserts/reasserts `PORTS`/`EXTER` if an enabled source is pending or `icr_irq` is already set, wakes waiters if any enable bit changed from 0 to 1 |
| 14, 15 | CRA, CRB | syncs CIA, returns stored control byte (bit 4 `LOAD` always 0) | syncs CIA; bit 4 (`LOAD`) reloads `counter = latch` (strobe-only, not stored); stores `val & ~0x10`; wakes waiters if running and mode/start/input changed or counter decreased |

All reads and writes at register indices 4-15 call `cia_sync()` first (including
index 11, `SDR`, and discarded `ALARM` TOD writes), which can advance timers and
latch interrupt requests. Timer A counts E-clock ticks when `CRA` bit 5
(`INMODE`) is clear (0 ticks when set: external `CNT` is not emulated). Timer B
counts E-clock (`CRB[6:5] == 00`), Timer A underflows (`10`), or 0 ticks
(`01`/`11`). Timer underflows set `CIAICRB_TA` (bit 0) or `CIAICRB_TB` (bit 1)
in `icr_pending`, and `icr_enable` gates setting `icr_irq` and latching
`INTF_PORTS` (CIA-A) or `INTF_EXTER` (CIA-B) in Paula `intreq`. Delivering that
latched request to `ciaa.resource`/`ciab.resource` `AddICRVector` handlers or
Exec interrupt chains also depends on Paula `INTENA`, CPU interrupt state, and
the installed vector or chain (and during `Wait`/`Delay`, on the emulator's IRQ
stub remaining installed for that level).

## Thunk Generator Toolchain

### m68kemu_thunkgen.py

- **Input**: Amiga FD files (`*_lib.fd`) and, optionally, NDK `clib/*_protos.h`
- **Output**: `m68kemu_thunks_gen.c` — one `static IPTR thunk_<lib>_<Func>()`
  per function, a `{ lvo, thunk }` table per library terminated by `{ 0, NULL }`,
  a `_count` constant, and the `m68kemu_all_gen_libs[]` registration table
- **Classification**: see [Auto-Generated Thunk Type
  Translations](#auto-generated-thunk-type-translations); without a prototype the
  generator falls back to register class (A registers are pointers, D registers
  scalars unless listed in `DPTR_OVERRIDES`)
- **Skip lists**: `SKIP_LIBRARIES` (78), `SKIP_FUNCTIONS` (179), `VOID_FUNCTIONS`
  (425)

### gen_offset_extractor.py and gen_shadow_layouts.py

`gen_offset_extractor.py` scans the NDK headers (`exec`, `dos`, `intuition`,
`graphics`, `utility`, `workbench`, `devices`, `libraries`, `resources`,
`datatypes`; some headers, structs and fields are skipped because their layouts
differ or cannot be probed) and writes a C file that emits `OFF|Struct|field|
offset|size|member|` and `SIZ|Struct|size|header|` lines through
`offsetof()`/`sizeof()`, recursing into embedded structs so every scalar leaf
field is listed. `member` is the path the field was probed by
(`lib_Node.ln_Name`), `header` the file that declares the struct. Compiled with
the m68k compiler this gives `m68k_offsets.txt`, which is checked in.

`gen_shadow_layouts.py` writes `m68kemu_shadow_layouts.h` from that file alone.
A field of 1, 2 or 4 bytes that names a member becomes a `SHADOW_FIELD()` row;
a field without a member has no native counterpart and gets none. The header
includes the files the `SIZ` lines name, and the compiler of the target resolves
each member, so nothing in it has to be generated again for another target or
after a change to a public struct. A 4-byte field is a pointer only where the
native member is 8 bytes wide, so on a 32-bit target no field would be one;
`mmakefile.src` builds the library for x86_64, aarch64 and riscv64.

The checked-in file is not one run of the extractor. 41 of its lines were rows
of the header before they were lines of the file, and 143 lines name no member
because the header never carried them; the `tc_UserData`, `tc_TrapData`,
`tc_TrapCode`, `tc_TrapAlloc` and `tc_TrapAble` lines of `Task` and `Process`
and the `TaskTrapCode` and `TaskTrapAlloc` lines of `ExecBase` name none on
purpose (see Missing Structs). New lines are merged into it; a plain
replacement would change which fields a program sees.

The three `DrawInfo` lines after `dri_Depth` (`dri_Resolution.X`,
`dri_Resolution.Y`, `dri_Flags`) are merged lines of that kind. The extractor
reads a struct body up to its first closing brace, which in `DrawInfo` is the
one of the unnamed struct of `dri_Resolution`, and it skips every field named
`X` or `Y`; it never probes them. `dri_CheckMark` and `dri_AmigaKey` have no
line: they point at native Images, and the program finds 0 there.

The `ColorMap` line for `Flags` at +0 is merged as well. The extractor skips
every field named `Flags`, so the program found 0 where the native ColorMap
keeps its `CMF_` bits, which have the same values in both headers.

## Diagnostics

- `SetEnv M68KEMU_TRACE 1`: per-call trace lines (`CALL`/`GEN` with registers and
  the last PCs), exception dumps with the 512-entry PC history, and a watchdog
  process ("m68kemu watchdog") that prints the instruction count and PC every
  2 seconds. `M68KEMU_TRACE msg` starts the trace at the first IntuiMessage;
  `M68KEMU_TRACE end` records the last 2048 library calls (`ctx->callring`) and
  prints them when the program ends, after 10 seconds in one call, or at 60
  seconds.
- `Set M68KEMU_TRACE_CHIPSET 1` enables the register histogram for programs
  launched from that Shell. `SetEnv M68KEMU_TRACE_CHIPSET 1` sets it globally.
  The interpreter and optional engine count register reads and writes for each
  program and its guest tasks. Custom byte lanes share a row at the even word
  address in `$DFF000-$DFF1FE`. CIA mirrors share the canonical address for
  their register. The serial log shows nonzero rows, busiest first, when the
  last task using the program's emulation context exits. The trace is off by
  default.
- `M68KEMU_CLASSICBORDERS 0` turns off the window growth for the decoration.
- `M68KEMU_CPU jit` or `auto` runs the program on the optional engine, with one
  line saying so and one with its counters, both recorded as Information
  (The Optional Engine, above).
- `m68k_log()` sends messages about a program (unsupported function, library
  missing, unhandled exception, shadow table full) to `log.resource` as
  Error entries, including refused `UnLoadSeg()` values (see dos.library
  above). `m68k_log_info()` sends the `UnLoadSeg()` notice for a seglist
  left in the program's memory as an Information entry. LogDump and the
  log viewers show these entries. With call tracing on, both kinds also
  go to the debug output.

## Test Infrastructure

### Host-Side Tests (no AROS required)

`developer/debug/test/m68kemu_host/Makefile` builds with `-std=c++20` against the
stub headers in `stubs/` (`aros/`, `dos/`, `exec/`, `proto/`) and includes the
production sources directly. The device runners require the current request,
wait and task-exit definitions from the selected source tree.

| Test | File | What it tests |
|------|------|---------------|
| t_ctx | test_m68kemu.cpp | context create/destroy, `mem_size == M68KEMU_MEM_SIZE` |
| t_heap | test_m68kemu.cpp | heap alloc/free/reuse |
| t_stress | test_m68kemu.cpp | 1000 × 64-byte allocations, free all, then a 100 KB allocation |
| t_endian | test_m68kemu.cpp | big-endian `read16/write16/read32/write32` |
| t_xlat | test_m68kemu.cpp | pointer translation round trip |
| t_libbase | test_m68kemu.cpp | fake library base setup, A-line opcodes in the slots |
| t_exec_moveq_rts | test_moira_exec.cpp | `MOVEQ #42,D0; RTS` → 42 |
| t_exec_add | test_moira_exec.cpp | `MOVEQ #10,D0; ADDI.W #32,D0; RTS` → 42 |
| t_exec_divisions | test_moira_exec.cpp | Word division flags, branches, overflow and vector 5 |
| t_exec_loop | test_moira_exec.cpp | loop summing 1..10 → 55 |
| t_exec_memory_access | test_moira_exec.cpp | `MOVE.L` store/load round trip |
| t_linea | test_moira_exec.cpp | Vector 10, moved VBR, thunk returns and bounded fault paths |
| t_fline_after_040 | test_moira_exec.cpp | an unhandled F-line after `CINVA`, with or without a `NOP`, reaches the fault stub with the correct PC in the report and frame and the correct frame vector word. A program's vector 11 handler runs and stays installed |
| t_exec_task_final | test_moira_exec.cpp | an `AddTask()` entry on the stack the program supplied, and its `finalPC` routine with the entry's D0 |
| t_mmu_off, t_mmu_user_privilege | test_moira_exec.cpp | PFLUSH and PTEST preserve registers and CCR, PTEST preserves reset and written MMUSR, and user mode takes vector 8 with the correct stacked PC and SR |
| t_mmu_movec_* | test_moira_exec.cpp | MMU MOVEC masks, per-CPU reset, PC and CCR, custom vector 4, vector 8, and preservation of USP and MMUSR across preemption |
| (integration) | test_hello_thunks.cpp | A-line trap → `OpenLibrary` and `PutStr` thunks → return |
| t_decline_*, t_moveq_*, t_no_cpu_*, t_run_fails | test_engine.cpp | the engine slice with two small test engines: a program ends as without an engine, values and flags of an engine come back, no engine CPU with `auto` and with `jit`, a `run()` that fails, and which start lines are information and which are errors |
| t_decline_mmu_movec | test_engine.cpp | MMUSR write and read through engine decline, with execution resuming across both transfers |
| t_attnflags | test_engine.cpp | ExecBase word and 68k startup test of `AFF_68881` with the FPU profile, the interpreter and `auto` fallback |
| t_fpu_rte_format3, t_fpu_step_exception*, t_fpu_run_exception* | test_engine.cpp | format 3 RTE and vector restoration, and format 0 and 3 arithmetic FPU exceptions from a Line-F step and a slice including VBR 0 |
| task trap | regressions/run_trapcode.py, test_trapcode.cpp | `tc_TrapCode` entry and return, FPU arithmetic frames of formats 3 and 0, the default handler and the stack limits |
| engine profile | regressions/run_engine_profile.py, test_engine_profile.c | base and 68040 FPU profile negotiation, including selection of 1.2 exception delivery and fallback when it is unavailable |
| library loading bounds | regressions/run_library_loading_bounds.py, test_library_loading_bounds.cpp | the 68k disk library loader and its image helpers extracted from the sources, on well-formed libraries and malformed images (sizes, init tables, function tables, a Resident outside its hunk); a refused attempt gives back every block it took and no other; 27 cases |
| hunk file loader | regressions/run_hunk_file_loader.py, test_hunk_file_loader.cpp | `M68KEmu_LoadHunksFromMemory()` and `rd32()` extracted from the sources, on well-formed and malformed hunk files; 33 cases |
| seglist copy | regressions/run_seglist_copy.py, test_seglist_copy.cpp | `M68KEmu_LoadHunks()`, `M68KEmu_ImageHunk()` and `M68KEmu_FreeHunks()` extracted from the sources, on seglists in order and not, with the relocation list of `dos/doshunks.h`; 22 cases |
| child projection | regressions/run_child_projection.py, test_child_projection.c | `create_proc`, `child_entry`, the `CreateNewProc` and `CreateProc` entries, the tag walker, the Process registry and the seglist copy extracted from the sources with a recording fixture: 191 checks in eight groups, among them a cancelled child, an owned copy and duplicate `NP_FreeSeglist` tags |
| memory bounds | regressions/run_memory_bounds.py, test_memory_bounds.cpp | compiles `m68k_read16/32`, `m68k_write16/32` and `AROSMoira::read16/write16/read16OnReset/read16Dasm` extracted verbatim from the sources against a fixture; arenas of 0, 1, 2, 3, 4 and 17 bytes, the last complete word/longword, partial accesses, wrapping addresses near `UINT32_MAX`; rejected writes leave memory unchanged; custom-register dispatch, both sentinels and the low-vector guard; `--sanitize` adds ASan/UBSan |
| device IORequests cleanup | regressions/run_device_ioreqs_cleanup.py, test_device_ioreqs_cleanup.c | task exit and teardown, peer submissions, audio reply routing and writeback, retained requests and late completion |
| copied non-audio IORequests | regressions/run_io_copied_requests.py, test_io_copied_requests.c | timer, keyboard, console and input copies through the request paths, clipboard writes, update and reads across requests, clipboard, trackdisk and keyboard refusals with separate replies, unmatched copies, owner close with completing and stalled copies, slot pressure, saved results, address reuse and teardown |
| input close and drain | regressions/run_input_close_drain_race.py, test_input_close_drain_race.c | a drain during handler removal, deferred close and replacement during a close delay |

`make test` runs all of them; `make test-memory-bounds` and
`make test-memory-bounds-sanitize` run the regression alone (see
`regressions/README.md`). `make_m68k_test.py` writes minimal hunk binaries.

### AROS-Side Tests

`developer/debug/test/m68kemu/mmakefile.src` builds two programs:

- `test_m68kemu` (`test-m68kemu`): opens `m68kemu.library`, writes an embedded
  hunk binary (`MOVEQ #42,D0; RTS`) to `RAM:`, calls `RunFile` (LVO 6) and
  expects 42
- `RunM68K` (`test-m68kemu-runm68k`, installed in `C:`): runs any m68k binary
  through `RunFile` with the remaining arguments

### Test Gaps

- No tests for the custom chip registers, the CIA model or beam advancement
- No tests for `Supervisor()` or the 68040 instruction emulation
- No tests for the generated thunk fallback or for unimplemented LVOs
- The hunk loaders, the seglist copy and the 68k library loader are tested on the
  host only, through the extracted functions above, not on AROS
- No tests for the heap regions, `AllocAbs`, pools or heap exhaustion
- No tests for tasks, the program lock, 68k semaphores or ports
- No tests for the shadow engine, the taglist translation or device I/O

## Known Bugs and Limitations

Messages the code prints mark the first group.

- An LVO without a thunk returns 0: "`<lib>` function -N is not supported yet"
  (`m68kemu_moira.cpp`).
- A 68k library whose Resident is not `RTF_AUTOINIT` is not loaded
  (`m68kemu_m68klib.c`).
- Hunk block types other than those listed under [Loading a
  Program](#loading-a-program) (overlays among them) fail the load
  (`m68kemu_memory.c`).
- Devices outside `known_devices[]` do not open (`m68kemu_devices.c`).
- A mapped Window can belong to another program.
  A close outside the bridged paths above bypasses console cleanup.
  Keep the native Window live until the unit is closed.
- When tasks of the same program close the same Window through
  `CloseWindow` or `FreeSysRequest`, the later close can match a
  replacement Window that reuses its native and program addresses.
- Closing a window drops the entries of its Window and port. The copies
  of its `RastPort` and `Layer` stay until the program ends.
- If `WM_ICONIFY` leaves the window open, device requests on its
  `UserPort` have already been detached. A finished one keeps its result
  for `WaitIO` and posts no message to the port.
- A stalled drain, repeated new opens or a busy UserPort can defer window closure.
  Earlier units may already be closed. A stalled unit marked
  `close_deferred` refuses further commands on the open and its copies.
  `CloseWindow`, `FreeSysRequest` and `DisposeObject` return no status
  to signal refusal. The program must retry a deferred close itself.
  Once a request has lost its Process port (`lost_process_port`), the
  drain cannot succeed on retry.
- A retry that passes the initial drain runs the program's destructor
  again after a refused superclass disposal.
- `WM_CLOSE` can return zero when a peer has already closed the
  Window during the drain. The bridge skips the second close.
- If native `WM_ICONIFY` leaves the window open, its mapping remains
  but its console units have already been closed.
  This happens on a second `WM_ICONIFY` after reopening with `WM_OPEN`.
- If the program's dispatcher handles `WM_CLOSE` or `WM_ICONIFY` without
  closing the window, the console units drained before dispatch stay
  closed.
- Finish reads before closing the window. A close can abort a pending
  read and consume its reply, leaving `IOERR_ABORTED` in the request.
  A task in `Wait` may wake to an empty port and `WaitPort` may keep
  waiting. A reader already in `WaitIO` can collect the abort itself.
  After the binding is gone, `WaitIO` returns `IOERR_NOCMD`.
- `RawKeyConvert` returns -1 once window closure removes the last
  console open, even through a saved `io_Device`. Keep unit -1
  (`CONU_LIBRARY`) open for independent conversion. `CDInputHandler`
  has no thunk and the normal unsupported vector returns zero.
- The console unit copy can lag native changes. Refresh discards
  program edits. Close invalidates the copy. Discard the old request
  and all its copies before reusing a unit. If a later open reuses the
  same `ConUnit` address, the stale `io_Device` and `io_Unit` pair can
  match that open and direct I/O to its window.
- On a console open or a copy, including unit -1, the bridge refuses
  `CD_ASKKEYMAP`, `CD_ASKDEFAULTKEYMAP`, `CD_SETKEYMAP` and
  `CD_SETDEFAULTKEYMAP` locally with `IOERR_BADLENGTH` for any size. The
  native pointer tables have no 68k conversion, and the native device
  would keep a default map in program memory after the program exits.
  A program cannot install a key map. `RawKeyConvert` uses the default map.
- All devices refuse `NSCMD_DEVICEQUERY` with `IOERR_NOCMD`. The native
  result includes a pointer to a native command table.
- For a non-null buffer passed directly to a device through `io_Data`,
  all `io_Length` bytes must fit in program memory. Zero length is allowed.
  For `console.device` `CMD_WRITE` with length -1 the bridge looks for a
  NUL in program memory and passes the byte count before it. A bad span
  or missing NUL returns `IOERR_BADLENGTH`. This check does not cover
  `audio.device` buffers.
- `gameport.device` refuses `GPD_READEVENT`, `GPD_ASKTRIGGER` and
  `GPD_SETTRIGGER` with `IOERR_NOCMD`. The event and trigger structures
  have no conversion. `GPD_ASKCTYPE` and `GPD_SETCTYPE` transfer one byte.
- `trackdisk.device` refuses `TD_GETGEOMETRY` with `IOERR_NOCMD`. The
  driver would write a native `DriveGeometry` into program memory.
- `trackdisk.device` refuses the extended commands (`ETD_READ` and the
  others with `TDF_EXTCOM`) with `IOERR_NOCMD`. The native request has no
  `iotd_Count` or `iotd_SecLabel` for the driver to read. Use the plain
  commands.
- `input.device` refuses `IND_ADDEVENT` with `IOERR_NOCMD`. The device
  would read the program's events with native fields.
- `IND_WRITEEVENT` copies the four previous-key bytes for `IECLASS_RAWKEY`
  and two words for `IECLASS_NULL`, `IECLASS_RAWMOUSE`, `IECLASS_POINTERPOS`,
  `IECLASS_TIMER`, `IECLASS_NEWMOUSE` and `IECLASS_NEWPOINTERPOS` with
  `IESUBCLASS_COMPATIBLE`. The other subclasses of `IECLASS_NEWPOINTERPOS`
  hold an address and are refused with `IOERR_NOCMD`. So is any other class
  whose position is not zero, since it can hold an address there.
  A short bound request or a missing or incomplete 22-byte event returns
  `IOERR_BADLENGTH`. All requests share one translated event.
  Wait for one request before sending the next.
- `keyboard.device` refuses `KBD_READEVENT` with `IOERR_NOCMD`. The driver
  would write native events into the buffer. `KBD_READMATRIX` transfers bytes.
- `AbortIO()` returns zero whatever the native device answers. Collect the
  request with `WaitIO()`. It does not reach a command that another task
  runs through `DoIO()`, other than on `timer.device` and `audio.device`.
  A console read there waits for input or for the device to close.
- When no 68k device base can be allocated, `OpenDevice()` still succeeds
  and `io_Device` is zero. That request works only through the bridge's
  Exec calls, such as `DoIO()` and `SendIO()`: it has no base for calls
  through a device vector. Its copies are refused.
- The device command refusals apply equally to the opened request and
  copies matched to that open.
- `clipboard.device` refuses `CBD_CHANGEHOOK` with `IOERR_NOCMD` for both
  installation and removal. Clipboard changes cannot invoke a program hook.
- `clipboard.device` refuses `CBD_POST` with `IOERR_NOCMD`. Deferred writes
  would let a later reader send a native message to a program port that
  may no longer exist. Programs can write directly with one or more
  `CMD_WRITE` calls followed by `CMD_UPDATE`.
- `clipboard.device` refuses `CBD_CURRENTREADID` and `CBD_CURRENTWRITEID`
  locally with `IOERR_BADLENGTH` when the request lacks a usable ID field.
  The only result would replace the private transaction ID.
- `trackdisk.device` refuses `TD_ADDCHANGEINT` and `TD_REMCHANGEINT` with
  `IOERR_NOCMD`. No disk change interrupt is installed.
- `trackdisk.device` refuses `TD_REMOVE` with `IOERR_NOCMD` when `io_Data`
  is nonzero. A null `io_Data` leaves the result to the native driver.
- `keyboard.device` refuses `KBD_ADDRESETHANDLER` and `KBD_REMRESETHANDLER`
  with `IOERR_NOCMD`. The program cannot join the reset handler list.
- `keyboard.device` also refuses `KBD_RESETHANDLERDONE` with `IOERR_NOCMD`
  even with null data. The program cannot acknowledge a native reset.
- A 68k input handler (`IND_ADDHANDLER`) may call `RawKeyConvert()` of
  console.device, `Signal()`, `AllocMem()`, `FreeMem()`, `AllocVec()`,
  `FreeVec()` and `PutMsg()` within the input bridge's limits. A refused
  library or device call ends that run and passes the chain through
  unchanged (`inputThunk()` in `m68kemu_moira.cpp`).
  Its dedicated interpreter sees the program's `AttnFlags`, but an FPU
  instruction ends the handler before the engine can service it.
  A handler skipped during `DoSyncAction()` cannot filter those events or
  signal the program for them. The same can happen for other native waits
  on `SIGF_INTUITION` alone or events on the lock owner's native stack.
  If another handler removes the original event before the caller enters
  `Wait()`, detection depends on the caller getting scheduled and the
  input task waking up. The full bid can expire if no wait is observed.
- BOOPSI methods other than those handled in `do_method()` return 0, logged once;
  `NewObjectA` with a class pointer that is not a known class fails
  (`m68kemu_boopsi.c`).
- A constructor accepts one raw `GA_Previous` head per tag list. It must
  be word-aligned in program RAM (heap or stack) and contain zero or a
  mapped BOOPSI gadget address. A chain of unmapped gadgets is unsupported.
- A method sent to a class of the program that the bridge does not convert
  reaches it with just the method ID and zeroes after it. `GM_GOACTIVE` and
  `GM_HANDLEINPUT` leave the event, termination and tablet pointers zero.
  A new message built by the program does not have the original message's
  superclass mapping.
- Commodities creates `CX_CUSTOM` without its 68k action.
  `CX_TRANSLATE` swallows its events (`m68kemu_math.c`).
- Window creation drops a program's `WA_ShapeHook`. An explicit NULL still
  suppresses the default window shape. `ChangeWindowShape` with a callback
  returns NULL without changing the window. `ChangeDecoration` does nothing.
- `StartScreenNotifyTagList` drops a program's `SNA_Hook` when a message
  port or signal task takes precedence. A hook alone returns NULL.
- Native BOOPSI classes get the default prop drawing in place of
  `PGA_DisplayHook`. A screen update drops a program's
  `SA_AlphaPreCompositingHook`. NULL still clears it (`m68kemu_boopsi.c`).
- The window and screen tag bridges pass `LAYERS_BACKFILL` and
  `LAYERS_NOBACKFILL`. A real 68k backfill hook becomes the default
  backfill, and the window bridge drops `WA_SuperBitMap`. A new screen is
  cleared once whatever its backfill, since `SA_BitMap` is not passed on
  (`m68kemu_thunks.c`).
- `InstallLayerHook`, `InstallLayerInfoHook`, `CreateUpfrontHookLayer` and
  `CreateBehindHookLayer` use the default backfill for a program hook.
  `CreateUpfrontLayerTagList` and `CreateBehindLayerTagList` do the same
  for `LA_BackfillHook` and drop a program's `LA_ShapeHook`.
  `LAYERS_BACKFILL`, `LAYERS_NOBACKFILL` and a native hook that an
  installer returned pass unchanged, in both directions. After a program
  hook the installers return `LAYERS_BACKFILL` as the previous hook, not
  the program's address. A new layer whose hook is the program's own is
  cleared, so a picture that was already in the bitmap at that place is
  lost. With `LAYERS_NOBACKFILL` it stays.
- A `Layer_Info` that the program allocated is used by native layers in
  place, with the native layout, which is longer than the program's
  structure. The layer constructors and `InstallLayerInfoHook` keep only
  `LAYERS_BACKFILL` or `LAYERS_NOBACKFILL` in its `BlankHook` and replace
  any other value with the default, also a native hook that an installer
  had returned. The other fields are not checked: a program that writes to
  them, or to memory of its own behind its structure, changes what native
  code reads. A `Layer_Info` from `NewLayerInfo` or of a screen is native
  and is not touched (`m68kemu_thunks.c`).
- `DoHookClipRects` does nothing for a program hook. For any other hook
  it gets a native copy of the program's rectangle, and the call is
  skipped when the rectangle is not all in program memory.
  `ChangeLayerShape` with a callback returns NULL without changing the
  layer. `CollectPixelsLayer` does nothing.
- `SystemTagList` drops `NP_ExitCode` and `NP_ExitData`. The command still
  runs. `ScanVars` returns 0 without visiting any variables. Locale
  `ParseDate` returns FALSE without reading characters or changing the date.
- `ReadArgs` accepts one live result per supplied `RDArgs`. A supplied
  source needs a readable byte at `CS_Length` for native `/F` parsing.
  AROS uses `RDA_Buffer` only with `RDAF_NOALLOC`. The bridge requires a
  writable buffer of positive size then, passes a native copy because
  `FreeArgs` frees it, and copies it back only on success. Result pointers
  still refer to the separate result block (`m68kemu_thunks.c`).
- `GTLV_Labels` accepts up to 32767 nodes and a native copy of at most 4 MiB
  including names. The walk follows `ln_Succ` only, as GadTools does, and the
  copy gets its own backward links. A node without a name shows as an empty
  line. Invalid forward links, unterminated names, exceeded limits and
  allocation failures log a message that names the list and the node, and
  supply `NULL`.

Further limitations visible in the code:

- Program memory bounds cannot identify allocation boundaries. If a
  clipboard request has `mn_Length` zero or at least 52 and the first
  52 bytes fit in program memory, the bridge reads and writes the ID
  even if the allocation ends at byte 48. A 48-byte request must set
  its length to protect the next four bytes.
- A private ID belongs to one native twin. Resetting the offset cannot
  cancel an unfinished transaction. If a program abandons a short read,
  writes with a stale read ID fail, unless the device's current write ID
  has the same number. `CMD_UPDATE` clears that private ID. It fails and
  leaves the read lock held, or ends the read when the numbers match. A
  copy with a live private ID keeps its slot until the transaction or
  the open ends, so enough abandoned ones can fill the table.
- `CloseDevice()` or program exit during a read or write transaction
  leaves the native unit locked while another open keeps the unit. The
  last close frees it. This applies to full requests too.
  This behavior predates the clipboard changes.
- `SendIO()` and `BeginIO()` of a clipboard command return only when the
  native device has run it, as the native device does its work in the
  caller. If the unit is held by another task or program, the calling
  task waits for it and the program's other tasks run on.
- Polling exposes at most one IntuiMessage per port. A nonempty program
  list, a device reply or other native message at the head blocks further
  publication. `MENUVERIFY`, `SIZEVERIFY` and `REQVERIFY` stay native.
  Collect them with `GetMsg` before polling for subsequent events.
  Polling without `WaitTOF` or `Delay` reveals no new messages.
- When the shadow table is full, `GetMsg` cannot convert an IntuiMessage.
  It returns zero and the message it took is lost.
- Publication requires a valid list and a `PA_SIGNAL` port targeting the
  calling program task. The bridge never publishes to a Process's
  `pr_MsgPort` or to a borrowed port found through native `FindPort`.
  Looking up the program's own public port preserves its ownership.
  Publication is suppressed during `Forbid`, `Disable` and interrupt
  handling. Pointer state may be sampled at the wait.
  Intuition can coalesce only messages still on its native queue. Avoid
  sharing a polled port with independent native readers unknown to the bridge.
- Drain the old port before changing a window's destination. Teardown
  finds linked copies by window, but cannot drain an earlier native
  queue. Close windows before task exit. Native class disposal and an
  implicit child close can leave stale window entries in the bridge.
- On SMP a sender on another CPU may already hold a port pointer when
  the bridge clears `UserPort`. The queue lock protects list operations
  and cannot keep that pointer alive across deletion.
- The Window copy leaves `NextWindow`, `FirstRequest`, `DMRequest`,
  `BorderRPort`, `Parent`, `Descendant`, `Pointer`, `WindowPort`, `MessageKey`,
  `CheckMark`, `ScreenTitle`, `ExtData` and `IFont` untranslated and initially
  zero. `FirstGadget` starts at zero until a gadget add or removal updates it.
  `UserData` starts at zero and belongs to the program. Size limits, requester
  count, pens, pointer dimensions and offsets, GZZ fields and `MoreFlags` are
  snapshots at open. A native class that calls `ModifyIDCMP` directly, such as
  `window.class` setting `WA_IDCMP` on an open window, bypasses the mask update.
- Walks over a program's gadget list, and the count and position
  conversions, stop at `M68KEMU_MAX_GADGETS` (256) groups. A repeated
  program address ends conversion. Only native children recorded during
  creation move with a mirror. Adding a list that is still attached to a
  window relinks it, as on a classic system. Classic `Requester.ReqGadget`
  lists require fresh, unmapped gadgets and cannot include GadTools
  mirrors. `AddGList` still addresses the window only.
- `WaitPort` returns the address of the port, not of the message, when
  the first message is a native one that has no copy yet and is no
  device reply. Take the message with `GetMsg`.
- The bridge ignores `GTLV_CallBack` and uses the native listview renderer.
  An unrecognized `GTLV_ShowSelected` gadget becomes `NULL`.
- `GTSL_DispFunc` has the same instruction budget and library call limits
  as an input handler, even during creation and updates. A busy lock,
  a stopped program, failed setup or a failed call gives the plain level.
  The bridge does not replay a missed call.
- `m68kjit` sees current memory where uninterrupted execution in Moira
  can still use the old next opcode or the word after it if fetched
  before the write. The slice transfers the PC without the prefetch
  queue and `engSetPC()` refills both words on return (ENGINE.md, section 10).
- Changes to code during a run outside the program's own stores, cache
  calls and library calls can go unseen until the next entry into
  `m68kjit`.
- `VideoControl` ignores a program's `VTAG_ALPHAHOOK_SET` and passes a
  NULL clear. The native walk stops at `VTAG_NEXTBUF_CM`.
  `SetDisplayDriverCallback` does nothing.
- `DoRenderFunc` returns 0 and `DoPixelFunc` returns -1 without drawing.
  Cybergraphics `DoCDrawMethodTagList` does nothing.
- `VideoControl` cannot project a native `VTAG_BATCH_ITEMS_GET` list or a
  `VTAG_ALPHAHOOK_GET` callback. For these non-NULL results and failed shadow
  or handle allocations, the program keeps the GET tag with zero data.
  The native status is unchanged. Only in-place replies in the converted
  array are copied back. `VTAG_NEXTBUF_CM` does not convert another list,
  and `VC_*_Query` and `VTAG_IMMEDIATE` write through pointers outside the items.
- The I/O polling bound does not limit a native `audio.device` call.
  A stalled worker can block its caller indefinitely.
- `LockBitMapTagList` with `LBMI_BASEADDRESS` returns NULL for a bitmap whose
  pixels are not in the program's memory, which is every native chunky
  bitmap: there is no shadow of the pixels. `UnLockBitMapTagList` passes
  `UBMI_UPDATERECTS` through the generic tag conversion, which does not
  convert the rectangle list.
- Clear all windows before editing or laying out a GadTools strip. If the
  root or any reached node is attached, the call uses the existing native
  links. A failed walk leaves the links unchanged. Share strips only between
  screens with compatible menu metrics because native Set recomputes bounds.
- Edits to GadTools flags while the strip is cleared are not picked up.
- Mixing hand-built and GadTools nodes is unsupported. Manual strips copy their own chains.
- GadTools links stop at unmapped, wrong-type or repeated nodes. Only one
  sub-item level is supported. Linking a child does not add the submenu
  arrow or adjust its parent's command key as creation together would.
  Call `LayoutMenusA` on the combined strip or separate titles and rows can
  overlap. Set and Reset do not import coordinates into GadTools twins.
- `IM_ITEM` and `IM_SUB` images are untranslated. Results containing them
  keep their original links and do not support standalone item lists.
- If native GadTools trims entries, later `UserData` slots can be out of
  step with the program's `NewMenu` array.
- The 68040 MMU bank provides register readback with translation disabled.
  There is no address translation, table walking or address translation cache.
- The correction after a word division does not cover long division. On a
  long overflow the pinned interpreter leaves C as it was. For `DIVS.L` of
  the most negative dividend by -1 it reports no overflow with a 32-bit
  dividend, and with a 64-bit dividend the host can trap.
- Saved 68k references to an ended first task and its embedded port occupy
  registry entries and translate to native addresses while the entries remain.
  The addresses can refer to freed storage or a different object. Registering
  a `CreateMsgPort()`-owned port at that native address drops the old mapping
  and `AddPort()` name without freeing the Process block. A window's
  `UserPort` resync after `ModifyIDCMP()` can also remove the old mapping.
- A commodities broker stays registered when its program ends. The handle of
  a deleted object stays in the table. Deleting a parent before its children
  can leave them linked to freed storage, and deleting a port that a live
  object still names leaves the object with a stale destination
  (`m68kemu_math.c`).
- `CloseDevice()`, task exit and context teardown poll eligible in-flight
  requests for a bounded time. A device request retained on a departed
  Process port cannot be closed by a surviving task; requests a child
  leaves outstanding hold that child's storage until those slots are
  collected, released or resubmitted after completion, or until teardown,
  and outstanding I/O at teardown can keep the program arena allocated.
  A program must give a request that replied to a departed Process port a
  live reply port before it sends the request again. The old address can
  still lead to the freed native port.
  See [Device I/O Path](#device-io-path).
- When a Process ends, the requests that still name its port get another reply
  port. Code that has read the old address before that, and uses it afterwards
  without the program lock, can still reach the freed Process. This can be a
  device task, or an interrupt on another processor, in `ReplyMsg()`. The task
  of `audio.device` also reads the flags of the port before it replies. In this
  library it can be an `AbortIO()`, or a `BeginIO()` in `clip_begin()` or
  `io_do_request()`, that runs without the program lock and replies, or a
  waiter that looks at the port in `io_wait_done()` or `io_wait()`. An
  interrupt on the same processor cannot. If a link of the old port's message
  list does not match before the reply is found, the message keeps the old
  port, whether or not the reply is on that list. The request is still marked
  as lost.
- `RawDoFmt` writes the formatted text (at most 1024 bytes) into the `PutChData`
  buffer and does not call the `PutChProc`.
- `NewCreateTaskA` and `NewAddTask` return NULL. Neither the entry and
  final PCs nor `TASKTAG_PRELAUNCHHOOK` run. `NewStackSwap` returns 0
  without switching stacks or calling the function.
- `AVL_RemNodeByKey`, `AVL_FindPrevNodeByKey` and `AVL_FindNextNodeByKey`
  return NULL without calling the comparator or changing the tree.
- `AVL_AddNode`, `AVL_RemNodeByAddress`, `AVL_FindNode` return 0;
  `CloseLibrary` does nothing; `OpenResource` finds only bases that already
  have thunks.
- Missed vertical blanks share one VERTB request. A program counting
  deliveries can lose time if several periods pass between polls.
- Replacing a lost private Paula allocation stops the other voices sharing
  it. Selected voices restart from their registers only if all four channels
  can be allocated together. If that allocation is refused, the channel
  stays silent with its bit set in `DMACONR`, as after a refused first start.
- A child can lose the hold on its `audio.device` request while a quick
  `ADCMD_ALLOCATE` or `ADCMD_FREE` of the child, or its `GetMsg()` for the
  reply of one, is in the audio code with the program lock released. If the
  last earlier waiter leaves then and another task begins to wait in the same
  release, the child's exit takes no hold. That task writes into the child's
  freed storage when it collects.
- When two tasks wait at the same time in `WaitIO()` or `DoIO()` for the same
  request, opened or copied, `timer.device` refuses the second waiter. On
  `audio.device` both can collect the reply. The second then removes a node
  that is no longer on the port's list, which can damage memory. On other
  devices one removes the reply and both return the result. Until both have
  returned, close keeps the request allocated. If the program
  sends it again too early, the outcome for the late waiter depends on the
  new command:
  - If it is in flight and the late waiter has not yet seen the first
    completion, the late waiter waits for it. This is typical of a waiter
    that polls because the reply port belongs to another task.
  - If it is in flight and the late waiter has seen the first completion but
    did not yet have the program lock, the late waiter returns `IOERR_NOCMD`
    and leaves the request alone. Only a late `WaitIO()` waits instead, if
    another task waits for the new command.
  - If it has completed, the late waiter collects its reply. A task in
    `WaitPort()` does not find that reply.
  - If it is a `DoIO()` still inside `BeginIO()`, the late waiter can return
    early, as described in the next entry.
  - If `GetMsg()` has taken its reply, the late waiter sees the free node
    and leaves it alone.
  - If it is an input handler control, the late waiter returns `IOERR_NOCMD`
    and leaves it alone.
  - A late waiter that is being removed with `RemTask()` can abort it.
- `WaitIO()` can return early if another task is still inside `DoIO()` for
  the same request on a device other than `timer.device` and `audio.device`.
  Until the device's `BeginIO()` returns, the quick flag that `DoIO()` set
  makes the request look complete. The `DoIO()` keeps its waiting mark, so
  the bridge refuses to send the request again until it has returned. A
  console read is not affected. One more result of the same window:
  - `WaitIO()` can return `IOERR_NOCMD` although nothing was sent again. This
    happens if the device clears the quick flag between the two tests that
    `WaitIO()` makes. Only the result is wrong, the request is left alone.
- A task waiting in `WaitIO()` or `DoIO()` on a device other than
  timer.device, or in a DOS call that blocks, is not served chipset
  interrupts until the call returns.
- `Cause()` runs the software interrupt before it returns, also under
  `Disable()`: it is not queued behind a pending interrupt of a higher
  level, as exec does.
- `workbench.library` App* registrations succeed with a token, but no
  AppMessage is ever delivered.
- `FindSemaphore` on a system semaphore returns a handle whose fields the
  program cannot read.
- A 68k seglist that `CreateNewProc` copied for a child started with
  `NP_FreeSeglist` FALSE, or by `CreateProc`, stays in the program's memory
  until the arena is freed; the native seglist is not unloaded on that path.
- `AddTask()` requires a stack in program RAM (`tc_SPLower`, `tc_SPUpper`
  and `tc_SPReg`). A task without one is refused and logged. On normal
  teardown, only the `tc_MemEntry` blocks that match a heap record exactly
  are freed (Processes of the Program); the others stay allocated until the
  context ends.
- Remote `RemTask()` returns without faulting the program if a native call
  exceeds the removal bound or polling `WaitIO()` still sees an incomplete
  request at the reply bound after any native abort returns. The Task
  address can be reused immediately. The stopped runner executes no more
  68k code and keeps its native resources until it unwinds. Late teardown
  skips `tc_MemEntry` entirely. A call returning at the last sample can
  still lead to detachment. Pre-start and teardown waits have no
  deadline. A refusal is logged and leaves the target's state unchanged.
- Ending an AddTask runner can leave semaphores held, nodes queued for the
  blitter, a native audio allocation with no Paula attachment, or an audio
  request still attached to Paula when close defers.
- The root stack must fit above the ROM area while leaving the terminal heap
  chunk. User, interrupt, callback and child stack policies are separate.
- A program screen opens in the mode of an explicit `SA_DisplayID`, or in a
  mode of the default public screen's display that has exactly the requested
  size, when the display database has one that is available and supports the
  public screen's depth; otherwise in the public screen's mode and size. If
  Intuition refuses the mode chosen that way the open fails: the bridge does
  not try again in the public screen's mode. Whenever there is a default
  public screen the native depth is that screen's, not the one the program
  asks for. Plain `OpenScreen()`
  reads neither `ns_ViewModes` nor the tags of an `ExtNewScreen`. The
  screen's `sc_BitMap` has at most 8 planes.
- `m68k_to_native_struct()` sizes the native copy as 3 × the m68k size rather
  than the real native size.
- The hand-assigned shadow type tags 30–42 overlap the generated numbering
  (see [Registry](#registry)).
- The shadow registry holds 1024 entries; a program that never replies its
  messages fills it, and further native objects are refused with a log message.
- The shadow layouts tell a pointer by a native member of 8 bytes; 32-bit
  targets need a generator that recognises 4-byte pointers.
- No FPU without an engine that has the FPU profile: the CPU is an LC040,
  and a program without its own FPU emulator faults on F-line instructions.
  With the profile, a form the engine does not implement (a packed
  decimal operand, the reserved FPCR precision where an instruction
  uses it, an undefined `FMOVECR` selector) still is a Line-F
  exception, vector 11.
  The trigonometric, inverse and hyperbolic instructions follow the
  rounding policy of the exponential and logarithm instructions. See
  `ENGINE.md`, section 2, for their bounds and the differences from
  the emulated 68040 with the FPSP active.
  Overflow in `FSCALE`, `FMOD` and `FREM` also sets INEX2. The reference
  68040 emulation with the FPSP active did not set INEX2 in those cases.
  For `FSCALE` below the extended exponent range or with a denormal
  destination, the reference can omit INEX2 on underflow and truncate
  where the engine rounds. With single or double precision, the
  reference can leave a denormal destination scaled by zero unchanged,
  while the engine rounds it to the FPCR precision.
  Enabled exceptions for these five instructions follow the engine's
  register-destination rules. No enabled exception reached the program's
  handler in the reference run, so delivery remains unconfirmed.
  With UNFL enabled and a tiny `FREM` result, the engine writes the
  default result with 1.2 delivery. The reference left a different,
  normalized value in the destination.
  Packed decimal operands and the reserved FPCR precision also decline
  for `FETOX`, `FETOXM1`, `FTENTOX`, `FLOGN`, `FLOG10` and `FLOGNP1`.
  See `ENGINE.md`, section 2, for rounding limits and differences from
  the emulated 68040 reference with the FPSP active.
  The host delivers enabled arithmetic FP exceptions (vectors 49 to 54)
  reported with `M68KENG_CAP_FPU_EXC` negotiated. With the FPU profile alone
  they stay Line-F exceptions. With delivery, an arithmetic exception that
  reaches the fault stub can enter the task's `tc_TrapCode`.
  Still open there: there are no non-maskable traps, an out-of-range `FMOVE.L`
  stores the saturated value and, with OPERR enabled, takes OPERR at
  once, where behind the FPSP the reference program saw no exception
  and 0 stored, FRESTORE never brings an exception back, an FSAVE in the
  handler writes the engine's E1 or E3 frame, overflow also sets INEX2, a
  trace pending at the trapping instruction is lost, and an odd PC in a
  format 3 frame stops the program (`ENGINE.md`, sections 2 and 10).
