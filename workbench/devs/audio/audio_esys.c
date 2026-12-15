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

BOOL InitSLAVE(void)
{
    struct TagItem NPTags[] =
    {
    { NP_Entry, (IPTR) & TaskBody },
    { NP_Name, (IPTR) PROCESS_NAME },
    { NP_Priority, 127 },
    { NP_StackSize, PROCESS_STACK },
    { TAG_DONE, 0 } };

    InitAudioAck(&ematsys0.ts_start);
    ematsys0.ts_slavetask = (struct Task *)CreateNewProc(NPTags);
    if (!ematsys0.ts_slavetask)
    {
        FreeSignal(ematsys0.ts_start.signal);
        return KEYO;
    }

    WaitAudioAck(&ematsys0.ts_start);
    if (global_eta)
        return OKEY;

    ematsys0.ts_slavetask = NULL;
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
    if (ematsys0.ts_slavetask)
    {
        audio_CLOSE(global_eta);
        ematsys0.ts_slavetask = NULL;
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

