/*
    Copyright (C) 2008-2026, The AROS Development Team. All rights reserved.
*/

#include <aros/debug.h>

#include <proto/exec.h>
#include <proto/dos.h>
#include <proto/stdc.h>
#include <exec/exec.h>
#include <exec/tasks.h>
#include <dos/dos.h>
#include <libraries/stdc.h>
#include <aros/cpu.h>
#include <aros/startup.h>

#include <sys/types.h>
#include <unistd.h>
#include <setjmp.h>
#include <errno.h>
#include <assert.h>
#include <stdlib.h>
#include <stdio.h>

#include "__posixc_intbase.h"
#include "__posixc_env.h"
#include "__fdesc.h"
#include "__vfork.h"
#include "__exec.h"


#define VFORK_USE_INLINECOPY
#if defined(VFORK_USE_INLINECOPY)
/* NB: use (IPTR)(a)/(IPTR)(b), NOT (IPTR)(&a)/(&b).  jmp_buf is an array type
 * (struct __jmp_buf[1]), so a jmp_buf function parameter (e.g. __vfork's 'env')
 * decays to a pointer; &env is then the address of the pointer VARIABLE (stack
 * garbage), not the jmp_buf it points to.  An array argument decays to its data
 * address and a pointer argument already is that address, so dropping the '&'
 * is correct for every caller (arrays and decayed pointers alike).  With '&'
 * the saved context copied from a decayed 'env' was corrupt, so the subsequent
 * vfork_longjmp() jumped through a bad frame -> SP out of stack limits / SIGSEGV
 * whenever a program (e.g. git) called fork(). */
#define _VFORK_COPYENV(a,b) \
({ \
    int _i; \
    for (_i = 0; _i < sizeof(jmp_buf); _i++) \
        *((UBYTE *)((IPTR)(a) + _i)) = *((UBYTE *)((IPTR)(b) + _i)); \
})
#else
#define _VFORK_COPYENV(a,b)      *(a) = *(b)
#endif

/*****************************************************************************

    NAME
#include <unistd.h>

        pid_t vfork(

    SYNOPSIS
        void)

    FUNCTION
        Function to create a subprocess of the current process.

        This is there to ease porting of software using the fork()/vfork()
        POSIX functions. Due to a different memory and process model, fork()
        is not implemented at the moment in the C library. vfork() is provided
        with some extended functionality. In the POSIX standard the only
        guaranteed functionality for vfork() is to have an exec*() function or
        exit() called right after the vfork() in the child.

        Extra functionality for vfork():
        - The child has its own memory heap; memory allocation/deallocation
          is allowed and the heap will be removed when calling _exit() or will
          be used for the code started by the exec*() functions.
        - The child will have a copy of the file descriptors as specified by
          the POSIX standard for the fork() function. File I/O is possible in
          the child, as is file manipulation with dup() etc.

        Difference with fork():
        - The virtual memory heap is not duplicated as in POSIX but the memory
          is shared between parent and child. AROS lives in one big single
          memory region so changes to memory in the child are also seen by the
          parent.

        Behavior for other resources not described in this doc may not be
        relied on for future compatibility.

    INPUTS
        -

    RESULT
        -1: error, no child is started; errno will be set.
        0: Running in child
        >0: Running in parent, pid of child is return value.

    NOTES
        Current implementation of vfork() will only really start running things
        in parallel on an exec*() call. After vfork(), child code will run until
        _exit() or exec*(). With _exit(), the child will exit and the parent
        will continue; with exec*(), the child will be detached and the parent
        will continue.

    EXAMPLE

    BUGS

    SEE ALSO
        execl(), execve(), execlp(), execv(), execvp()

    INTERNALS

******************************************************************************/

