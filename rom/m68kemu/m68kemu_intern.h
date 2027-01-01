/*
    Copyright (C) 2026-2027, The AROS Development Team. All rights reserved.
    m68kemu.library internals — full containment memory model
*/
#ifndef M68KEMU_INTERN_H
#define M68KEMU_INTERN_H

#include <exec/types.h>
#include <exec/libraries.h>
#include <exec/semaphores.h>
#include <exec/ports.h>
#include <dos/bptr.h>

#include "m68kemu_chipset.h"
#include "m68kemu_engine.h"            /* the interface of the optional engine (m68kemu_engine.c) */

struct TextFont;
struct Window;

struct M68KEmuLibBase
{
    struct Library          lib;
    struct ExecBase        *sysBase;
    struct DosLibrary      *dosBase;
};

struct M68KLibraryRecord
{
    char name[64];
    ULONG base, reopen;
};

#define M68KEMU_MEM_SIZE        (32 * 1024 * 1024)
#define M68KEMU_VECTORS_BASE    0x000000
#define M68KEMU_VECTORS_SIZE    0x000400
#define M68KEMU_LIBBASE_REGION  0x000400
#define M68KEMU_LIBBASE_SIZE    0x010000
#define M68KEMU_HEAP_BASE       0x010400
#define M68KEMU_STACK_SIZE      (64 * 1024)
#define M68KEMU_CHILD_STACK_RESERVE 16  /* space above the entry return address */
#define M68KEMU_ROM_BASE        0xF80000
#define M68KEMU_ROM_SIZE        0x080000
#define M68KEMU_ROM_END         (M68KEMU_ROM_BASE + M68KEMU_ROM_SIZE)

/* the 68k heap's regions, each with its own MemHeader */
#define RGN_CHIP 0
#define RGN_FAST 1
#define M68KEMU_CHIP_END 0x200000
struct M68KHeapRegion
{
    ULONG start, end;           /* address range */
    ULONG free;                 /* first free MemChunk */
    ULONG avail;                /* free bytes */
    ULONG mh;                   /* its 68k MemHeader */
};

/* Live allocation record for the program heap, keyed by aligned chunk header address.
   Kept on the host so tc_MemEntry cleanup never trusts program heap headers. */
struct M68KHeapAlloc
{
    ULONG blk;                  /* aligned chunk header (0 = empty, 1 = tombstone) */
    ULONG addr;                 /* exact 68k address returned to the caller */
    ULONG size;                 /* exact size requested */
};

/* a free heap block is an Amiga MemChunk */
#define FB_NEXT 0
#define FB_SIZE 4

struct M68KThunkEntry;
struct RDArgs;
struct M68KBitmapPlanes;
struct M68KAslRequester;
struct M68KGilWaiter;
struct M68KEngineCPURef;
struct M68KChipsetWaiter;
struct M68KEngWaiter;
struct M68KChild;

struct M68KGil
{
    struct Task *owner;
    struct M68KGilWaiter *head, *tail;
    ULONG guard;
    ULONG depth;                /* used by the owner only */
};

/* Snapshot for input.device when it cannot take the program lock. */
struct M68KInputOwner
{
    IPTR lower, upper;
    BOOL waiting;
};

/* m68kemu's private wakeups use exec signal bit 2: exec reserves bits 0-15
   (tc_SigAlloc = 0xFFFF), and AROS leaves bit 2 unused, so the emulator never
   spends one of the program's 16 user bits on its own bookkeeping. */
#ifndef SIGB_M68KEMU
#define SIGB_M68KEMU 2
#define SIGF_M68KEMU (1L << SIGB_M68KEMU)
#define EXEC_REMOVE_WAIT_TICKS 50       /* native ticks for removal and WaitIO cancellation */
#endif

#define M68KEMU_MAX_LIBS        64
#define M68KEMU_MAX_LVO         512

struct M68KFakeLibBase
{
    ULONG   m68k_addr;          /* library base address in m68k space */
    ULONG   jt_start;           /* first byte of jump table (lowest addr) */
    ULONG   original_thunks;    /* one A-line word per vector, if SetFunction patched this base */
    UWORD   lib_id;
    UWORD   num_vectors;
    UWORD   pos_size;
    const struct M68KThunkEntry *thunks;
    ULONG   num_thunks;
    const struct M68KThunkEntry *gen_thunks;
    ULONG   num_gen_thunks;
    char    name[32];           /* library name for OpenLibrary matching */
};

/* What a task of the program keeps while it runs 68k code and calls out:
   the program's own process and each process it creates have one */
#define M68KEMU_MAX_NEST  8
#define M68KEMU_MAX_TASKS 32
struct timerequest;
struct M68KInputHandler;

struct M68KTaskState
{
    struct MinNode node;                  /* on more_tasks when not in the table */
    struct Task *task;                    /* NULL: slot free */
    void   *cur_cpu;                      /* the CPU whose library call is running */
    void   *run_cpu;                      /* the entry CPU, also visible while the task waits */
    void   *nest_cpu[M68KEMU_MAX_NEST];   /* CPUs for calls from native code into 68k code */
    UWORD   nest_depth;
    struct WindowClose *window_dispose;  /* current window destructor on this task */
    struct { ULONG m68k; APTR native; APTR obj; } msgstack[16];   /* methods passed to 68k dispatchers */
    UWORD   msgdepth;
    struct { APTR cl; ULONG obj; UWORD depth; } gnewstack[16];   /* guest NewObjectA requests */
    UWORD   gnew_count;
    ULONG   tail_pc;                      /* after this thunk, continue in 68k code here ... */
    ULONG   tail_d0, tail_a0, tail_a6;    /* ... with these registers; its RTS returns to the caller */
    BOOL    ccr_valid;                    /* a thunk set the caller's condition codes */
    UBYTE   ccr_val;
    ULONG   sv_redirect;                  /* Supervisor() user function, 0 = none */
    LONG    forbid, disable;              /* its nesting while it does not hold the program's lock */
    BOOL    running;                      /* a process of the program ends when this is cleared (the program itself: ctx->running) */
    BOOL    exec_task;                    /* state of an AddTask runner */
    APTR    stash[16];                    /* tag data translated for an object not made yet */
    UWORD   nstash;
    struct MsgPort *cia_port;             /* timer.device requests for chipset IRQs while waiting */
    struct Library *sock_base;            /* bsdsocket.library: this task's native SocketBase (m68kemu_socket.c) */
    ULONG   sock_generation;              /* changes when the native base closes */
    ULONG   sock_opens;                   /* successful guest opens by this task */
    ULONG   sock_errno_ptr;               /* ... where SetErrnoPtr() put the program's errno, 0: nowhere */
    LONG    sock_errno;                   /* ... the last error, for Errno() */
    UBYTE   sock_errno_size;              /* ... and its size, 1, 2, 4 or 8 */
    ULONG   sock_herrno_ptr;              /* guest resolver error cell */
    ULONG   sock_netdb;                   /* guest netdb result block */
    struct timerequest *cia_req, *delay_req;
    ULONG   stk_lower, stk_upper;         /* the stack StackSwap() put it on, as tc_SPLower/tc_SPUpper; 0: its own */
    ULONG   cause_is[8];                  /* the software interrupts Cause() is running ... */
    UBYTE   cause_depth, cause_again;     /* ... and which were Caused again meanwhile */
    BPTR    home_borrowed;                /* this process's program directory, when SetProgramDir() installed a lock it did not own */
    BPTR    curdir_put;                   /* this process's current directory, when CurrentDir() put it in for the program: its hold is still counted in its handle */
    BOOL    process;                      /* the program's main process or a child it started, until its end: m68k_lock_in_use() reads its directories */
    ULONG   handler_port[2];              /* the fh_Type port this process last gave SetConsoleTask() [0] and SetFileSysTask() [1] ... */
    struct MsgPort *handler_native[2];    /* ... and the native port that went in its place */
};

