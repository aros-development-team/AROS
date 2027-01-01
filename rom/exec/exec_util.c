/*
    Copyright (C) 1995-2026, The AROS Development Team. All rights reserved.

    Desc: Exec utility functions.
*/

#define DEBUG 0
#include <aros/debug.h>

#include <exec/lists.h>
#include <exec/tasks.h>
#include <exec/memory.h>
#include <exec/execbase.h>
#include <dos/dosextens.h>

#include <proto/exec.h>

#include "etask.h"
#include "exec_intern.h"
#include "exec_util.h"

/****************************************************************************

    NAME */
#include "exec_util.h"

        struct ETask * Exec_FindChild(

/*  SYNOPSIS */
        ULONG       id,
        struct ExecBase *SysBase)

/*  FUNCTION
        Scan through the current tasks children list searching for the task
        whose et_UniqueID field matches.

    INPUTS
        id      -   The task ID to match.

    RESULT
        Address of the ETask structure that matches, or
        NULL otherwise.

    NOTES
        This is an internal exec.library function not exported from the
        library.

    EXAMPLE

    BUGS

    SEE ALSO

    INTERNALS

******************************************************************************/
{
    struct Task *ThisTask = GET_THIS_TASK;
    struct ETask *et, *retVal = NULL;
    struct ETask *thisET;

    thisET = GetETask(ThisTask);
    if (thisET != NULL)
    {
#if defined(__AROSEXEC_SMP__)
        /*
         * The lock is also taken under Disable(). A reader that could be
         * switched out while it holds it would keep such a writer on the
         * same CPU waiting for ever.
         */
        Forbid();
        EXEC_SPINLOCK_LOCK(&IntETask(thisET)->iet_TaskLock, NULL, SPINLOCK_MODE_READ);
#endif
        ForeachNode (&thisET->et_Children, et)
        {
            if (et->et_UniqueID == id)
            {
                retVal = et;
                break;
            }
        }
#if defined(__AROSEXEC_SMP__)
        EXEC_SPINLOCK_UNLOCK(&IntETask(thisET)->iet_TaskLock);
        Permit();
#endif
        if (!retVal)
        {
#if defined(__AROSEXEC_SMP__)
            EXEC_SPINLOCK_LOCK(&thisET->et_TaskMsgPort.mp_SpinLock, NULL, SPINLOCK_MODE_READ);
#endif
            ForeachNode(&thisET->et_TaskMsgPort.mp_MsgList, et)
            {
                if (et->et_UniqueID == id)
                {
                    retVal = et;
                    break;
                }
            }
#if defined(__AROSEXEC_SMP__)
            EXEC_SPINLOCK_UNLOCK(&thisET->et_TaskMsgPort.mp_SpinLock);
#endif
        }
    }
    return retVal;
}