/* The following functions are used to update the child's and parent's privdata
   for the parent pretending to be running as child and for the child to take
   over. It is called in the following sequence:
   parent_enterpretendchild() is called in vfork() so the parent pretends to be
   running as child; child_takeover() is called by child if exec*() so it can
   continue from the parent state; parent_leavepretendchild() is called by
   parent to switch back to be running as parent
*/
static void parent_enterpretendchild(struct vfork_data *udata);
static void child_takeover(struct vfork_data *udata);
static void parent_leavepretendchild(struct vfork_data *udata);
static void parent_createchild(struct vfork_data *udata);

static __attribute__((noinline)) void __vfork_exit_controlled_stack(struct vfork_data *udata);

/* __stdc_set_exitjmp_owner() came with stdc.library 0.56. */
static struct Task *__vfork_set_exitjmp_owner(struct Task *task)
{
    struct Library *base = (struct Library *)__aros_getbase_StdCBase();

    if (base && (base->lib_Version > 0 || base->lib_Revision >= 56))
        return __stdc_set_exitjmp_owner(task);

    return NULL;
}

LONG launcher()
{
    D(bug("launcher: Entered child launcher, ThisTask=%p\n", FindTask(NULL)));

    struct Task *this = FindTask(NULL);
    struct vfork_data *udata = this->tc_UserData;
    BYTE child_signal;
    struct PosixCIntBase *PosixCBase = NULL;
    jmp_buf exec_exitjmp; /* jmp_buf for when calling __exec_do */
    int exec_error; /* errno for when calling __exec_do */
    LONG ret = 0;

    /* Allocate signal for parent->child communication */
    child_signal = udata->child_signal = AllocSignal(-1);
    D(bug("launcher: Allocated child signal: %d\n", udata->child_signal));
    if (udata->child_signal == -1)
    {
        /* Lie */
        udata->child_errno = ENOMEM;
        SETCHILDSTATE(CHILD_STATE_SETUP_FAILED);
        Signal(udata->parent, 1 << udata->parent_signal);
        return -1;
    }

    /* TODO: Can we avoid opening posixc.library for child process? */
    PosixCBase = (struct PosixCIntBase *)OpenLibrary((STRPTR) "posixc.library", 0);
    if (PosixCBase)
    {
        PosixCBase->PosixCBase.StdCBase = (struct StdCBase *)OpenLibrary((STRPTR) "stdc.library", 0);
        /* posixc_startup wires StdCIOBase for regularly-started programs; this
           launcher Task has no such startup, and __exec_prepare reaches it via
           __posixc_get_environptr (which crashed on a NULL StdCIOBase). */
        PosixCBase->PosixCBase.StdCIOBase = (struct StdCIOBase *)OpenLibrary((STRPTR) "stdcio.library", 0);
        if (!PosixCBase->PosixCBase.StdCBase || !PosixCBase->PosixCBase.StdCIOBase)
        {
            if (PosixCBase->PosixCBase.StdCIOBase)
                CloseLibrary((struct Library *)PosixCBase->PosixCBase.StdCIOBase);
            if (PosixCBase->PosixCBase.StdCBase)
                CloseLibrary((struct Library *)PosixCBase->PosixCBase.StdCBase);
            CloseLibrary((struct Library *)PosixCBase);
            PosixCBase = NULL;
        }
        else
            /* Our bases share the parent's pool (see __posixc_publish_stdbases);
               a program exec'd here must get a pool of its own. */
            __posixc_inherit_mempool(PosixCBase->PosixCBase.StdCBase, 0);
    }
    if (!PosixCBase)
    {
        D(bug("launcher:Failed to open libraries!\n"));
        FreeSignal(child_signal);
        udata->child_errno = ENOMEM;
        SETCHILDSTATE(CHILD_STATE_SETUP_FAILED);
        Signal(udata->parent, 1 << udata->parent_signal);
        return -1;
    }
    D(bug("launcher: Opened PosixCBase: %x, StdCBase: %x\n",
          PosixCBase, PosixCBase->PosixCBase.StdCBase
    ));

    udata->child_posixcbase = PosixCBase;

    if (setjmp(exec_exitjmp) == 0)
    {
        APTR exec_id = NULL;

        /* Setup complete, signal parent */
        D(bug("launcher: Signaling parent that we finished setup\n"));
        SETCHILDSTATE(CHILD_STATE_SETUP_FINISHED);
        Signal(udata->parent, 1 << udata->parent_signal);

        /* The parent may call exec any number of times before one succeeds
           or it exits: an exec that fails returns to the caller, which goes
           on running as the child. */
        for (;;)
        {
            D(bug("launcher: Child waiting for exec or exit\n"));
            Wait(1 << child_signal);
            ASSERTPARENTSTATE(PARENT_STATE_EXEC_CALLED | PARENT_STATE_EXIT_CALLED);
            PRINTSTATE;

            if (!udata->child_executed)
                break;

            child_takeover(udata);

            /* Filenames passed from parent obey parent's doupath */

            PosixCBase->doupath = udata->parent_posixcbase->doupath;
            D(bug("launcher: doupath == %d for __exec_prepare()\n", PosixCBase->doupath));

            exec_id = udata->exec_id = __exec_prepare(
                udata->exec_filename,
                0,
                udata->exec_argv,
                udata->exec_envp
            );

            /* Reset handling of upath */
            PosixCBase->doupath = 0;
            udata->child_errno = errno;

            D(bug("launcher: informing parent that we have run __exec_prepare\n"));
            /* Inform parent that we have run __exec_prepare */
            SETCHILDSTATE(CHILD_STATE_EXEC_PREPARE_FINISHED);
            Signal(udata->parent, 1 << udata->parent_signal);

            if (exec_id)
                break;

            D(bug("launcher: __exec_prepare returned with an error\n"));
        }

        if (exec_id)
        {
            /* Wait 'till __exec_do() is called on parent process */
            D(bug("launcher: Waiting parent to get the result\n"));
            Wait(1 << child_signal);
            ASSERTPARENTSTATE(PARENT_STATE_EXEC_DO_FINISHED);
            PRINTSTATE;

            D(bug("launcher: informing parent that we won't use udata anymore\n"));
            /* Inform parent that we won't use udata anymore */
            SETCHILDSTATE(CHILD_STATE_UDATA_NOT_USED);
            Signal(udata->parent, 1 << udata->parent_signal);

            /* udata may be freed from here on: the parent frees it once it
               has stopped pretending, which it may do before this process
               gets to wait. */
            D(bug("launcher: waiting for parent to be after _exit()\n"));
            Wait(1 << child_signal);

            D(bug("launcher: catch _exit()\n"));
            __stdc_program_startup(exec_exitjmp, &exec_error);

            D(bug("launcher: executing command\n"));
            __exec_do(exec_id);

            assert(0); /* Should not be reached */
        }
        else /* !udata->child_executed */
        {
            D(bug("launcher: child not executed\n"));

            D(bug("launcher: informing parent that we won't use udata anymore\n"));
            /* Inform parent that we won't use udata anymore */
            SETCHILDSTATE(CHILD_STATE_UDATA_NOT_USED);
            Signal(udata->parent, 1 << udata->parent_signal);

            /* The parent keeps running on this process's library bases
               until it has stopped pretending to be the child; they must
               stay open until then. udata may be freed from here on. */
            D(bug("launcher: waiting for parent to be after _exit()\n"));
            Wait(1 << child_signal);
        }
    }
    else
    {
        /* child exited */
        D(bug("launcher: catched _exit(), errno=%d\n", exec_error));
        /* Return the exec'd program's status to the parent. */
        ret = exec_error;
    }

    D(bug("launcher: freeing child_signal\n"));
    FreeSignal(child_signal);

    D(bug("launcher: closing libraries\n"));
    CloseLibrary((struct Library *)PosixCBase->PosixCBase.StdCIOBase);
    CloseLibrary((struct Library *)PosixCBase->PosixCBase.StdCBase);
    CloseLibrary((struct Library *)PosixCBase);
    
    D(bug("Child Done\n"));

    return ret;
}

