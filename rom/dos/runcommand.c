/*
    Copyright (C) 1995-2027, The AROS Development Team. All rights reserved.

    Desc: Execute a loaded command synchronously
*/

#include <aros/debug.h>

#include <proto/exec.h>
#include <proto/dos.h>
#define __M68KEMU_NOLIBBASE__
#include <proto/m68kemu.h>

#include <exec/memory.h>
#include <utility/tagitem.h>
#include <dos/stdio.h>

#include "dos_intern.h"

/*
 * Called when a process gets a seglist to unload at its end. If the creator
 * runs in a command, keep the seglist until that command has returned.
 * Returns FALSE if there is no memory.
 */
BOOL internal_HoldSegList(BPTR seglist, struct DosLibrary *DOSBase)
{
    struct Process *me = (struct Process *)FindTask(NULL);
    struct RunningCommand *rc;
    struct HeldSegList *held;

    /*
     * Not with the semaphore held: when memory is low, AllocVec() can expunge
     * a library, and UnLoadSeg() needs the semaphore too.
     */
    held = AllocVec(sizeof(struct HeldSegList), MEMF_ANY);
    if (!held)
        return FALSE;
    held->hs_SegList = seglist;
    held->hs_Unload = FALSE;

    ObtainSemaphore(&IDosBase(DOSBase)->segsem);
    /* The newest one comes first, so this finds the innermost command */
    ForeachNode(&IDosBase(DOSBase)->running, rc)
    {
        if (rc->rc_Process == me)
        {
            AddTail((struct List *)&rc->rc_Held, (struct Node *)held);
            held = NULL;
            break;
        }
    }
    ReleaseSemaphore(&IDosBase(DOSBase)->segsem);

    /* The creator does not run in a command */
    FreeVec(held);

    return TRUE;
}

/* Unload the seglist of a process that ends, or leave it to RunCommand(). */
void internal_UnLoadProcessSeg(BPTR seglist, struct DosLibrary *DOSBase)
{
    struct RunningCommand *rc;
    struct HeldSegList *held;
    BOOL unload = TRUE;

    ObtainSemaphore(&IDosBase(DOSBase)->segsem);
    ForeachNode(&IDosBase(DOSBase)->running, rc)
    {
        ForeachNode(&rc->rc_Held, held)
        {
            if (held->hs_SegList == seglist)
            {
                held->hs_Unload = TRUE;
                unload = FALSE;
                break;
            }
        }
        if (!unload)
            break;
    }
    ReleaseSemaphore(&IDosBase(DOSBase)->segsem);

    if (unload)
        UnLoadSeg(seglist);
}

static struct RunningCommand *command_begin(struct Process *me, struct DosLibrary *DOSBase)
{
    struct RunningCommand *rc = AllocVec(sizeof(struct RunningCommand), MEMF_ANY);

    if (rc)
    {
        rc->rc_Process = me;
        NEWLIST((struct List *)&rc->rc_Held);

        ObtainSemaphore(&IDosBase(DOSBase)->segsem);
        AddHead((struct List *)&IDosBase(DOSBase)->running, (struct Node *)rc);
        ReleaseSemaphore(&IDosBase(DOSBase)->segsem);
    }

    return rc;
}

static void command_end(struct RunningCommand *rc, struct DosLibrary *DOSBase)
{
    struct HeldSegList *held;

    /* From here on the processes unload their seglists themselves */
    ObtainSemaphore(&IDosBase(DOSBase)->segsem);
    Remove((struct Node *)rc);
    ReleaseSemaphore(&IDosBase(DOSBase)->segsem);

    while ((held = (struct HeldSegList *)RemHead((struct List *)&rc->rc_Held)) != NULL)
    {
        if (held->hs_Unload)
            UnLoadSeg(held->hs_SegList);
        FreeVec(held);
    }

    FreeVec(rc);
}

/*****************************************************************************

    NAME */
#include <proto/dos.h>

        AROS_LH4(LONG, RunCommand,

/*  SYNOPSIS */
        AROS_LHA(BPTR,   segList,   D1),
        AROS_LHA(ULONG,  stacksize, D2),
        AROS_LHA(CONST_STRPTR, argptr,    D3),
        AROS_LHA(ULONG,  argsize,   D4),

/*  LOCATION */
        struct DosLibrary *, DOSBase, 84, Dos)