/* A copy LoadSeg() or NewLoadSeg() made for the program: its entry (the
   data of its first segment) and the heap blocks it was placed in, address
   and size of each, recorded in native memory as the copy was made. The
   copy is given back by this record, not by the size and link words in the
   program's memory, which the program may change. */
struct M68KGuestSeg
{
    ULONG  entry;
    ULONG  nblocks;
    ULONG *blocks;      /* nblocks pairs: block address, block size */
    BPTR   native;      /* DOS seglist retained for RunCommand() and AddSegment() */
};

/* The 68k RastPort bytes from Mask (24) to TxSpacing (64) as the bridge
   last saw or wrote them, see rp_fields_in() */
#define M68KEMU_RP_SEEN_SIZE 42
#define M68KEMU_RP_SEEN_MAX  16

/* A pen the program obtained and has not released, see pen_obtained() */
#define M68KEMU_MAX_PENS 256
struct M68KMenuEntry
{
    ULONG m68k;
    ULONG owner;  /* Original CreateMenusA result, zero for manual copies */
    APTR native;
    struct MenuFont *font;
    UBYTE is_menu;
    UBYTE images;  /* Untranslated IM_ITEM or IM_SUB, keep original links */
};

struct M68KPen
{
    struct ColorMap *cm;
    ULONG pen;
    ULONG count;
};

struct M68KFileHandle
{
    struct M68KFileHandle *next;
    BPTR native;
    ULONG guest, token;
    ULONG port;                 /* fh_Type: this handle's own port in program memory */
    BOOL busy;                  /* a packet is using the native file */
};

struct M68KHoldWaiter
{
    struct M68KHoldWaiter *next;
    struct Task *task;
};

struct M68KReadArgs
{
    struct RDArgs *rd;
    ULONG key;      /* supplied address or handle returned by ReadArgs */
    ULONG addr, size;
    BOOL temporary; /* native copy of a structure built by the program */
};

struct M68KEmuContext
{
    UBYTE  *mem;
    ULONG   mem_size;

    ULONG   heap_start;
    ULONG   heap_end;
    struct M68KHeapRegion rgn[2];   /* Chip RAM, Fast RAM */
    ULONG   lists_base;         /* ExecBase whose LibList etc. are set up */
    ULONG   cacr;               /* CacheControl() bits the program sees */
    ULONG   pch_stub;           /* 68k routine feeding characters to a hook */
    ULONG   fmt_stub;           /* 68k routine feeding characters to a PutChProc */
    UWORD   num_own_rps;        /* live SHADOW_OWNRP twins in shadow_map[] */
    struct                      /* rp_seen(): window and screen RastPorts */
    {
        ULONG   mrp;
        APTR    rp;
        UBYTE   seen[M68KEMU_RP_SEEN_SIZE];
    } rp_seen[M68KEMU_RP_SEEN_MAX];
    UBYTE   rp_seen_next;

    ULONG   entry_point;
    ULONG   trace_exc;
    ULONG   pc_ring[512];
    ULONG   pc_ring_pos;
    BOOL    low_guard;
    ULONG   low_trap_count;

    /* Vertical blank interrupt server (AddIntServer INTB_VERTB): the one
       server programs install for timing; raised as a level 3 autovector */
    /* Default exception handling: a MOVEC the core does not implement is
       skipped (addq.l #4,2(sp); rte), any other exception a program did not
       install a handler for stops the emulation with a message */
    #define M68KEMU_SKIP4_STUB   0x180
    #define M68KEMU_FAULT_STUB   0x188
    ULONG   last_exc;
    ULONG   last_exc_pc;
    BOOL    pc_exit_dumped;

    /* Planar bitplanes behind the program's screen: classic programs draw
       into sc_BitMap directly. Writes land in containment and are mirrored
       onto the native screen a word at a time (m68kemu_thunks.c). */
    ULONG   plane_base;         /* first plane in containment, planes contiguous */
    ULONG   plane_size;         /* bytes per plane */
    ULONG   plane_bpr;          /* bytes per row */
    ULONG   plane_rows;
    ULONG   plane_depth;
    APTR    plane_screen;       /* struct Screen * (native) */
    /* A screen opened on a BitMap of the program's own (SA_BitMap or
       CUSTOMBITMAP) shows the requested width x height of its planes, which
       need not be contiguous; m68k_screen_bitmap_flush() pushes the words
       changed since the copy of them last shown (m68kemu_thunks.c). */
    APTR    cbm_screen;         /* struct Screen * (native) */
    ULONG   cbm_planes[8];
    ULONG   cbm_bpr, cbm_depth, cbm_width, cbm_height;
    ULONG   cbm_copy;           /* containment: the shown planes, then a row of pens */
    struct M68KBitmapPlanes *bitmap_planes;  /* AllocBitMap planes shared with containment */
    ULONG   pubscreen_list;     /* the program's copy of the public screen list */
    UWORD   pubscreen_locks;    /* LockPubScreenList() calls not yet unlocked */
    #define M68KEMU_MAX_PUBSCREEN_LOCKS 16
    APTR    pubscreen_locked[M68KEMU_MAX_PUBSCREEN_LOCKS];  /* struct Screen * the copy holds a visitor lock on */
    UWORD   num_pubscreen_locked;
    struct M68KAslRequester *asl_requesters; /* native requesters owned by this context */

    /* m68k Gadget <-> native copy (AddGList & co translate the list) */
    #define M68KEMU_MAX_GADGETS 256
    /* first and children describe the native prefix of a GadTools mirror. */
    struct { ULONG m68k; APTR native; struct Gadget *first; UWORD children, gt; ULONG msi; UWORD msi_maxc; STRPTR msi_buffer, msi_undo; } gadmap[M68KEMU_MAX_GADGETS];  /* gt: GadTools kind + 1, GadTools owns the native one */
    ULONG   num_gadmap;
    struct GTLabels *gt_labels; /* attached listview copies in gfx_owned */
    UWORD   num_requesters;     /* classic Requester twins in the shadow map */
    UWORD   num_ended_requesters;   /* of those, ended ones kept for queued messages */

    /* m68k Menu/MenuItem <-> native copy (SetMenuStrip translates the strip) */
    #define M68KEMU_MAX_MENUITEMS  512
    #define M68KEMU_MAX_MENUSTRIPS 32
    #define M68KEMU_MAX_GTMENUS    32
    struct M68KMenuEntry menumap[M68KEMU_MAX_MENUITEMS];
    ULONG   num_menumap;
    struct { APTR window; APTR strip; BOOL owned; } menustrips[M68KEMU_MAX_MENUSTRIPS];
    ULONG   menustrip_windows[M68KEMU_MAX_MENUSTRIPS];  /* program address for each live slot */
    struct { ULONG m68k; APTR native; } gtmenus[M68KEMU_MAX_GTMENUS];   /* GadTools-built strips: native owned by gadtools */

