/*
     Copyright 2010-2026, The AROS Development Team. All rights reserved.
 */

/*
 * audio.device
 *
 * by Nexus Development 2003
 * coded by Emanuele Cesaroni
 *
 * $Id$
 */

#include "audio_intern.h"
#include <proto/dos.h>
#include <resources/task.h>
#include <proto/task.h>

ETASK *global_eta;

TSYS ematsys0;

ESYS emasys0;
ESYS *emasys;

/*
 *  InitSLAVE
 * -----------
 *
 * Initializes the slave process. Returns 1 if successful, 0 if failed.
 *
 */

STRPTR PROCESS_NAME = "audio.device slave";

APTR TaskResBase;
static struct Hook exitHook;
static BOOL slaveExited;

/* Exec's finaliser calls RemTask on the worker after TaskBody returns to DOS.
 * A different task can close the device, so it cannot use ChildWait here.
 */
AROS_UFH3(static IPTR, SlaveRemoved,
    AROS_UFHA(struct Hook *, hook, A0),
    AROS_UFHA(struct Task *, task, A2),
    AROS_UFHA(struct TaskNotifyMsg *, msg, A1))
{
    AROS_USERFUNC_INIT

    (void)hook;
    if (msg->tnm_Action == TNA_REMOVED &&
        (IPTR)task == __atomic_load_n(&ematsys0.ts_workeraddr, __ATOMIC_ACQUIRE) &&
        task == FindTask(NULL))
        __atomic_store_n(&slaveExited, TRUE, __ATOMIC_RELEASE);
    return 0;

    AROS_USERFUNC_EXIT
}

static void WaitSlaveExit(void)
{
    while (!__atomic_load_n(&slaveExited, __ATOMIC_ACQUIRE))
        Delay(1);

    /* task.resource holds its shared lock across the callback. Removing the
     * hook takes it exclusively, so even the hook has left our code now.
     */
    RemTaskNotifyHook(&exitHook);
    ematsys0.ts_workeraddr = 0;
}

BOOL InitSLAVE(void)
{
    struct TagItem NPTags[] =
    {
    { NP_Entry, (IPTR) & TaskBody },
    { NP_Name, (IPTR) PROCESS_NAME },
    { NP_Priority, 127 },
    { NP_StackSize, PROCESS_STACK },
    { TAG_DONE, 0 } };

    TaskResBase = OpenResource("task.resource");
    exitHook.h_Entry = (HOOKFUNC)SlaveRemoved;
    slaveExited = FALSE;
    if (!TaskResBase || !AddTaskNotifyHook(&exitHook))
        return KEYO;

    InitAudioAck(&ematsys0.ts_start);
    if (!CreateNewProc(NPTags))
    {
        FreeSignal(ematsys0.ts_start.signal);
        RemTaskNotifyHook(&exitHook);
        return KEYO;
    }

    WaitAudioAck(&ematsys0.ts_start);
    if (global_eta)
        return OKEY;

    WaitSlaveExit();
    return KEYO;
}

/*
 *
 *  FreeSLAVE
 * -----------
 *
 * Frees the slave process.
 */

VOID FreeSLAVE(void)
{
    if (ematsys0.ts_workeraddr)
    {
        audio_CLOSE(global_eta);
        WaitSlaveExit();
        global_eta = NULL;
    }
}

WORD GetMultiple(WORD d0, WORD d1)
{
    WORD d2;

    d2 = d0;
    d0 = d0 / d1;
    d0 = d0 * d1;

    if (d0 == d2)
    {
        return d0;
    }
    else
    {
        return d0 + d1;
    }
}

/*
 *
 *      InitESYS
 * ------------
 *
 *      Initialize some needed things for the system.
 *      0 success, 1 fail.
 */

BOOL InitESYS( VOID)
{
    emasys = &emasys0; // Here initilized the pointer.

    return 1;

}

/*
 *  FreeESYS
 * ----------
 *
 * Simply frees all the ESYS resources.
 *
 */

VOID FreeESYS( VOID)
{
    emasys = &emasys0;
}