/*  FUNCTION
        RunCommand() will run the command loaded in the |segList| with the
        arguments specified with a new stack of |stacksize| bytes. Note
        that the stacksize may be extended if this is required.

        The return code of the command run will be returned.

        This call will not return until the command has completed.

    INPUTS
        segList         - segment of program to run.
        stacksize       - size of the stack to use.
        argptr          - pointer to NULL-terminated arguments.
        argsize         - size of the arguments string.

    RESULT
        The return code from the program, or -1 if the command could not be
        started (e.g. no memory for the stack). See also IoErr().

    NOTES
        Programs expect the argument string to end with a newline ('\n')
        character (ReadArgs() requires it to work properly).

    EXAMPLE

    BUGS

    SEE ALSO
        SystemTagList(), CreateNewProc()

    INTERNALS
        A command that detaches itself gives its seglist to a new process,
        see compiler/startup/detach.c. That process may end before the
        command has returned, so its seglist is unloaded here in that case.

*****************************************************************************/
{
    AROS_LIBFUNC_INIT

    /* Get pointer to process structure */
    struct Process *me=(struct Process *)FindTask(NULL);
    volatile APTR oldReturnAddr;
    STRPTR oldargs;
    struct StackSwapStruct sss;
    struct StackSwapArgs args;
    struct RunningCommand *running;
    UBYTE *stack;
    LONG ret;
#if !(AROS_FLAVOUR & AROS_FLAVOUR_BINCOMPAT)
    IPTR elfinfo = 0;
#if !defined(__mc68000__)
    IPTR hunkinfo = 0;
#endif
    struct TagItem segtags[] =
    {
        { GSLI_ElfHandle,       (IPTR)&elfinfo  },
#if !defined(__mc68000__)
        { GSLI_68KHUNK,         (IPTR)&hunkinfo },
#endif
        { TAG_DONE,             0               }
    };
#endif
    D(BOOL injected;)
    APTR seccookie = NULL;
    struct Library *M68KEmuBase = NULL;

    ASSERT_VALID_PROCESS(me);

#if !(AROS_FLAVOUR & AROS_FLAVOUR_BINCOMPAT)
    D(bug("[DOS] %s: seglist @ 0x%p\n", __func__, segList);)
    if (GetSegListInfo(segList, segtags))
    {
        D(bug("[DOS] %s: elfinfo == 0x%p\n", __func__, elfinfo);)
        if (!elfinfo)
        {
#if !defined(__mc68000__)
            if (hunkinfo)
                M68KEmuBase = OpenLibrary("m68kemu.library", 0);
            if (!M68KEmuBase)
#endif
            /* Segment is tracked by LoadSeg but is not ELF.
             * Reject unsupported formats (e.g. 68k HUNK without emulator). */
            return -1;
        }
    }
    /* If GetSegListInfo returns 0, segment is not tracked by LoadSeg
     * (e.g. internal/ROM resident command) - allow execution. */
#endif

    running = command_begin(me, DOSBase);
    if (running == NULL)
    {
#if !defined(__mc68000__)
        if (M68KEmuBase)
            CloseLibrary(M68KEmuBase);
#endif
        SetIoErr(ERROR_NO_FREE_STORE);
        return -1;
    }

    if (M68KEmuBase)
        stack = NULL;
    else
    {
        if(stacksize < PROC_STACKSIZE)
            stacksize = PROC_STACKSIZE;

        stack=(UBYTE *)AllocMem(stacksize,MEMF_ANY);
        if(stack==NULL)
        {
            command_end(running, DOSBase);
            SetIoErr(ERROR_NO_FREE_STORE);
            return -1;
        }

        sss.stk_Lower=stack;
        sss.stk_Upper=stack+stacksize;
        sss.stk_Pointer = sss.stk_Upper;
    }

    oldargs=me->pr_Arguments;
    me->pr_Arguments=(STRPTR)argptr;

    /*
     * Inject command arguments to the beginning of input handle. Guru Book mentions this.
     * This fixes for example AmigaOS' C:Execute
     */
    D(bug("RunCommand: segList @%p I=0x%p O=%p Args='%*s' Argsize=%u\n", BADDR(segList), Input(), Output(), argsize, argptr, argsize));
    D(injected = ) vbuf_inject(Input(), argptr, argsize);
    D(bug("RunCommand: Arguments %sinjected into FileHandle %p\n", injected ? "" : "not ", Input()));

    /* pr_ReturnAddr is set by CallEntry routine */
    oldReturnAddr = me->pr_ReturnAddr;

    args.Args[0] = (IPTR)argptr;
    args.Args[1] = argsize;
    args.Args[2] = (IPTR)AROS_SEG_DATA(segList);
    args.Args[3] = (IPTR)me;

    /* Multi-user: a setuid executable runs with the owner of its file */
    if (SECURITY_ACTIVE)
        seccookie = secSetUIDBegin(segList);

#if !defined(__mc68000__)
    if (M68KEmuBase)
    {
        ret = RunHunk(segList, stacksize, argptr, argsize);
        CloseLibrary(M68KEmuBase);
    }
    else
#endif
    ret = NewStackSwap(&sss, CallEntry, &args);

    if (seccookie)
        secSetUIDEnd(seccookie);

    me->pr_ReturnAddr = oldReturnAddr;
    me->pr_Arguments  = oldargs;

    {
        /* The command's secondary result, see below */
        LONG result2 = IoErr();

        command_end(running, DOSBase);
        SetIoErr(result2);
    }

    /* Flush the current CLI input stream
     * NOTE: AmigaOS 3.1's C:Execute closes Input(),
     *       so we need to catch that here.
     */
    if (Input())
    {
        struct FileHandle *in = (struct FileHandle *)BADDR(Input());
        if (in->fh_Func3 != -1)
        {
            /* IoErr() is the command's secondary result. The flush seeks
             * back over arguments the command did not read, and on a
             * stream that cannot seek it fails with an error of its own.
             */
            LONG result2 = IoErr();

            Flush(Input());
            SetIoErr(result2);
        }
    }

    if (stack)
        FreeMem(stack,stacksize);
    
    return ret;
    
    AROS_LIBFUNC_EXIT
    
} /* RunCommand */