    /* m68k IORequest <-> native twin (m68kemu_devices.c) */
    #define M68KEMU_MAX_IOREQS 64
    struct M68KIoMap
    {
        ULONG m68k;
        struct IORequest *native;
        UBYTE kind;
        BOOL refused; /* a local refusal has no io_Actual to copy */
        BOOL pending;
        /* A native operation or a reply (including a local one) is outstanding. */
        BOOL queued;
        /* Native result collected without copying it to the program. */
        BOOL result_pending;
        /* Native I/O wait, or the independent copy-out hold. */
        BOOL waiting;
        ULONG waiters; /* WaitIO and DoIO callers pin the binding even after the first collection. */
        /* True while the bridge holds this request across a call that can
           release the program lock (Paula attach, holder check, free or close). */
        BOOL draining;
        /* A close has deferred this binding; a peer cannot submit on it. */
        BOOL close_deferred;
        BOOL lost_process_port; /* DOS can reclaim the reply destination */
        BOOL retry_reply_port;  /* Retry the program port after detach or private queue fallback. */
        BOOL private_clip;      /* the clip ID is only in the native request */
        struct Task *submitter;
        struct Task *departed;  /* exiting child that left this slot outstanding */
        struct MsgPort *ownport;
        struct M68KIoMap *audio_owner;
        struct M68KIoMap *copy_owner; /* open that a non-audio copy shares */
        ULONG open_device, open_unit; /* program values published at open */
        APTR console_window; /* native Window retained by a console open */
        ULONG console_window_addr; /* program Window address for cu_Window */
    } ioreqs[M68KEMU_MAX_IOREQS];
    UWORD num_console_units;
    struct M68KChild *held_children; /* exited children awaiting their own I/O */
    struct M68KHoldWaiter *hold_exiting; /* children inside m68k_ts_drop() taking holds */
    struct MsgPort *retired_twins;  /* disarmed port twins kept until context teardown */
    UWORD   num_port_twins;         /* port twins in shadow_map[], never fewer than there are */
    struct SignalSemaphore input_control;   /* registration, removal and input.device close */
    struct M68KInputHandler *input_handlers;
    void *input_cpu;               /* native input task's bounded callback CPU */
    ULONG input_stack;
    ULONG   pubsems[16];           /* AddSemaphore()d m68k semaphores, for FindSemaphore */
    ULONG   pubports[16];          /* AddPort()ed m68k message ports, for FindPort */

    /* native BOOPSI classes used from m68k code (m68kemu_boopsi.c) */
    #define M68KEMU_MAX_BOBJS    512
    #define M68KEMU_MAX_BCLASSES 64
    #define M68KEMU_MAX_BLISTS   64
    #define M68KEMU_MAX_CLIBS    32
    struct { ULONG m68k; APTR native; } imgcache[64];   /* plain m68k Images given to native classes */
    ULONG   boopsi_base;           /* pseudo library: vector -30 dispatches methods */
    ULONG   boopsi_logged;
    ULONG   bclasses[M68KEMU_MAX_BCLASSES];
    struct M68KBoopsiObj { ULONG m68k; APTR native; ULONG strbuf, strsize, boxbuf, boxsize; APTR owned[8];
                           ULONG dt_bmh, dt_colors, dt_colorsize, dt_bm[2];
                           ULONG dt_palette[2], dt_palettesize[2]; BOOL dt_object;
                           ULONG dt_planes[2], dt_planesize[2]; UBYTE dt_own[2]; } bobjs[M68KEMU_MAX_BOBJS];   /* dt_*: RDT1/RDT2, a datatype object's 68k copies, BitMaps and plane snapshots */
    struct { ULONG m68k; struct List *native; } blists[M68KEMU_MAX_BLISTS];
    struct M68KClassLib { ULONG m68k; struct Library *native; UBYTE kind; char name[32]; } clibs[M68KEMU_MAX_CLIBS];
    BOOL    trace_after_msg;
    BOOL    shadow_full_logged;
    ULONG   load_lo, load_hi;      /* span of the last LoadHunksFromMemory() */
    volatile ULONG icount_lo;     /* instructions executed (low 32 bits), read by the watchdog */
    volatile BOOL  watchdog_quit;
    BOOL    watchdog_on;
    BOOL    trace_calls;        /* per-call trace lines (off: they flood the debug console) */
    APTR    aga_cmaps[4];       /* ColorMaps whose free pens got the AGA palette */
    APTR    native_procs[8];    /* native programs it started from a seglist (Workbench style) */
    BOOL    classic_borders;    /* grow windows sized from outside by the decoration's extra */
    /* windows grown for the decoration: the program sees the size it asked for */
    #define M68KEMU_MAX_GROWN 32
    struct { APTR win; WORD dw, dh; } grown[M68KEMU_MAX_GROWN];
    WORD    grow_dw, grow_dh;   /* what classic_grow just added */
    ULONG   rexx_id;            /* "REXX", the ln_Name of the program's RexxMsgs */
    ULONG   m68k_proc;          /* the program's 68k Process */
    struct M68KLibraryRecord *m68klibs;   /* disk loads and AddLibrary() */
    UWORD   num_m68klibs;
    UWORD   reserved_m68klibs;   /* slots reserved by manual library inits currently running */
    UWORD   cap_m68klibs;
    struct { ULONG m68k; struct NotifyRequest *nr; } notify[64];   /* the program's file notifications */
    UWORD   num_notify;
    ULONG   cb_stack_top;       /* stack for 68k callbacks made with no 68k caller */
    APTR    emu_task;           /* the first task, until a child takes its address */
    BOOL    main_task_reused;   /* NULL emu_task after setup and native address reuse */
    struct Message *wb_startup; /* the Workbench startup message, until the program replies it */
    BOOL    wb_queued;          /* ... queued at the program's port */
    ULONG   wb_m68k, wb_args, wb_argsize;   /* ... in the program's layout, with its arguments */
    /* BOOPSI classes the program made: the first block of records here, the
       others made as it makes more and never moved, since each native class
       keeps the address of its record in its dispatcher hook */
    #define M68KEMU_CLASS_BLOCK  32
    #define M68KEMU_CLASS_BLOCKS 32
    struct M68KClassRec { struct M68KEmuContext *ctx; ULONG m68k; struct IClass *native; ULONG body; char *id; } m68kclasses[M68KEMU_CLASS_BLOCK];
    struct M68KClassRec *m68kclass_more[M68KEMU_CLASS_BLOCKS - 1];
    UWORD   num_m68kclasses;
    struct { APTR native; ULONG m68k; } tagorigin[8];   /* native copies of the program's tag lists in use */
    UWORD   num_tagorigin;
    ULONG   fontnames[16];         /* 68k copies of font names, found by their content */
    struct { ULONG m68k; struct DiskObject *native; ULONG size; ULONG img[2], imgsize[2], pal[2], palsize[2]; } icons[64];   /* DiskObjects in 68k layout */
    ULONG   num_icons;
    BOOL    trace_end;          /* M68KEMU_TRACE=end: the last library calls, printed when the program ends */
    struct { const char *lib; ULONG lvo, d0, d1, a0, a1, ret, from; } callring[2048];
    ULONG   callring_pos;
    struct M68KGil gil;          /* held by the task whose CPU runs the program's code */
    struct Task *this_task;     /* native task last published in the guest ExecBase */
    struct M68KChipsetWaiter *chipset_waiters;  /* native Wait calls, under the GIL */
    LONG    forbid;             /* Forbid() nesting of the task holding it */
    LONG    disable;            /* Disable() nesting: no vertical blank meanwhile */
    LONG    num_children;       /* the program's processes still running */
    struct M68KExecTask *detached;  /* stopped runners without a Task shadow */
    LONG    alive;              /* tasks and native programs that still use the context */
    BOOL    faulted;            /* the program stopped on an error: its processes end too */
    struct M68KTaskState tasks[M68KEMU_MAX_TASKS];
    struct MinList more_tasks;      /* states of tasks past the table */
    struct M68KTaskState orphan;    /* when even that allocation fails, so nothing runs without state */
    struct List gfx_owned;      /* native AreaInfo/TmpRas twins, buffers, label arrays */
    struct M68KPen pens[M68KEMU_MAX_PENS];  /* outstanding obtains, grouped by native ColorMap and pen */
    ULONG num_pens;
    struct { CONST_STRPTR native; ULONG m68k, size; } strcache[64];   /* native strings given to the program */
    ULONG   strcache_pos;
    struct { ULONG m68k, chain; struct AnchorPath *native; } anchors[16];   /* MatchFirst..MatchEnd */
    struct { ULONG m68k; struct FileInfoBlock *native; } fibs[16];   /* native FIBs behind the program's */
    ULONG   fib_next;
    ULONG   windowptr;          /* its pr_WindowPtr as last passed to the native process */
    APTR    windowptr_native;   /* the native process's own pr_WindowPtr, restored at the end */
    BOOL    windowptr_set;

