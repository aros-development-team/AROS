/*
    Copyright (C) 2026, The AROS Development Team. All rights reserved.
    Author: Fabian Schmieder (@metaneutrons)

    m68kemu.library — RunHunk / RunFile entry points
*/

#include <aros/debug.h>
#include <exec/types.h>
#include <proto/exec.h>
#include <proto/dos.h>
#include <dos/dostags.h>
#include <string.h>
#include <stdio.h>

#include "m68kemu_intern.h"
#include "m68kemu_shadow.h"
#include "m68kemu_thunks.h"

/* ── Emulator child process entry point ────────────────────────── */

static LONG emu_proc_entry(void)
{
    struct Process *me = (struct Process *)FindTask(NULL);
    struct M68KEmuContext *ctx = (struct M68KEmuContext *)me->pr_Task.tc_UserData;

    if (!ctx) return -1;

    /* the Workbench startup message, where the program waits for it */
    if (ctx->wb_startup)
    {
        m68k_chipset_settings(ctx);
        ctx->wb_queued = TRUE;
        PutMsg(&me->pr_MsgPort, ctx->wb_startup);
    }
    ctx->exit_code = M68KEmu_Execute(ctx);
    m68k_wbstartup_done(ctx);
    m68k_home_done(ctx, m68k_main_home_borrowed(ctx));   /* this process's pr_HomeDir (and pr_CurrentDir) go when it ends */
    m68k_restore_windowptr(ctx);
    return ctx->exit_code;
}

/* ── Common setup + execution for both RunHunk and RunFile ─────── */

static LONG setup_and_execute(struct M68KEmuContext *ctx, ULONG entry,
                              CONST_STRPTR argPtr, ULONG argSize,
                              ULONG stackSize, const char *programName,
                              BPTR homeDir, struct M68KEmuLibBase *M68KEmuBase)
{
    ULONG m68k_sysbase, m68k_argptr;
    LONG result = -1;

    /* Set up fake exec.library base (lib_id=0) */
    m68k_sysbase = M68KEmu_SetupLibBase(ctx, 0, "exec.library",
                                         M68KEMU_MAX_LVO,
                                         m68kemu_thunks_exec,
                                         m68kemu_thunks_exec_count,
                                         m68kemu_thunks_exec_gen,
                                         m68kemu_thunks_exec_gen_count);
    if (!m68k_sysbase)
        return -1;

    /* Set up fake dos.library base (lib_id=1) */
    M68KEmu_SetupLibBase(ctx, 1, "dos.library",
                          M68KEMU_MAX_LVO,
                          m68kemu_thunks_dos,
                          m68kemu_thunks_dos_count,
                          m68kemu_thunks_dos_gen,
                          m68kemu_thunks_dos_gen_count);

    /* Write SysBase pointer at address 4 (AbsExecBase) */
    m68k_write32(ctx, 4, m68k_sysbase);

    /* Copy argument string into containment space */
    m68k_argptr = 0;
    if (argPtr && argSize > 0)
    {
        m68k_argptr = M68KEmu_HeapAlloc(ctx, argSize + 1, 0);
        if (m68k_argptr)
            CopyMem((APTR)argPtr, m68k_to_host(ctx, m68k_argptr), argSize);
    }

    if (programName)
    {
        snprintf(ctx->program_name, sizeof(ctx->program_name), "%s", programName);
    }

    /* C startup reads pr_Arguments from the initial Process shadow. */
    ctx->m68k_argptr  = m68k_argptr;
    ctx->m68k_argsize = argSize;

    /* Init ExecBase shadow data fields */
    shadow_init_execbase(ctx, m68k_sysbase, SysBase);

    /* Auto-open libraries referenced by C startup tables */
    M68KEmu_AutoOpenLibs(ctx);

    /* Store the remaining entry-point state; M68KEmu_Execute sets
       registers from this context after reset. */
    ctx->entry_point  = entry;
    ctx->m68k_sysbase = m68k_sysbase;

    /* If stackSize is 0, run directly (non-threaded) */
    if (stackSize == 0)
    {
        /* PROGDIR: is the program's own directory, not the caller's */
        BPTR oldHome = homeDir ? SetProgramDir(homeDir) : BNULL;
        LONG rc;

        m68k_home_caller_set(ctx, homeDir);   /* the caller's, put back and freed by its value */

        if (ctx->wb_startup)
        {
            m68k_chipset_settings(ctx);
            ctx->wb_queued = TRUE;
            PutMsg(&((struct Process *)FindTask(NULL))->pr_MsgPort, ctx->wb_startup);
        }
        rc = M68KEmu_Execute(ctx);
        m68k_wbstartup_done(ctx);
        m68k_home_caller_done(ctx, homeDir);   /* homeDir's slot goes before it is freed; a directory not put in stays */
        if (homeDir)
        {
            SetProgramDir(oldHome);
            UnLock(homeDir);
        }
        m68k_restore_windowptr(ctx);
        return rc;
    }

    /* Spawn emulator in its own AROS process.
     * NP_Synchronous=TRUE makes us block until the child exits.
     */
    {
        BPTR curdir = CurrentDir(BNULL);
        CurrentDir(curdir);  /* restore */

        BPTR dirlock = DupLock(curdir);
        struct Process *me = (struct Process *)FindTask(NULL);
        /* started from a Shell: the program checks pr_CLI to know it */
        IPTR is_cli = (me->pr_Task.tc_Node.ln_Type == NT_PROCESS && me->pr_CLI) ? TRUE : FALSE;

        struct TagItem tags[] = {
            { NP_Entry,       (IPTR)emu_proc_entry },
            { NP_Name,        (IPTR)"m68kemu" },
            { NP_Synchronous, TRUE },
            { NP_UserData,    (IPTR)ctx },
            { NP_FreeSeglist, FALSE },
            { NP_Input,       (IPTR)Input() },
            { NP_Arguments,   (IPTR)argPtr },
            { NP_CloseInput,  FALSE },
            { NP_Output,      (IPTR)Output() },
            { NP_CloseOutput, FALSE },
            /* Borrow all three caller streams; the child must not close them. */
            { NP_Error,       me->pr_Task.tc_Node.ln_Type == NT_PROCESS
                              ? (IPTR)me->pr_CES : (IPTR)BNULL },
            { NP_CloseError,  FALSE },
            { NP_CurrentDir,  (IPTR)dirlock },
            { homeDir ? NP_HomeDir : TAG_IGNORE, (IPTR)homeDir },
            { NP_Cli,         is_cli },
            { TAG_DONE,       0 }
        };

        struct Process *proc = CreateNewProc(tags);
        if (proc)
        {
            result = ctx->exit_code;
        }
        else
        {
            UnLock(dirlock);
            if (homeDir) UnLock(homeDir);
            result = -1;
        }
    }

    return result;
}