/* This can be good for debugging */
#ifdef __arm__
#define SP 8
#define ALT 27
#endif

#ifndef SP
#define SP  _JMPLEN - 1
#define ALT _JMPLEN - 1
#endif

pid_t __vfork(jmp_buf env)
{
    struct PosixCIntBase *PosixCBase =
        (struct PosixCIntBase *)__aros_getbase_PosixCBase();
    struct Task *this = FindTask(NULL);
    struct ETask *etask = NULL;
    struct vfork_data *udata = AllocMem(sizeof(struct vfork_data), MEMF_ANY | MEMF_CLEAR);
    if (udata == NULL)
    {
        errno = ENOMEM;
        vfork_longjmp(env, -1);
    }
    D(bug("__vfork: Parent: allocated udata %p, jmp_buf %p\n", udata, udata->vfork_jmp));
    _VFORK_COPYENV(udata->vfork_jmp,env);

    D(bug("__vfork: Parent: initial jmp_buf %p\n", env));
    D(bug("__vfork: Parent: ip: %p, stack: %p, alt: 0x%p\n", env->retaddr, env->regs[SP], env->regs[ALT]));
    D(bug("__vfork: Parent: Current altstack 0x%p\n", *((void **) this->tc_SPLower)));
    D(hexdump(env, 0, sizeof(jmp_buf) + sizeof(void *) * 4));

    udata->parent = this;
    udata->prev = PosixCBase->vfork_data;

    D(bug("__vfork: Parent: Saved old parent's vfork_data: %p\n", udata->prev));
    udata->parent_posixcbase = PosixCBase;

    parent_createchild(udata);

    D(bug("__vfork: Parent: Setting jmp_buf at %p\n", udata->parent_newexitjmp));
    if (setjmp(udata->parent_newexitjmp) == 0)
    {
        udata->parent_olderrorptr = __stdc_set_errorptr(&udata->child_error);
        /* A pthread opens stdc without program startup. It has a valid
           jmp_buf storage area, but no program-result pointer to inherit. */
        udata->child_error = udata->parent_olderrorptr
            ? *udata->parent_olderrorptr : 0;
        /* __stdc_set_exitjmp() makes this task the one exit() jumps in;
           remember which it was, to put it back with the jmp_buf. */
        udata->parent_oldexitjmp_owner = __vfork_set_exitjmp_owner(udata->parent);
        __stdc_set_exitjmp(udata->parent_newexitjmp, udata->parent_oldexitjmp);

        parent_enterpretendchild(udata);

        D(bug("__vfork: ParentPretendingChild(%p) jumping to jmp_buf %p\n",
              udata->parent, &udata->vfork_jmp
        ));
        D(bug("__vfork: ip: %p, stack: %p alt: %p\n",
              udata->vfork_jmp[0].retaddr, udata->vfork_jmp[0].regs[SP],
              udata->vfork_jmp[0].regs[ALT]
        ));

        vfork_longjmp(udata->vfork_jmp, 0);
        assert(0); /* not reached */
        return (pid_t) 0;
    }
    else /* setjmp() != 0; _exit() was called */
    {
        D(bug("__vfork: ParentPretendingChild: exiting or executed\n"));

        /* Stack may have been overwritten when we return here,
         * we jump to here from a function lower in the call chain
         */
        PosixCBase = (struct PosixCIntBase *)__aros_getbase_PosixCBase();
        udata = PosixCBase->vfork_data;

        D(bug("__vfork: ParentPretendingChild: vfork_data = %x\n", udata));

        if (!udata->child_executed)
        {
            D(bug("__vfork: ParentPretendingChild: not executed\n"));

            /* et_Result is normally set in startup code but no exec was performed
               so we have to mimic the startup code
             */
            etask = GetETask(udata->child);
            if (etask)
                etask->et_Result1 = udata->child_error;

            D(bug("__vfork: ParentPretendingChild: Signaling child %p, signal %d\n", udata->child, udata->child_signal));
            SETPARENTSTATE(PARENT_STATE_EXIT_CALLED);
            Signal(udata->child, 1 << udata->child_signal);
        }

        D(bug("__vfork: ParentPretendingChild: Waiting for child to finish using udata, me=%p, signal %d\n", FindTask(NULL),
                udata->parent_signal));
        /* Wait for child to finish using udata */
        Wait(1 << udata->parent_signal);
        ASSERTCHILDSTATE(CHILD_STATE_UDATA_NOT_USED);
        PRINTSTATE;

        D(bug("__vfork: ParentPretendingChild: fflushing\n"));
        fflush(NULL);

        __vfork_exit_controlled_stack(udata);

        assert(0); /* not reached */
        return (pid_t) 1;
    }
}