BOOL
Exec_InitETask(struct Task *task, struct Task *parent, struct ExecBase *SysBase)
{
    /*
     *  We don't add this to the task memory, it isn't free'd by
     *  RemTask(), rather by somebody else calling ChildFree().
     *  Alternatively, an orphaned task will free its own ETask.
     */
#if defined(__AROSEXEC_SMP__)
    int cpunum;
#endif
    struct ETask *et =
        AllocMem(sizeof(struct IntETask), MEMF_PUBLIC | MEMF_CLEAR);

    D(
        bug("[EXEC:ETask] Init: Allocated ETask for Task '%s' @ %p\n",
        task->tc_Node.ln_Name, task);
        bug("[EXEC:ETask] Init:            ETask @ 0x%p, %d bytes\n",
        et, sizeof(struct IntETask));
    )

    task->tc_UnionETask.tc_ETask = et;
    if (!et)
        return FALSE;
    task->tc_Flags |= TF_ETASK;

#if defined(__AROSEXEC_SMP__)
    cpunum = KrnGetCPUNumber();
    EXEC_SPINLOCK_INIT(&IntETask(et)->iet_TaskLock);
    if (PrivExecBase(SysBase)->IntFlags & EXECF_CPUAffinity)
    {
        struct IntETask *piet = (parent && (parent->tc_Flags & TF_ETASK)) ?
            IntETask(parent->tc_UnionETask.tc_ETask) : NULL;
        void *aff = KrnAllocCPUMask();
        void *paff = NULL;

        /*
         * A NULL mask is not valid: no CPU would dispatch the task.
         * Fail the ETask, as a failed ETask allocation does.
         */
        if (!aff)
        {
            task->tc_UnionETask.tc_ETask = NULL;
            task->tc_Flags &= ~TF_ETASK;
            FreeMem(et, sizeof(struct IntETask));
            return FALSE;
        }

        /* Inherit the parent's mask, not the creating core, or affinity
         * narrows to one core per generation. SetTaskAffinity() rewrites
         * the mask in place, so copy it under the parent's lock. */
        if (piet)
        {
            Disable();
            EXEC_SPINLOCK_LOCK(&piet->iet_TaskLock, NULL, SPINLOCK_MODE_READ);
            paff = piet->iet_CpuAffinity;
            if (paff && (IPTR)paff != TASKAFFINITY_ANY)
            {
                int i, count = KrnGetCPUCount();

                for (i = 0; i < count; i++)
                    if (KrnCPUInMask(i, paff))
                        KrnGetCPUMask(i, aff);
            }
            EXEC_SPINLOCK_UNLOCK(&piet->iet_TaskLock);
            Enable();
        }

        if ((IPTR)paff == TASKAFFINITY_ANY)
        {
            KrnFreeCPUMask(aff);
            aff = (void *)TASKAFFINITY_ANY;
        }
        else if (!paff)
            KrnGetCPUMask(cpunum, aff);
        IntETask(et)->iet_CpuAffinity = aff;

        D(bug("[EXEC:ETask] Init: CPU #%d, mask %08x\n", cpunum, IntETask(et)->iet_CpuAffinity);)
    }
#endif

    et->et_Parent = parent;
    NewMinList(&et->et_Children);

    D(bug("[EXEC:ETask] Init: Parent @ 0x%p\n", et->et_Parent);)

    /* Initialise the message list */
    InitMsgPort(&et->et_TaskMsgPort);
    et->et_TaskMsgPort.mp_SigTask = task;
    et->et_TaskMsgPort.mp_SigBit = SIGB_CHILD;

    /* Initialise the trap fields */
    et->et_TrapAlloc = SysBase->TaskTrapAlloc;
    et->et_TrapAble = 0;

#ifdef DEBUG_ETASK
    {
        int len = strlen(task->tc_Node.ln_Name) + 1;
        IntETask(et)->iet_Me = AllocVec(len, MEMF_CLEAR|MEMF_PUBLIC);
        if (IntETask(et)->iet_Me != NULL)
            CopyMem(task->tc_Node.ln_Name, IntETask(et)->iet_Me, len);
    }
#endif

    D(bug("[EXEC:ETask] Init: Generating Unique ID...\n");)

    /* Get a unique identifier for this task */
    Forbid();
    while(et->et_UniqueID == 0)
    {
        //TODO: Replace with UUID!

        /*
         *      Add some fuzz on wrapping. It's likely that the early numbers
         *      where taken by somebody else.
         */
        if(++SysBase->ex_TaskID == 0)
            SysBase->ex_TaskID = 1024;

        Disable();
        D(bug("[EXEC:ETask] Init: Checking for existing ID...\n");)
        if (FindTaskByPID(SysBase->ex_TaskID) == NULL)
            et->et_UniqueID = SysBase->ex_TaskID;
        D(bug("[EXEC:ETask] Init: done\n");)
        Enable();
    }
   
    D(bug("[EXEC:ETask] Init:     Task ID : %08x\n", et->et_UniqueID);)

    /* Finally if the parent task is an ETask, add myself as its child */
    if(et->et_Parent && ((struct Task*) et->et_Parent)->tc_Flags & TF_ETASK)
    {
        struct ETask * parentEtask = GetETask(et->et_Parent);

#if defined(__AROSEXEC_SMP__)
        EXEC_SPINLOCK_LOCK(&IntETask(parentEtask)->iet_TaskLock, NULL, SPINLOCK_MODE_WRITE);
#endif
        AddHead((struct List *)&parentEtask->et_Children, (struct Node *)et);
#if defined(__AROSEXEC_SMP__)
        EXEC_SPINLOCK_UNLOCK(&IntETask(parentEtask)->iet_TaskLock);
#endif
    }
    Permit();

    D(bug("[EXEC:ETask] Init: Initialized\n");)

    return TRUE;
}