    struct M68KChipset chipset;
    ULONG   irq_stack_top;      /* containment stack for the interrupt frame in user mode */

    /* Native BPTRs (file handles, locks, seglists) the m68k side holds, by
       index: a native BPTR is a 64-bit pointer and does not fit a register */
    #define M68KEMU_MAX_HANDLES  1024
    #define M68KEMU_HANDLE_BASE  0x7F000000UL
    BPTR   *handles;
    ULONG   num_handles;
    struct M68KFileHandle *files;
    struct M68KFileHandle *files_closed;   /* closed, kept with their port for the next Open() */
    ULONG   file_token;
    /* the 68k seglists LoadSeg() and NewLoadSeg() copied into containment
       for the program, until UnLoadSeg() gives one back or a process that
       frees its seglist takes it. Only these are freed as the program's,
       and each by its record. */
    #define M68KEMU_MAX_GUEST_SEGS 64
    struct M68KGuestSeg guest_segs[M68KEMU_MAX_GUEST_SEGS];
    UWORD   num_guest_segs;
    BOOL    seglist_said;   /* the RunCommand() line for a seglist that is not native, said once */

    /* What the slot holds, as far as a lock goes: 0 no lock known;
       owned, a lock a DOS call handed to the program to free; borrowed,
       a lock the program may read but not free */
    #define M68KEMU_LOCK_OWNED     1
    #define M68KEMU_LOCK_BORROWED  2
    UBYTE   handle_lock[M68KEMU_MAX_HANDLES];
    /* How many times each slot was released (m68k_bptr_drop and the lock
       releases): a file or clipboard closed and reopened in the same slot
       at the same native address is not taken for the one it replaced */
    ULONG   handle_releases[M68KEMU_MAX_HANDLES];
    /* For an owned slot: how many times the program was given the lock
       and has not freed it yet. Native DOS can hand out the same lock
       for two holders (a handler that shares one lock structure between
       shared locks and counts them), so the slot stays until the last */
    UWORD   handle_owned[M68KEMU_MAX_HANDLES];
    /* An owned handle whose lock is also lent to the program (it was
       borrowed when the program took its first hold, or its lender handed
       it out again since): with the last owned hold it goes back to
       borrowed, until the lender gives it back */
    UBYTE   handle_lent[M68KEMU_MAX_HANDLES];
    BOOL    lock_refused_said;
    BOOL    lock_read_refused_said;   /* one refusal line for calls that read a lock */
    BOOL    fh_refused_said;          /* one refusal line for a value that is not a live file handle */
    BPTR    home_kept;                /* run in the caller's process: the program directory the caller puts back and frees by its value */
    BPTR    curdir_kept;              /* run in the caller's process: the caller's current directory, restored at exit and never owned by the program */
    struct Task *curdir_caller_task;  /* run in the caller's process: the caller's native Task */

    /* Containment copies of ReadArgs() results, freed by FreeArgs() */
    #define M68KEMU_MAX_RDARGS 16
    struct M68KReadArgs rdargs_blocks[M68KEMU_MAX_RDARGS];
    /* 68k copies made by NewFontContents(), freed only by DisposeFontContents() */
    #define M68KEMU_MAX_FONTCONTENTS 64
    ULONG   font_contents[M68KEMU_MAX_FONTCONTENTS];
    ULONG   seg_start;

    ULONG   stack_top;
    ULONG   stack_bottom;

    struct M68KHeapAlloc *heap_allocs;
    ULONG   heap_alloc_cap;
    ULONG   heap_alloc_live;
    ULONG   heap_alloc_used;    /* live + tombstones */

    struct M68KFakeLibBase libs[M68KEMU_MAX_LIBS];
    UWORD   num_libs;
    BOOL    setfunction_refused_said;

    struct M68KEmuLibBase *emuBase;

    ULONG   m68k_argptr;
    ULONG   m68k_argsize;
    ULONG   m68k_sysbase;

    BOOL    running;
    LONG    exit_code;
    /* Shadow struct mapping: m68k addr <-> native ptr. The entry of a
       Process also keeps what m68k_process_streams() and m68k_process_curdir()
       last wrote into its stream and pr_CurrentDir fields. The entry of an
       IFFHandle keeps in the first stream fields the iff_Stream last
       carried in and in the second ones the stream that opened. The third
       handle field records that slot's release count. An iffparse record
       copy keeps its IFFHandle, type, id and size (m68kemu_thunks.c). */
    #define M68KEMU_MAX_SHADOWS 1024
    struct {
        ULONG m68k_addr; void *native_ptr; UWORD type;
        UBYTE streams_valid;
        UBYTE saved_addr_only;
        BPTR  stream_native[3];
        ULONG stream_handle[3];
        UBYTE curdir_valid;
        BPTR  curdir_native;
        UBYTE exec_task;               /* program-owned Task backed by a native Process */
        UBYTE program_window;         /* opened through an OpenWindow vector */
        UBYTE idcmp_owed;             /* published, gadget state not copied back yet */
        ULONG idcmp_port;             /* IntuiMessage linked on this program port */
        ULONG child_stack_lower, child_stack_upper;   /* a 68k child's allocated stack */
    } shadow_map[M68KEMU_MAX_SHADOWS];
    UWORD num_shadows;

    struct IntuiMessage *publishing;   /* protects requester gadgets during conversion */
    struct M68KSysRequestText *sysrequest_texts;

    /* Native MsgPorts created by CreateMsgPort() in this context, tracked
       separately from shadow_map[] so DeleteMsgPort() destroys only owned
       ports and invalidates every shadow alias pointing to the freed port. */
    #define M68KEMU_MAX_OWNED_PORTS M68KEMU_MAX_SHADOWS
    struct MsgPort *owned_ports[M68KEMU_MAX_OWNED_PORTS];
    UWORD num_owned_ports;

    /* OpenFont() reference held for the 68k GfxBase->DefaultFont shadow */
    struct TextFont *default_font;

    /* Program name for GetProgramName */
    char    program_name[256];