/*
 * The sole purpose of this function is to enable control over allocation of dummy and env.
 * Previously they were allocated in the ending code of __vfork function. On ARM however
 * this was causing immediate allocation of space at entry to the __vfork function. Moreover
 * the jmp_buf is aligned(16) and as such is represented on the stack as a pointer to stack
 * region instead of offset from stack base.
 *
 * The exit block of __vfork function represents code that underwent a number of longjumps. The
 * stack there is not guaranteed to be preserved, thus the on-stack pointer representing dummy
 * and env were also damaged. Extracting the code below allows to control when the variables
 * are allocated (as long as the function remains not inlined).
 */
static __attribute__((noinline)) void __vfork_exit_controlled_stack(struct vfork_data *udata)
{
    jmp_buf dummy;
    jmp_buf env;

    D(bug("__vfork: ParentPretendingChild: freeing parent signal\n"));
    FreeSignal(udata->parent_signal);

    errno = udata->child_errno;

    /* leavepretendchild will restore old StdCBase and thus also
       old startup jmp_buf.
       This is also the reason this function has to be called before
       signaling child that we are after _exit().
    */
    parent_leavepretendchild(udata);

    /* The child may end as soon as it is signalled below */
    pid_t child_id = GetETaskID(udata->child);

    /* The child waits for this before it closes its library bases, whether
       or not it was executed. */
    D(bug("__vfork: Inform child that we are after _exit()\n"));
    SETPARENTSTATE(PARENT_STATE_STOPPED_PRETENDING);
    Signal(udata->child, 1 << udata->child_signal);

    D(bug("__vfork: Parent: restoring startup buffer\n"));
    /* Restore parent errorptr and startup buffer */
    __stdc_set_errorptr(udata->parent_olderrorptr);
    __stdc_set_exitjmp(udata->parent_oldexitjmp, dummy);
    __vfork_set_exitjmp_owner(udata->parent_oldexitjmp_owner);

    /* Save some data from udata before udata is being freed */
    _VFORK_COPYENV(env,udata->vfork_jmp);

    D(bug("__vfork: Parent: freeing udata\n"));
    FreeMem(udata, sizeof(struct vfork_data));

    D(bug("__vfork: Parent jumping to jmp_buf %p\n", env));
    D(bug("__vfork: ip: %p, stack: %p\n", env->retaddr, env->regs[SP]));
    vfork_longjmp(env, child_id);
}