void
Exec_CleanupETask(struct Task *task, struct ExecBase *SysBase)
{
    struct ETask *et, *child, *parent;
#if !defined(__AROSEXEC_SMP__)
    struct ETask *nextchild;
#endif
    struct Node *tmpNode;
    IPTR *slots;
    struct TaskStorageSave *saved, *nextsaved;
    struct List dead;
#if defined(__AROSEXEC_SMP__)
    struct Task *parent_task = NULL;
    ULONG parent_sig = 0;
#endif
    BOOL expunge = TRUE;

    if(!(task->tc_Flags & TF_ETASK) ||
        ((et = task->tc_UnionETask.tc_ETask) == NULL))
        return;

    D(bug("[EXEC:ETask] Cleanup: Task @ 0x%p, ETask @ 0x%p\n", task, et);)

    Forbid();

    /* A stopped task cannot replace the table. Its children can still
     * read it through GetParentTaskStorageSlot(), so use the same lock
     * as the readers when detaching it. A task removed inside
     * NewStackSwap() never restores the copy it saved there, so free
     * the copies still saved as well. */
#if defined(__AROSEXEC_SMP__)
    Disable();
    EXEC_SPINLOCK_LOCK(&IntETask(et)->iet_TaskLock, NULL, SPINLOCK_MODE_WRITE);
#endif
    slots = (IPTR *)et->et_Reserved[ETASK_RSVD_SLOTID];
    et->et_Reserved[ETASK_RSVD_SLOTID] = NULL;
    saved = et->et_Reserved[ETASK_RSVD_SAVEDSLOTS];
    et->et_Reserved[ETASK_RSVD_SAVEDSLOTS] = NULL;
#if defined(__AROSEXEC_SMP__)
    EXEC_SPINLOCK_UNLOCK(&IntETask(et)->iet_TaskLock);
    Enable();
#endif
    if (slots)
        FreeMem(slots, slots[__TS_FIRSTSLOT] * sizeof(*slots));
    for (; saved; saved = nextsaved)
    {
        nextsaved = saved->tss_Next;
        FreeMem(saved->tss_Slots,
                saved->tss_Slots[__TS_FIRSTSLOT] * sizeof(*saved->tss_Slots));
        FreeMem(saved, sizeof(*saved));
    }

#if defined(__AROSEXEC_SMP__)
    /*
     * EXECF_CPUAffinity says whether the scheduler honours the masks, not
     * who owns them: TASKTAG_AFFINITY and SetTaskAffinity() give a task a
     * mask while the flag is still clear, and it stays clear when SMP
     * bring-up fails. The field is NULL unless one of them stored into it.
     */
    if (IntETask(et)->iet_CpuAffinity &&
        ((IPTR)IntETask(et)->iet_CpuAffinity != TASKAFFINITY_ANY))
        KrnFreeCPUMask(IntETask(et)->iet_CpuAffinity);
#endif

#if defined(__AROSEXEC_SMP__)
    /*
     * et_Parent of a task is written under that task's own lock. Holding it
     * here keeps the parent from handing this task to its own parent, and
     * from finishing its exit, which has to do that first: the parent's
     * ETask stays valid for as long as the lock is held.
     */
    EXEC_SPINLOCK_LOCK(&IntETask(et)->iet_TaskLock, NULL, SPINLOCK_MODE_WRITE);

    /*
     * Hand the children to the parent, or orphan them. A child that exits
     * meanwhile holds its own lock and waits for this task's, to leave the
     * list: only try for the child's lock, and let go of this one when the
     * child has it.
     */
    for (;;)
    {
        child = (struct ETask *)GetHead(&et->et_Children);
        if (!child)
            break;

        if (!KrnSpinTryLock(&IntETask(child)->iet_TaskLock, SPINLOCK_MODE_WRITE))
        {
            EXEC_SPINLOCK_UNLOCK(&IntETask(et)->iet_TaskLock);
            EXEC_SPINLOCK_LOCK(&IntETask(et)->iet_TaskLock, NULL, SPINLOCK_MODE_WRITE);
            continue;
        }

        parent = et->et_Parent ? GetETask(et->et_Parent) : NULL;
        REMOVE(child);
        child->et_Parent = et->et_Parent;
        if (parent)
        {
            EXEC_SPINLOCK_LOCK(&IntETask(parent)->iet_TaskLock, NULL, SPINLOCK_MODE_WRITE);
            ADDTAIL(&parent->et_Children, child);
            EXEC_SPINLOCK_UNLOCK(&IntETask(parent)->iet_TaskLock);
        }
        EXEC_SPINLOCK_UNLOCK(&IntETask(child)->iet_TaskLock);
    }

    /*
     * No task has this one as its parent any more, so nothing else arrives
     * on the port. Take the children that exited, and that the task did not
     * clean up after itself, off it. They are freed further down: once the
     * task is on its parent's port, the parent may free this ETask.
     */
    NEWLIST(&dead);
    EXEC_SPINLOCK_LOCK(&et->et_TaskMsgPort.mp_SpinLock, NULL, SPINLOCK_MODE_WRITE);
    ForeachNodeSafe(&et->et_TaskMsgPort.mp_MsgList, child, tmpNode)
    {
        REMOVE(child);
        ADDTAIL(&dead, child);
    }
    EXEC_SPINLOCK_UNLOCK(&et->et_TaskMsgPort.mp_SpinLock);

    /* If we have an ETask parent, tell it we have exited. */
    parent = et->et_Parent ? GetETask(et->et_Parent) : NULL;
    if (parent)
    {
        /* Notify parent only if child was created with NP_NotifyOnDeath set
           to TRUE */
        BOOL notify = (((struct Task *)task)->tc_Node.ln_Type == NT_PROCESS) &&
                      (((struct Process*) task)->pr_Flags & PRF_NOTIFYONDEATH);

        /*
         * Move the task from et_Children to the parent's message port in
         * one step, so a concurrent ChildStatus/ChildFree scan cannot find
         * it on neither list. The parent takes its lock before it frees a
         * child: this task's lock is released before the parent's.
         */
        EXEC_SPINLOCK_LOCK(&IntETask(parent)->iet_TaskLock, NULL, SPINLOCK_MODE_WRITE);
        REMOVE(et);
        if (notify)
        {
            EXEC_SPINLOCK_LOCK(&parent->et_TaskMsgPort.mp_SpinLock, NULL, SPINLOCK_MODE_WRITE);
            ADDTAIL(&parent->et_TaskMsgPort.mp_MsgList, (struct Node *)et);
            EXEC_SPINLOCK_UNLOCK(&parent->et_TaskMsgPort.mp_SpinLock);

            /* Signal() afterwards, since it must not run under a spinlock. */
            parent_task = (struct Task *)parent->et_TaskMsgPort.mp_SigTask;
            parent_sig = 1UL << parent->et_TaskMsgPort.mp_SigBit;
            expunge = FALSE;
        }
        EXEC_SPINLOCK_UNLOCK(&IntETask(et)->iet_TaskLock);
        EXEC_SPINLOCK_UNLOCK(&IntETask(parent)->iet_TaskLock);
    }
    else
        EXEC_SPINLOCK_UNLOCK(&IntETask(et)->iet_TaskLock);

    if (parent_task)
        Signal(parent_task, parent_sig);
#else
    /* Clean up after all the children that the task didn't do itself. */
    NEWLIST(&dead);
    ForeachNodeSafe(&et->et_TaskMsgPort.mp_MsgList, child, tmpNode)
    {
        REMOVE(child);
        ADDTAIL(&dead, child);
    }

    /* If we have an ETask parent, tell it we have exited. */
    if(et->et_Parent != NULL)
    {
        parent = GetETask(et->et_Parent);

        /* Link children to our parent. */
        ForeachNodeSafe(&et->et_Children, child, nextchild)
        {
            child->et_Parent = et->et_Parent;
            if (parent)
                ADDTAIL(&parent->et_Children, child);
        }

        /* Notify parent only if child was created with NP_NotifyOnDeath set
           to TRUE */
        if(parent != NULL)
        {
            BOOL notify = (((struct Task *)task)->tc_Node.ln_Type == NT_PROCESS) &&
                          (((struct Process*) task)->pr_Flags & PRF_NOTIFYONDEATH);

            REMOVE(et);
            if (notify)
            {
                PutMsg(&parent->et_TaskMsgPort, (struct Message *)et);
                expunge = FALSE;
            }
        }
    }
    else
    {
        /* Orphan all our remaining children. */
        ForeachNode(&et->et_Children, child)
            child->et_Parent = NULL;
    }
#endif

    ForeachNodeSafe(&dead, child, tmpNode)
    {
        ExpungeETask(child);
    }

    if(expunge)
        ExpungeETask(et);

    Permit();
}