    /* The optional engine (m68kemu_engine.c): it runs the program's code
       between the instructions the interpreter has to take. All of this
       stays 0 without M68KEMU_CPU. */
    #define M68KCPU_INTERPRETER 1   /* M68KEMU_CPU=interpreter */
    #define M68KCPU_ENGINE      2   /* jit: the engine, or the program is not run */
    #define M68KCPU_AUTO        3   /* auto: the engine when it is there and works */
    UBYTE   eng_mode;               /* what M68KEMU_CPU asked for, 0 when it is not set */
    BOOL    eng_run;                /* this run uses the engine */
    BOOL    eng_active;             /* an engine call (run or fpu_step) is out */
    BOOL    eng_yield_needed;       /* engLeave() queued waiters on ctx->gil: yield at next boundary */
    struct Task *eng_caller;        /* task inside that engine call, NULL when none */
    struct M68KEngWaiter *eng_waiters; /* tasks that wait for that call to return */
    BOOL    eng_irq_deferred;       /* a chipset request held back during the call */
    ULONG   eng_caps;               /* the capabilities the domain was made with */
    BOOL    eng_invalidate_pending;
    BOOL    eng_fault;              /* the engine failed: the result of the run is 20 */
    BOOL    eng_map_ok;             /* the map tells the engine all the host has to see */
    BOOL    eng_cpu_said;           /* "no engine CPU for a task" was reported */
    BOOL    eng_refused;            /* jit, and the program's own engine CPU could not be made: no run */
    BOOL    eng_kept;               /* the engine did not let its domain go: nothing it points into is freed */
    LONG    eng_status;             /* what domain_create answered */
    const char *eng_why;            /* auto: why the interpreter runs the program */
    struct Library *eng_base;
    const struct M68KEngOps *eng_ops;
    struct M68KEngDomain *eng_domain;
    struct M68KEngineCPURef *eng_retired;
    struct M68KEngHost eng_host;
    struct M68KEngMap eng_map;
    ULONG   eng_plane_lo, eng_plane_hi;     /* the bitplane range the map has */
    UQUAD   eng_interp;             /* instructions the interpreter ran in a run on the engine */
    /* objects 68k classes made in 68k memory themselves: the first block lives
       in the context, extra blocks grow on demand up to M68KEMU_MAX_GOBJS */
    #define M68KEMU_GOBJ_BLOCK  512
    #define M68KEMU_GOBJ_BLOCKS 16
    #define M68KEMU_MAX_GOBJS   (M68KEMU_GOBJ_BLOCK * M68KEMU_GOBJ_BLOCKS)
    ULONG   gobjs[M68KEMU_GOBJ_BLOCK];
    ULONG  *gobj_more[M68KEMU_GOBJ_BLOCKS - 1];
    UWORD   num_gobjs;
    BOOL    tags_keep_guest;          /* the tag list being translated goes to a 68k class's own dispatcher */
    BOOL    gobjs_full_said, gobjs_bad_said, gobjs_tag_said;
};