static void parent_createchild(struct vfork_data *udata)
{
    struct PosixCIntBase *PosixCBase =
        (struct PosixCIntBase *)__aros_getbase_PosixCBase();
    jmp_buf vfork_jmp;
    struct Task *self = FindTask(NULL);
    struct Process *parent = (struct Process *)self;
    struct PosixCIntBase *fPosixCBase = PosixCBase;

    /* Inherit the parent's stack size for the child process.  An exec*()ed
     * child runs via RunCommand() using the child CLI's cli_DefaultStack,
     * which DOS derives from the child process's pr_StackSize (newcliproc.c).
     * Without NP_StackSize the child gets AROS's small default stack, so a
     * stack-hungry exec'd program (e.g. a git subprocess) overflows it even
     * though the parent was given a large stack.  Unix exec preserves the
     * stack, so inherit the parent's here. */
    IPTR childstack = (IPTR)self->tc_SPUpper - (IPTR)self->tc_SPLower;

    _VFORK_COPYENV(vfork_jmp,udata->vfork_jmp);

    struct TagItem tags[] =
    {
        { NP_Entry,         (IPTR) launcher },
        { NP_StackSize,     (IPTR) childstack },
        { NP_CloseInput,    (IPTR) FALSE },
        { NP_CloseOutput,   (IPTR) FALSE },
        { NP_CloseError,    (IPTR) FALSE },
        /* The launcher opens a fresh posixc.library instance before the
           pretend-child descriptor table is installed; its OpenLib stdio hook
           needs valid DOS streams on the new Process itself.  CreateNewProc
           does not infer them for this custom NP_Entry launcher. */
        { NP_Input,         (IPTR) Input() },
        { NP_Output,        (IPTR) Output() },
        { NP_Error,         (IPTR) parent->pr_CES },
        { NP_Cli,           (IPTR) TRUE },
        { NP_Name,          (IPTR) "vfork()" },
        { NP_UserData,      (IPTR) udata },
        { NP_NotifyOnDeath, (IPTR) TRUE },
        { TAG_DONE, 0 }
    };

    D(bug("__vfork: Parent: Allocating parent signal\n"));
    /* Allocate signal for child->parent communication */
    udata->parent_signal = AllocSignal(-1);
    if (udata->parent_signal == -1)
    {
        /* Couldn't allocate the signal, return -1 */
        FreeMem(udata, sizeof(struct vfork_data));
        errno = ENOMEM;
        vfork_longjmp(vfork_jmp, -1);
    }

    /* The child's base takes the base of the task that creates it as its
       parent. For a pthread worker that is the base the worker opened, not
       the program's base this call came through. */
    if (__posixc_thread_base())
        fPosixCBase = __posixc_thread_base();
    fPosixCBase->flags |= VFORK_PARENT;

    D(bug("__vfork: Parent: Creating child\n"));
    udata->child = (struct Task*) CreateNewProc(tags);

    if (udata->child == NULL)
    {
        D(bug("__vfork: Child could not be created\n"));
        /* Something went wrong, return -1 */
        FreeMem(udata, sizeof(struct vfork_data));
        errno = ENOMEM; /* Most likely */
        vfork_longjmp(vfork_jmp, -1);
    }
    D(bug("__vfork: Parent: Child created %p, waiting to finish setup\n", udata->child));

    /* Wait for child to finish setup */
    Wait(1 << udata->parent_signal);
    ASSERTCHILDSTATE(CHILD_STATE_SETUP_FAILED | CHILD_STATE_SETUP_FINISHED);
    PRINTSTATE;

    if (udata->child_errno)
    {
        /* An error occured during child setup */
        D(bug("__vfork: Child returned an error (%d)\n", udata->child_errno));
        errno = udata->child_errno;
        vfork_longjmp(vfork_jmp, -1);
    }

    fPosixCBase->flags &= ~VFORK_PARENT;
}