/*****************************************************************************

    NAME */
#include <proto/m68kemu.h>

        AROS_LH4(LONG, RunHunk,

/*  SYNOPSIS */
        AROS_LHA(BPTR,        segList,   D1),
        AROS_LHA(ULONG,       stackSize, D2),
        AROS_LHA(CONST_STRPTR, argPtr,   D3),
        AROS_LHA(ULONG,       argSize,   D4),

/*  LOCATION */
        struct M68KEmuLibBase *, M68KEmuBase, 5, M68kemu)

/*  FUNCTION
        Execute an m68k AmigaOS hunk binary under emulation.
        All library calls from the m68k code are trapped and
        dispatched to native AROS implementations.

    INPUTS
        segList   - Loaded m68k hunk segment list (from LoadSeg)
        stackSize - Stack size for the emulated process
        argPtr    - Command arguments string
        argSize   - Length of arguments

    RESULT
        Return code from the m68k program, or -1 on failure.

*****************************************************************************/
{
    AROS_LIBFUNC_INIT

    struct M68KEmuContext *ctx;
    struct Process *me = (struct Process *)FindTask(NULL);
    struct Message *wb = NULL;
    ULONG entry;
    LONG result = -1;
    BOOL refused;

    /* started from Workbench: its startup message is taken before the
       first DOS call of this process, as the native startup code does */
    if (me->pr_Task.tc_Node.ln_Type == NT_PROCESS && !me->pr_CLI)
    {
        WaitPort(&me->pr_MsgPort);
        wb = GetMsg(&me->pr_MsgPort);
    }
    ctx = M68KEmu_CreateContextWithStack(M68KEmuBase, stackSize);
    if (!ctx)
    {
        if (wb)
            ReplyMsg(wb);
        return -1;
    }
    ctx->wb_startup = wb;

    {
        char tracebuf[4];
        if (GetVar((CONST_STRPTR)"M68KEMU_TRACE", (STRPTR)tracebuf, sizeof(tracebuf), 0) > 0)
        {
            if (tracebuf[0] == 'm') ctx->trace_after_msg = TRUE;    /* "msg": start at the first IntuiMessage */
            else if (tracebuf[0] == 'e') ctx->trace_end = TRUE;     /* "end": the last calls when it ends */
            else ctx->trace_calls = TRUE;
        }
    }

    /* M68KEMU_CPU: the interpreter, or an engine under it (m68kemu_engine.c) */
    refused = m68k_engine_select(ctx) < 0;
    entry = refused ? 0 : M68KEmu_LoadHunks(ctx, segList);
    if (ctx->trace_calls) bug("[m68kemu] TRACE build " __DATE__ " " __TIME__ " RunHunk seglist %p stack %u args %u -> entry %08x\n",
        BADDR(segList), (unsigned)stackSize, (unsigned)argSize, (unsigned)entry);
    if (entry)
    {
        char name[108];
        /* the Shell's command name, or the task name, for messages */
        if (!GetProgramName((STRPTR)name, sizeof(name)) || !name[0])
        {
            struct Task *me = FindTask(NULL);
            snprintf(name, sizeof(name), "%s", me->tc_Node.ln_Name ? me->tc_Node.ln_Name : "");
        }
        result = setup_and_execute(ctx, entry, argPtr, argSize,
                                   stackSize, name[0] ? name : NULL, BNULL, M68KEmuBase);
    }
    m68k_wbstartup_done(ctx);
    if (ctx->eng_refused)                               /* found when the program's CPU was made */
        refused = TRUE;
    m68k_context_release(ctx);
    if (refused)
        SetIoErr(ERROR_INVALID_RESIDENT_LIBRARY);       /* M68KEMU_CPU asked for what is not there */
    return result;

    AROS_LIBFUNC_EXIT
}