#ifdef __cplusplus
extern "C" {
#endif
/* Native BPTR <-> 32-bit m68k handle, and the vector-table write diagnostic (m68kemu_memory.c) */
ULONG m68k_bptr_out(struct M68KEmuContext *ctx, BPTR b);
ULONG m68k_lock_out(struct M68KEmuContext *ctx, BPTR b);
ULONG m68k_lock_current(struct M68KEmuContext *ctx, BPTR b);
ULONG m68k_lock_current_unchanged(struct M68KEmuContext *ctx, BPTR b);
ULONG m68k_lock_borrowed(struct M68KEmuContext *ctx, BPTR b);
void  m68k_lock_retire(struct M68KEmuContext *ctx, BPTR b);
void  m68k_home_done(struct M68KEmuContext *ctx, BPTR foreign);
BPTR  m68k_main_home_borrowed(struct M68KEmuContext *ctx);
void  m68k_home_caller_set(struct M68KEmuContext *ctx, BPTR homeDir);
void  m68k_home_caller_done(struct M68KEmuContext *ctx, BPTR homeDir);
BOOL  m68k_lock_in_use(struct M68KEmuContext *ctx, BPTR b, BOOL taken);
ULONG m68k_lock_taken(struct M68KEmuContext *ctx, BPTR b);
BPTR  m68k_lock_in(struct M68KEmuContext *ctx, ULONG v, BOOL *ok);
void  m68k_lock_release(struct M68KEmuContext *ctx, ULONG v);
BOOL  m68k_lock_owned_last(struct M68KEmuContext *ctx, ULONG v);
BPTR  m68k_lock_read(struct M68KEmuContext *ctx, ULONG v, BOOL *ok);
BPTR  m68k_lock_current_in(struct M68KEmuContext *ctx, ULONG v, BOOL *ok);
void  m68k_lock_refused(struct M68KEmuContext *ctx, ULONG v, const char *what);
void  m68k_lock_read_refused(struct M68KEmuContext *ctx, ULONG v, const char *what);
void  m68k_bptr_drop_native(struct M68KEmuContext *ctx, BPTR b);
BOOL  m68k_lock_take_owned(struct M68KEmuContext *ctx, BPTR b);
void  m68k_lock_native_freed(struct M68KEmuContext *ctx, BPTR b);
/* m68kemu_tasks.c: the Workbench startup message in the program's layout, its reply */
void  m68k_wbstartup_queue(struct M68KEmuContext *ctx);
ULONG m68k_wbstartup_in(struct M68KEmuContext *ctx, struct Message *msg);
BOOL  m68k_wbstartup_reply(struct M68KEmuContext *ctx, ULONG mmsg);
void  m68k_wbstartup_done(struct M68KEmuContext *ctx);
/* m68kemu_boopsi.c */
ULONG m68k_open_class_library(struct M68KEmuContext *ctx, const char *name, ULONG version);
void  m68k_boopsi_cleanup(struct M68KEmuContext *ctx);
/* m68kemu_thunks.c: a native copy of a plain m68k struct Image (chain), kept for the run */
APTR  m68k_image_cached(struct M68KEmuContext *ctx, ULONG mi);
void  m68k_image_cache_free(struct M68KEmuContext *ctx);
BPTR  m68k_bptr_in(struct M68KEmuContext *ctx, ULONG v);
void  m68k_bptr_drop(struct M68KEmuContext *ctx, ULONG v);
BPTR  m68k_fh_in(struct M68KEmuContext *ctx, ULONG v, const char *what);
ULONG m68k_fh_project(struct M68KEmuContext *ctx, BPTR native);
ULONG m68k_fh_stream(struct M68KEmuContext *ctx, BPTR native);
BOOL  m68k_fh_close(struct M68KEmuContext *ctx, ULONG handle);
BOOL  m68k_fh_putmsg(struct M68KEmuContext *ctx, ULONG port, ULONG msg);
BOOL  m68k_sendpkt_program(struct M68KEmuContext *ctx, ULONG packet, ULONG port, ULONG reply);
struct M68KFileHandle *m68k_fh_port(struct M68KEmuContext *ctx, ULONG port);
struct MsgPort *m68k_port_in(struct M68KEmuContext *ctx, ULONG port);
BOOL  m68k_port_remembered(struct M68KEmuContext *ctx, ULONG port);
ULONG m68k_native_out(struct M68KEmuContext *ctx, APTR p);
void  m68k_low_write_trap(struct M68KEmuContext *ctx, ULONG addr, const char *who);
void  m68k_planar_touch(struct M68KEmuContext *ctx, ULONG addr, ULONG nbytes);
void  m68k_screen_bitmap_flush(struct M68KEmuContext *ctx);
void  m68k_window_flags_in(struct M68KEmuContext *ctx);
ULONG m68k_wait_sigs(struct M68KEmuContext *ctx, ULONG sigs);        /* m68kemu_tasks.c */
BOOL  m68k_wait_timer(struct M68KEmuContext *ctx, const struct M68KIoMap *m);
BOOL  m68k_task_removed(struct M68KEmuContext *ctx);
const BOOL *m68k_task_stop_flag(struct M68KEmuContext *ctx);
void  m68k_exec_detach(struct M68KEmuContext *ctx, struct Task *task);
void  m68k_delay_ticks(struct M68KEmuContext *ctx, ULONG ticks);
void  m68k_ts_timers_free(struct M68KTaskState *ts);
void  m68k_audio_cleanup(struct M68KEmuContext *ctx);
#define IO_DRAIN_TICKS 50
void  m68k_devices_task_end(struct M68KEmuContext *ctx, struct Task *task,
                            struct MsgPort *proc_port);
BOOL  m68k_devices_take_hold(struct M68KEmuContext *ctx, struct Task *task,
                             ULONG slots[2]);
void  m68k_child_hold_clear(struct M68KEmuContext *ctx, ULONG slot);
void  m68k_child_holds_cleanup(struct M68KEmuContext *ctx, BOOL free_mem);
BOOL m68k_devices_busy(const struct M68KEmuContext *ctx);
void  m68k_devices_cleanup(struct M68KEmuContext *ctx);
BOOL  m68k_console_close_window(struct M68KEmuContext *ctx, const void *window);
BOOL  m68k_console_unit_create(struct M68KEmuContext *ctx, struct M68KIoMap *m);
void  m68k_console_unit_out(struct M68KEmuContext *ctx, const struct M68KIoMap *m);
void  m68k_console_unit_free(struct M68KEmuContext *ctx, struct M68KIoMap *m);
void  m68k_console_refresh(struct M68KEmuContext *ctx);
void  m68k_input_init(struct M68KEmuContext *ctx);
void  m68k_input_task_end(struct M68KEmuContext *ctx);
void  m68k_input_cleanup(struct M68KEmuContext *ctx);
void  m68k_gt_disp_cleanup(struct M68KEmuContext *ctx);
BOOL  m68k_release_copy(struct M68KEmuContext *ctx, struct M68KIoMap *m);
BOOL  m68k_devices_detach_port(struct M68KEmuContext *ctx, struct MsgPort *port);
BOOL  m68k_devices_need_window(const struct M68KEmuContext *ctx, const struct Window *w);
void  m68k_watchdog_start(struct M68KEmuContext *ctx);
void  m68k_log(struct M68KEmuContext *ctx, const char *fmt, ...);
void  m68k_log_info(struct M68KEmuContext *ctx, const char *fmt, ...);
void  m68k_sync_windowptr(struct M68KEmuContext *ctx);
ULONG M68KEmu_GetVBR(void *cpu);
ULONG M68KEmu_Call68k(struct M68KEmuContext *ctx, void *outer_cpu, ULONG entry, const ULONG regs[15]);
BOOL  M68KEmu_CallBlitNode(struct M68KEmuContext *ctx, void *outer_cpu, ULONG entry,
                          const ULONG regs[15]);
void  M68KEmu_ServiceWaitIRQs(struct M68KEmuContext *ctx, void *cpu);
BOOL  M68KEmu_PrepareInputCallback(struct M68KEmuContext *ctx);
BOOL  M68KEmu_CallInputCallback(struct M68KEmuContext *ctx, ULONG entry, const ULONG regs[15], ULONG *result);
BOOL  M68KEmu_CallSlider(struct M68KEmuContext *ctx, ULONG entry, ULONG gadget, WORD level, ULONG *result);
void  M68KEmu_FreeInputCallback(struct M68KEmuContext *ctx);
void  M68KEmu_FreeNestCpus(struct M68KEmuContext *ctx, struct M68KTaskState *ts);
void  M68KEmu_StopCpu(struct M68KEmuContext *ctx, void *cpu);
void  m68k_restore_windowptr(struct M68KEmuContext *ctx);
void  m68k_dump_callring(struct M68KEmuContext *ctx);
/* m68kemu_engine.c: the optional engine */
LONG  m68k_engine_select(struct M68KEmuContext *ctx);      /* M68KEMU_CPU; -1: the program is not run */
void  m68k_engine_close(struct M68KEmuContext *ctx);
void  m68k_engine_invalidate(struct M68KEmuContext *ctx);  /* 68k code was written */
void  m68k_engine_invalidate_range(struct M68KEmuContext *ctx, ULONG addr, ULONG size);
BOOL  m68k_engine_map(struct M68KEmuContext *ctx);
void  m68k_engine_report(struct M68KEmuContext *ctx);
void  m68k_engine_say(struct M68KEmuContext *ctx, const char *fmt, ...);
void  m68k_engine_note(struct M68KEmuContext *ctx, const char *fmt, ...);
const char *m68k_engine_name(struct M68KEmuContext *ctx);  /* the program, short enough for a line */
/* m68kemu_moira.cpp: the engine's accesses to the ranges the host has to see */
ULONG M68KEmu_EngineRead(APTR host_domain, APTR host_cpu, ULONG addr, ULONG width, ULONG pc, ULONG *value);
ULONG M68KEmu_EngineWrite(APTR host_domain, APTR host_cpu, ULONG addr, ULONG width, ULONG value, ULONG pc);
/* m68kemu_tasks.c */
struct M68KTaskState *m68k_ts(struct M68KEmuContext *ctx);       /* this task's state, made on first use */
struct M68KTaskState *m68k_ts_find(struct M68KEmuContext *ctx, struct Task *task);   /* NULL: not a task of the program */
void  m68k_chipset_wake_waiters(struct M68KEmuContext *ctx);
void  m68k_ts_main(struct M68KEmuContext *ctx);
void  m68k_ts_drop(struct M68KEmuContext *ctx);
void  m68k_context_hold(struct M68KEmuContext *ctx);
void  m68k_context_release(struct M68KEmuContext *ctx);
void  m68k_program_stop(struct M68KEmuContext *ctx, BOOL fault);
void  m68k_native_proc_exit(IPTR rc, IPTR data);
APTR  m68k_gfx_own(struct M68KEmuContext *ctx, ULONG size);
APTR  m68k_keep_forever(struct M68KEmuContext *ctx, APTR p);
void  m68k_sem_init(struct M68KEmuContext *ctx, ULONG ss);
BOOL  m68k_sem_obtain(struct M68KEmuContext *ctx, ULONG ss, BOOL shared, BOOL attempt);
void  m68k_sem_release(struct M68KEmuContext *ctx, ULONG ss);
void  m68k_sem_list(struct M68KEmuContext *ctx, ULONG list, BOOL obtain);
void  m68k_gfx_disown(struct M68KEmuContext *ctx, APTR p);
void  m68k_gil_init(struct M68KEmuContext *ctx);
void  m68k_gil_obtain(struct M68KEmuContext *ctx);
void  m68k_gil_publish_task(struct M68KEmuContext *ctx, struct Task *task, ULONG shadow);
/* IDNestCnt and TDNestCnt of the program's ExecBase follow ctx->disable and ctx->forbid */
void  m68k_nest_counts(struct M68KEmuContext *ctx);
void  m68k_gil_release(struct M68KEmuContext *ctx);
void  m68k_gil_release_wait(struct M68KEmuContext *ctx);
void  m68k_exec_wait_progress(struct M68KEmuContext *ctx, struct Task *task, BOOL safe);
void  m68k_gil_hold(struct M68KEmuContext *ctx);     /* the lock alone, for a task leaving the program */
void  m68k_gil_unhold(struct M68KEmuContext *ctx);
BOOL  m68k_gil_try_hold(struct M68KEmuContext *ctx, struct M68KInputOwner *owner);
BOOL  m68k_gil_hold_until(struct M68KEmuContext *ctx, struct IORequest *until);
void  m68k_gil_yield(struct M68KEmuContext *ctx);
BOOL  m68k_eng_wait_idle(struct M68KEmuContext *ctx);
BOOL  m68k_eng_wake_waiters(struct M68KEmuContext *ctx);
BOOL  m68k_port_is_68k(struct M68KEmuContext *ctx, ULONG mport);
ULONG m68k_port_getmsg(struct M68KEmuContext *ctx, ULONG mport);
BOOL  m68k_input_putmsg(struct M68KEmuContext *ctx, ULONG port, ULONG msg);
ULONG m68k_port_wait(struct M68KEmuContext *ctx, ULONG mport);
void  m68k_deliver(struct M68KEmuContext *ctx, ULONG mport, ULONG mmsg, UBYTE type);
struct MsgPort *m68k_port_twin(struct M68KEmuContext *ctx, ULONG mport, BOOL *own);
BOOL  m68k_port_has_twin(struct M68KEmuContext *ctx, ULONG mport);
BOOL  m68k_port_is_twin(const struct M68KEmuContext *ctx, const struct MsgPort *port);
void  m68k_port_twin_pin(struct M68KEmuContext *ctx, struct MsgPort *port);
BOOL  m68k_idcmp_delete(struct M68KEmuContext *ctx, struct MsgPort *port);
BOOL  m68k_window_detach(struct M68KEmuContext *ctx, struct Window *w, BOOL closing,
                         struct MsgPort **released, struct MsgPort **kept);
void  m68k_port_twins_freed(struct M68KEmuContext *ctx, ULONG start, ULONG end);
void  m68k_port_twins_cleanup(struct M68KEmuContext *ctx);
ULONG m68k_msg_from_native(struct M68KEmuContext *ctx, struct Message *m);
void  m68k_reply(struct M68KEmuContext *ctx, ULONG mmsg);
ULONG m68k_process_of(struct M68KEmuContext *ctx, struct Task *task);
ULONG m68k_task_shadow(struct M68KEmuContext *ctx, struct Task *task);
void  m68k_task_stack(struct M68KEmuContext *ctx, ULONG mtask, struct Task *task);
ULONG M68KEmu_RunTask(struct M68KEmuContext *ctx, ULONG entry, ULONG stacktop, const ULONG regs[15]);
void M68KEmu_RunExecTask(struct M68KEmuContext *ctx, ULONG entry, ULONG final, ULONG sp,
                        const ULONG regs[15]);
ULONG m68k_ioreq_of(struct M68KEmuContext *ctx, APTR native);
void  m68k_ioreq_out(struct M68KEmuContext *ctx, APTR native);
ULONG m68k_ioreq_getmsg(struct M68KEmuContext *ctx, struct Message *msg);
void  m68k_watchdog_stop(struct M68KEmuContext *ctx);
/* m68kemu_thunks.c */
void  m68k_asl_cleanup(struct M68KEmuContext *ctx);
void  m68k_publish_screens(struct M68KEmuContext *ctx, ULONG ib, struct Library *native);
void  m68k_publish_gfxbase(struct M68KEmuContext *ctx, ULONG gb, struct Library *native);
void  m68k_gfxbase_cleanup(struct M68KEmuContext *ctx);
void  m68k_own_rps_freed(struct M68KEmuContext *ctx, ULONG start, ULONG end);
void  m68k_own_rps_cleanup(struct M68KEmuContext *ctx);
void  m68k_pubscreen_list_release(struct M68KEmuContext *ctx);
#ifdef __cplusplus
}
#endif