void
Exec_ExpungeETask(struct ETask *et, struct ExecBase *SysBase)
{
    FreeVec(et->et_Result2);

#ifdef DEBUG_ETASK
    FreeVec(IntETask(et)->iet_Me);
#endif
    D(bug("[EXEC:ETask] Expunge: Freeing ETask @ 0x%p\n", et);)
    FreeMem(et, sizeof(struct IntETask));
}

BOOL Exec_CheckTask(struct Task *task, struct ExecBase *SysBase)
{
    struct Task *t;

    if (!task)
        return FALSE;

#if defined(__AROSEXEC_SMP__)
    /*
     * Disable(), not Forbid(): the run list locks are also taken in
     * interrupt context, so a task holds them with interrupts off.
     */
    Disable();
    EXEC_SPINLOCK_LOCK(&PrivExecBase(SysBase)->TaskRunningSpinLock, NULL, SPINLOCK_MODE_READ);
    ForeachNode(&PrivExecBase(SysBase)->TaskRunning, t)
    {
        if (task == t)
        {
            EXEC_SPINLOCK_UNLOCK(&PrivExecBase(SysBase)->TaskRunningSpinLock);
            Enable();
            return TRUE;
        }
    }
    EXEC_SPINLOCK_UNLOCK(&PrivExecBase(SysBase)->TaskRunningSpinLock);
    Enable();
    Disable();
    EXEC_SPINLOCK_LOCK(&PrivExecBase(SysBase)->TaskSpinningLock, NULL, SPINLOCK_MODE_READ);
    ForeachNode(&PrivExecBase(SysBase)->TaskSpinning, t)
    {
        if (task == t)
        {
            EXEC_SPINLOCK_UNLOCK(&PrivExecBase(SysBase)->TaskSpinningLock);
            Enable();
            return TRUE;
        }
    }
    EXEC_SPINLOCK_UNLOCK(&PrivExecBase(SysBase)->TaskSpinningLock);
    Enable();
    Disable();
    EXEC_SPINLOCK_LOCK(&PrivExecBase(SysBase)->TaskReadySpinLock, NULL, SPINLOCK_MODE_READ);
    ForeachNode(&SysBase->TaskReady, t)
    {
        if (task == t)
        {
            EXEC_SPINLOCK_UNLOCK(&PrivExecBase(SysBase)->TaskReadySpinLock);
            Enable();
            return TRUE;
        }
    }
    EXEC_SPINLOCK_UNLOCK(&PrivExecBase(SysBase)->TaskReadySpinLock);
    Enable();
    Disable();
    EXEC_SPINLOCK_LOCK(&PrivExecBase(SysBase)->TaskWaitSpinLock, NULL, SPINLOCK_MODE_READ);
    ForeachNode(&SysBase->TaskWait, t)
    {
        if (task == t)
        {
            EXEC_SPINLOCK_UNLOCK(&PrivExecBase(SysBase)->TaskWaitSpinLock);
            Enable();
            return TRUE;
        }
    }
    EXEC_SPINLOCK_UNLOCK(&PrivExecBase(SysBase)->TaskWaitSpinLock);
    Enable();

    return FALSE;
#else
    Forbid();
    if (task == GET_THIS_TASK)
    {
        Permit();
        return TRUE;
    }

    ForeachNode(&SysBase->TaskReady, t)
    {
        if (task == t)
        {
            Permit();
            return TRUE;
        }
    }
    ForeachNode(&SysBase->TaskWait, t)
    {
        if (task == t)
        {
            Permit();
            return TRUE;
        }
    }
    Permit();

    return FALSE;
#endif
}

/* The varargs NewRawDoFmt() used throughout exec, see exec_util.h */
STRPTR Exec_NewRawDoFmt(struct ExecBase *SysBase, CONST_STRPTR FormatString,
                        VOID_FUNC PutChProc, APTR PutChData, ...)
{
    STRPTR retval;
    va_list args;

    va_start(args, PutChData);
    retval = VNewRawDoFmt(FormatString, PutChProc, PutChData, args);
    va_end(args);

    return retval;
}