/*****************************************************************************
    RunFile — load and execute an m68k hunk binary from a file path
*****************************************************************************/
#include <proto/m68kemu.h>

        AROS_LH4(LONG, RunFile,
        AROS_LHA(CONST_STRPTR, fileName, D1),
        AROS_LHA(ULONG,       stackSize, D2),
        AROS_LHA(CONST_STRPTR, argPtr,   D3),
        AROS_LHA(ULONG,       argSize,   D4),
        struct M68KEmuLibBase *, M68KEmuBase, 6, M68kemu)
{
    AROS_LIBFUNC_INIT

    struct M68KEmuContext *ctx;
    BPTR fh;
    LONG fileSize;
    UBYTE *fileData;
    ULONG entry;
    LONG result = -1;
    BOOL refused;

    fh = Open(fileName, MODE_OLDFILE);
    if (!fh) return -1;

    Seek(fh, 0, OFFSET_END);
    fileSize = Seek(fh, 0, OFFSET_BEGINNING);
    if (fileSize <= 0) { Close(fh); return -1; }

    fileData = (UBYTE *)AllocMem(fileSize, MEMF_ANY);
    if (!fileData) { Close(fh); return -1; }

    if (Read(fh, fileData, fileSize) != fileSize)
    { FreeMem(fileData, fileSize); Close(fh); return -1; }
    Close(fh);

    ctx = M68KEmu_CreateContextWithStack(M68KEmuBase, stackSize);
    if (!ctx) { FreeMem(fileData, fileSize); return -1; }

    refused = m68k_engine_select(ctx) < 0;
    entry = refused ? 0 : M68KEmu_LoadHunksFromMemory(ctx, fileData, fileSize);
    FreeMem(fileData, fileSize);

    if (entry)
    {
        BPTR lock = Lock(fileName, SHARED_LOCK);
        BPTR homeDir = lock ? ParentDir(lock) : BNULL;
        UnLock(lock);
        result = setup_and_execute(ctx, entry, argPtr, argSize,
                                   stackSize, fileName, homeDir, M68KEmuBase);
    }

    if (ctx->eng_refused)
        refused = TRUE;
    m68k_context_release(ctx);
    if (refused)
        SetIoErr(ERROR_INVALID_RESIDENT_LIBRARY);
    return result;

    AROS_LIBFUNC_EXIT
}