static inline void *m68k_to_host(struct M68KEmuContext *ctx, ULONG addr)
{
    if (addr == 0 || addr >= ctx->mem_size) return NULL;
    return ctx->mem + addr;
}

/* Shadow-aware pointer resolution: shadow lookup first, then containment */
static inline void *m68k_to_host_or_shadow(struct M68KEmuContext *ctx, ULONG addr)
{
    if (addr == 0) return NULL;
    /* a handle for a native object handed out earlier */
    if (addr >= M68KEMU_HANDLE_BASE && ((addr - M68KEMU_HANDLE_BASE) & 3) == 0
        && (addr - M68KEMU_HANDLE_BASE) / 4 < ctx->num_handles && ctx->handles)
        return (void *)ctx->handles[(addr - M68KEMU_HANDLE_BASE) / 4];
    /* Check shadow table first */
    for (UWORD i = 0; i < ctx->num_shadows; i++)
        if (ctx->shadow_map[i].m68k_addr == addr)
            return ctx->shadow_map[i].native_ptr;
    /* Fall back to containment memory */
    if (addr >= ctx->mem_size) return NULL;
    return ctx->mem + addr;
}

static inline ULONG host_to_m68k(struct M68KEmuContext *ctx, void *ptr)
{
    if (ptr == NULL) return 0;
    return (ULONG)((UBYTE *)ptr - ctx->mem);
}

/* The 68k structure at this address has Task size even though its
   native runner is a DOS Process. */
static inline struct Task *m68k_exec_task_at(struct M68KEmuContext *ctx, ULONG addr)
{
    for (UWORD i = 0; i < ctx->num_shadows; i++)
        if (ctx->shadow_map[i].m68k_addr == addr && ctx->shadow_map[i].exec_task)
            return (struct Task *)ctx->shadow_map[i].native_ptr;
    return NULL;
}

static inline BOOL m68k_is_exec_task(struct M68KEmuContext *ctx, ULONG addr)
{
    return m68k_exec_task_at(ctx, addr) != NULL;
}

/* Check the whole access before adding to a 32-bit guest address. */
static inline BOOL m68k_in_mem(struct M68KEmuContext *ctx, ULONG addr, ULONG len)
{
    return addr && addr < ctx->mem_size && len <= ctx->mem_size - addr;
}

static inline UWORD m68k_read16(struct M68KEmuContext *ctx, ULONG addr)
{
    if (addr >= ctx->mem_size || ctx->mem_size - addr < 2) return 0;
    UBYTE *p = ctx->mem + addr;
    return (UWORD)((p[0] << 8) | p[1]);
}

static inline ULONG m68k_read32(struct M68KEmuContext *ctx, ULONG addr)
{
    if (addr >= ctx->mem_size || ctx->mem_size - addr < 4) return 0;
    UBYTE *p = ctx->mem + addr;
    return ((ULONG)p[0] << 24) | ((ULONG)p[1] << 16) |
           ((ULONG)p[2] << 8)  |  (ULONG)p[3];
}


/* Shared low-memory policy for accessors and transactional metadata writes.
   Bounds are checked by each caller before applying this address rule. */
static inline BOOL m68k_write_allowed(struct M68KEmuContext *ctx, ULONG addr)
{
    return !ctx->low_guard || addr >= 0x400 || addr == 0x28 || addr == 0x2C ||
        addr == 0x6C || addr == 0x10 || (addr >= 0x140 && addr < 0x190);
}

/* The program's own writes while low_guard is active: the reset vectors
   (0-7) and the emulator's stubs and cells (0x100-0x1BF) are not its to
   change; the rest of the vector table is. TRUE when a write of size bytes
   at addr touches one of the two. These are the two ranges that the CPU's
   write8 and write16 drop (m68kemu_moira.cpp); CopyMem asks about its span.
   (m68k_write_allowed() above is the rule for the thunks' own writes, and its
   0x140-0x18F is where the emulator writes those stubs.) */
static inline BOOL m68k_guest_write_guarded(struct M68KEmuContext *ctx, ULONG addr, ULONG size)
{
    return ctx->low_guard && size &&
        (addr < 8 || (addr < 0x1C0 && (addr >= 0x100 || size > 0x100 - addr)));
}

static inline void m68k_write16(struct M68KEmuContext *ctx, ULONG addr, UWORD val)
{
    if (addr >= ctx->mem_size || ctx->mem_size - addr < 2) return;
    if (!m68k_write_allowed(ctx, addr)) { m68k_low_write_trap(ctx, addr, "thunk"); return; }
    UBYTE *p = ctx->mem + addr;
    p[0] = (UBYTE)(val >> 8);
    p[1] = (UBYTE)(val);
}