static void parent_enterpretendchild(struct vfork_data *udata)
{
    struct PosixCIntBase *PosixCBase =
        (struct PosixCIntBase *)__aros_getbase_PosixCBase();
    D(bug("parent_enterpretendchild(%x): entered\n", udata));

    PosixCBase->vfork_data = udata;

    /* Remember and switch StdCBase */
    udata->parent_stdcbase = PosixCBase->PosixCBase.StdCBase;
    PosixCBase->PosixCBase.StdCBase = udata->child_posixcbase->PosixCBase.StdCBase;
    /* _[eE]xit() can also be called with the switched StdCBase so we also
       register the exit jmp_buf in this StdCBase. We don't need to remember
       old as child will overwrite these if it should call __exec_do().
    */
    __stdc_program_startup(udata->parent_newexitjmp, &udata->child_error);

#if (0)
    /* Remember and switch env var list */
    udata->parent_env_list = __posixc_get_envlistptr();
    __posixc_set_envlistptr(udata->child_posixcbase->PosixCBase.StdCIOBase->env_list);
#endif

    /* Use the child's descriptor table for the pretend-child window, in this
       Task only, rather than mutating this base's own fd_array/fd_slots/
       internalpool in place or redirecting its owner.
       pthread workers created by this Process (e.g. git's sideband-demux
       thread) call into posixc through this same base and share our
       descriptor table.  If they saw the child's table during the window,
       a descriptor the child code has closed already (the child closes the
       ends of pipes that are not its own) would be gone for them too: their
       read() fails with EBADF.  The redirection is therefore bound to this
       Task (see __fd_owner()); every other Task keeps resolving to the real
       table. */
    udata->parent_fd_owner = PosixCBase->fd_pretend_owner;
    udata->parent_fd_task = PosixCBase->fd_pretend_task;
    PosixCBase->fd_pretend_owner = udata->child_posixcbase;
    PosixCBase->fd_pretend_task = udata->parent;
    __fd_thread_attach(udata->child);
    
    /* Remember and switch chdir fields */
    udata->parent_cd_changed = PosixCBase->cd_changed;
    PosixCBase->cd_changed = udata->child_posixcbase->cd_changed;
    udata->parent_cd_lock = PosixCBase->cd_lock;
    PosixCBase->cd_lock = udata->child_posixcbase->cd_lock;
    udata->parent_curdir = CurrentDir(((struct Process *)udata->child)->pr_CurrentDir);

    /* Remember and switch upathbuf */
    udata->parent_upathbuf = PosixCBase->upathbuf;
    udata->parent_upath_size = PosixCBase->upath_size;
    /* The launcher owns its buffer. Use separate scratch space here. */
    PosixCBase->upathbuf = NULL;
    PosixCBase->upath_size = 0;

    /* Pretend to be running as the child created by vfork */
    udata->parent_flags = PosixCBase->flags;
    PosixCBase->flags |= PRETEND_CHILD;

    D(bug("parent_enterpretendchild: leaving\n"));
}