static inline void m68k_write32(struct M68KEmuContext *ctx, ULONG addr, ULONG val)
{
    if (addr >= ctx->mem_size || ctx->mem_size - addr < 4) return;
    if (!m68k_write_allowed(ctx, addr)) { m68k_low_write_trap(ctx, addr, "thunk"); return; }
    UBYTE *p = ctx->mem + addr;
    p[0] = (UBYTE)(val >> 24);
    p[1] = (UBYTE)(val >> 16);
    p[2] = (UBYTE)(val >> 8);
    p[3] = (UBYTE)(val);
}

/* the emulator's own writes below 0x400: the guard is for the program's */
static inline void m68k_write32_raw(struct M68KEmuContext *ctx, ULONG addr, ULONG val)
{
    if (addr >= ctx->mem_size || ctx->mem_size - addr < 4) return;
    UBYTE *p = ctx->mem + addr;
    p[0] = (UBYTE)(val >> 24);
    p[1] = (UBYTE)(val >> 16);
    p[2] = (UBYTE)(val >> 8);
    p[3] = (UBYTE)(val);
}

#ifdef __cplusplus
extern "C" {
#endif

struct M68KEmuContext *M68KEmu_CreateContext(struct M68KEmuLibBase *base);
struct M68KEmuContext *M68KEmu_CreateContextWithStack(struct M68KEmuLibBase *base,
                                                  ULONG requested_stack);
void   M68KEmu_DestroyContext(struct M68KEmuContext *ctx);
LONG   M68KEmu_Execute(struct M68KEmuContext *ctx);
ULONG  M68KEmu_HeapAlloc(struct M68KEmuContext *ctx, ULONG size, ULONG requirements);
void   m68k_heap_track_add(struct M68KEmuContext *ctx, ULONG blk, ULONG addr, ULONG size);
void   m68k_heap_track_del(struct M68KEmuContext *ctx, ULONG blk);
BOOL   M68KEmu_HeapIsExact(const struct M68KEmuContext *ctx, ULONG addr, ULONG size);
BOOL   M68KEmu_HeapFreeExact(struct M68KEmuContext *ctx, ULONG addr, ULONG size);
ULONG  m68k_socket_open(struct M68KEmuContext *ctx, const char *name);   /* m68kemu_socket.c */
BOOL   m68k_socket_task_open(struct M68KEmuContext *ctx);
void   m68k_socket_task_close(struct M68KEmuContext *ctx);
void   m68k_socket_task_end(struct M68KEmuContext *ctx, struct M68KTaskState *ts);   /* m68kemu_socket.c */
void   M68KEmu_GuestObjectsFreed(struct M68KEmuContext *ctx, ULONG start, ULONG end);   /* m68kemu_boopsi.c */
IPTR   M68KEmu_GuestValue(struct M68KEmuContext *ctx, ULONG v, IPTR d);   /* m68kemu_boopsi.c: d, or 0 for an object a 68k class made */
void   M68KEmu_HeapFree(struct M68KEmuContext *ctx, ULONG addr, ULONG size);
ULONG  M68KEmu_HeapAvail(struct M68KEmuContext *ctx, ULONG reqs);
#ifndef HIDD_BM_PAD_MAGIC
#define HIDD_BM_PAD_MAGIC 0x6148   /* RDT2: as hidd/gfx.h, the pad of a HIDD (RTG) BitMap */
#endif

struct BitMap *m68k_bitmap_in(struct M68KEmuContext *ctx, ULONG mb, struct BitMap *scratch);
BOOL m68k_bitmap_classic_planar(const struct BitMap *bm);
BOOL m68k_bitmap_snapshot(struct M68KEmuContext *ctx, ULONG *planes, ULONG *planesize,
                          ULONG m, const struct BitMap *bm);
void m68k_bitmap_detach(struct M68KEmuContext *ctx, struct BitMap *bm);
void m68k_bitmap_cleanup(struct M68KEmuContext *ctx);
void m68k_sysrequest_cleanup(struct M68KEmuContext *ctx);
void m68k_pens_cleanup(struct M68KEmuContext *ctx);
void m68k_iffparse_cleanup(struct M68KEmuContext *ctx);
struct M68KHeapRegion *M68KEmu_HeapRegion(struct M68KEmuContext *ctx, ULONG addr);
ULONG  M68KEmu_HeapAllocAbs(struct M68KEmuContext *ctx, ULONG size, ULONG addr);
void   m68k_publish_base(struct M68KEmuContext *ctx, ULONG base, const char *name);
ULONG  M68KEmu_LoadHunks(struct M68KEmuContext *ctx, BPTR segList);
ULONG  M68KEmu_LoadHunksFromMemory(struct M68KEmuContext *ctx, UBYTE *data, LONG size);
BOOL   M68KEmu_ImageHunk(struct M68KEmuContext *ctx, ULONG data, ULONG *size, ULONG *next);
void   M68KEmu_FreeImage(struct M68KEmuContext *ctx, ULONG entry);
void   M68KEmu_FreeHunks(struct M68KEmuContext *ctx, ULONG entry);
ULONG  M68KEmu_SegListOut(struct M68KEmuContext *ctx, BPTR native);
BPTR   M68KEmu_SegListNative(struct M68KEmuContext *ctx, ULONG seglist);
BOOL   M68KEmu_SegListGuest(struct M68KEmuContext *ctx, ULONG seglist);
BOOL   M68KEmu_SegListTake(struct M68KEmuContext *ctx, ULONG seglist, struct M68KGuestSeg *to);
BOOL   M68KEmu_SegListRelease(struct M68KEmuContext *ctx, ULONG seglist);
void   M68KEmu_SegListFreeOwned(struct M68KEmuContext *ctx, struct M68KGuestSeg *seg);
void   M68KEmu_SegListsDone(struct M68KEmuContext *ctx);
ULONG  M68KEmu_LoadM68KLibrary(struct M68KEmuContext *ctx, const char *name, ULONG version);
ULONG  M68KEmu_AddLibrary(struct M68KEmuContext *ctx, ULONG lib);
BOOL   M68KEmu_InitStruct(struct M68KEmuContext *ctx, ULONG tab, ULONG mem);
ULONG  M68KEmu_MakeFunctions(struct M68KEmuContext *ctx, ULONG target, ULONG array, ULONG disp);
ULONG  M68KEmu_SetFunction(struct M68KEmuContext *ctx, ULONG lib, LONG offset, ULONG function);
ULONG  M68KEmu_MakeLibrary(struct M68KEmuContext *ctx, ULONG funcInit, ULONG structInit, ULONG libInit,
                           ULONG dataSize, ULONG segList);
ULONG  M68KEmu_SetupLibBase(struct M68KEmuContext *ctx, UWORD lib_id,
                             const char *name, UWORD num_vectors,
                             const struct M68KThunkEntry *thunks, ULONG num_thunks,
                             const struct M68KThunkEntry *gen_thunks, ULONG num_gen_thunks);
ULONG  M68KEmu_SetupDeviceOrResource(struct M68KEmuContext *ctx, const char *name,
                                     UWORD num_vectors, const struct M68KThunkEntry *thunks,
                                     ULONG num_thunks);

/* Lookup fake base by library name (used by OpenLibrary thunk) */
ULONG  M68KEmu_FindLibBase(struct M68KEmuContext *ctx, const char *name);

/* Open/register a library by name, return fake base (no cpu needed) */
ULONG  M68KEmu_OpenLibrary(struct M68KEmuContext *ctx, const char *name);

/* Scan containment memory for C startup auto-open tables and fill them */
void   M68KEmu_AutoOpenLibs(struct M68KEmuContext *ctx);

#ifdef __cplusplus
}
#endif

#endif