static void child_takeover(struct vfork_data *udata)
{
    struct PosixCIntBase *PosixCBase =
        (struct PosixCIntBase *)__aros_getbase_PosixCBase();
    D(bug("child_takeover(%x): entered\n", udata));

    /* Set current dir to parent's current dir */
    PosixCBase->cd_changed = udata->parent_posixcbase->cd_changed;
    PosixCBase->cd_lock = udata->parent_posixcbase->cd_lock;
    CurrentDir(((struct Process *)udata->parent)->pr_CurrentDir);

    D(bug("child_takeover(): leaving\n"));
}

static void parent_leavepretendchild(struct vfork_data *udata)
{
    struct PosixCIntBase *PosixCBase =
        (struct PosixCIntBase *)__aros_getbase_PosixCBase();
    D(bug("parent_leavepretendchild(%x): entered\n", udata));

    /* Restore parent's StdCBase */
    PosixCBase->PosixCBase.StdCBase = udata->parent_stdcbase;

#if (0)
    /* Restore parent's env var list */
    __posixc_set_envlistptr(udata->parent_env_list);
#endif

    /* Stop using the child's descriptor table (see parent_enterpretendchild) */
    PosixCBase->fd_pretend_task = udata->parent_fd_task;
    __fd_thread_attach(NULL);
    PosixCBase->fd_pretend_owner = udata->parent_fd_owner;

    /* Switch to currentdir from before vfork() call */
    PosixCBase->cd_changed = udata->parent_cd_changed;
    PosixCBase->cd_lock = udata->parent_cd_lock;
    CurrentDir(udata->parent_curdir);

    /* Restore parent's upathbuf */
    FreeVec(PosixCBase->upathbuf);
    PosixCBase->upathbuf = udata->parent_upathbuf;
    PosixCBase->upath_size = udata->parent_upath_size;

    /* Switch to previous vfork_data */
    PosixCBase->vfork_data = udata->prev;
    PosixCBase->flags = udata->parent_flags;

    D(bug("parent_leavepretendchild: leaving\n"));
}
