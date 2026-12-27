/*
    Copyright (C) 2015-2026, The AROS Development Team. All rights reserved.
*/

#include <aros/debug.h>
#include <config.h>

#include <devices/ahi.h>
#include <exec/execbase.h>
#include <libraries/ahi_sub.h>

#include "DriverData.h"
#include "library.h"

#include "alsa-bridge/alsa.h"

#define dd ((struct AlsaData*) AudioCtrl->ahiac_DriverData)

#define min(a,b) ( (a) < (b) ? (a) : (b) )

/******************************************************************************
** The slave process **********************************************************
******************************************************************************/

#undef SysBase

void Slave(struct ExecBase *SysBase);

#include <aros/asmcall.h>

AROS_UFH3(LONG, SlaveEntry,
          AROS_UFHA(STRPTR, argPtr, A0),
          AROS_UFHA(ULONG, argSize, D0),
          AROS_UFHA(struct ExecBase *, SysBase, A6))
{
    AROS_USERFUNC_INIT
    Slave(SysBase);
    return 0;
    AROS_USERFUNC_EXIT
}

#include <hardware/intbits.h>
#include <proto/timer.h>

AROS_INTH1(AHITimerTickCode, struct Task *, task)
{
    AROS_INTFUNC_INIT
    Signal(task, SIGBREAKF_CTRL_F);
    return 0;

    AROS_INTFUNC_EXIT
}



static void SmallDelay(struct ExecBase *SysBase)
{
    struct Interrupt i;

    i.is_Code         = (APTR)AHITimerTickCode;
    i.is_Data         = FindTask(0);
    i.is_Node.ln_Name = "AROS AHI Driver Timer Tick Server";
    i.is_Node.ln_Pri  = 0;
    i.is_Node.ln_Type = NT_INTERRUPT;

    SetSignal(0, SIGBREAKF_CTRL_F);
    AddIntServer(INTB_VERTB, &i);
    Wait(SIGBREAKF_CTRL_F);
    RemIntServer(INTB_VERTB, &i);
}

void
Slave(struct ExecBase *SysBase)
{
    struct AHIAudioCtrlDrv *AudioCtrl;
    struct DriverBase      *AHIsubBase;
    BOOL                    running;
    ULONG                   signals;
    LONG                    framesready = 0;
    APTR                    framesptr = NULL;
    LONG                    i = 0;

    Wait(SIGF_SINGLE);

    AudioCtrl  = (struct AHIAudioCtrlDrv *) FindTask(NULL)->tc_UserData;
    AHIsubBase = (struct DriverBase *) dd->ahisubbase;
    dd->slavesignal = AllocSignal(-1);

    if(dd->slavesignal != -1) {
        // Everything set up. Tell Master we're alive and healthy.

        Signal((struct Task *) dd->mastertask,
               1L << dd->mastersignal);

        const ULONG stop = SIGBREAKF_CTRL_C | (1UL << dd->slavesignal);
        running = TRUE;

        while(running) {
            signals = SetSignal(0L, 0L);

            if (signals & stop) {
                running = FALSE;
            } else {
                LONG framesfree = 0;
                LONG readcycles = 0;

                while(TRUE) {
                    if (SetSignal(0, 0) & stop)
                        goto playback_done;
                    framesfree = ALSA_Avail(dd->alsahandle);
                    if(framesfree == ALSA_XRUN) {
                        D(bug("[Alsa] ALSA_Avail() == XRUN\n"));
                        if (ALSA_Prepare(dd->alsahandle) < 0)
                            goto playback_error;
                        framesfree = ALSA_Avail(dd->alsahandle);
                    }

                    if (framesfree < 0 && !ALSA_Retryable(framesfree))
                        goto playback_error;
                    if(framesfree >= 64) {
                        readcycles++;
                        if(framesfree >= AudioCtrl->ahiac_BuffSamples)
                            readcycles++;
                        break;
                    }

                    SmallDelay(SysBase);
                }

                /* Loop until alsa buffer is filled */
                while(framesfree > 0) {
                    LONG written;
                    if (SetSignal(0, 0) & stop)
                        goto playback_done;

                    if(framesready == 0) {
                        if(readcycles == 0)
                            break;

                        CallHookPkt(AudioCtrl->ahiac_PlayerFunc, AudioCtrl, NULL);
                        CallHookPkt(AudioCtrl->ahiac_MixerFunc, AudioCtrl, dd->mixbuffer);
                        framesready = AudioCtrl->ahiac_BuffSamples;
                        framesptr = dd->mixbuffer;
                        /*
                         * Increase volume of buffer so that 100% of volume on AROS side matches
                         * 100% volume of host applications.
                         *
                         * This is to compensate for (volume >> 1) in _AHI_SetVol
                         */
                        for(i = 0; i < framesready << 1; i += 2) {
                            ((WORD *)dd->mixbuffer)[i] = ((WORD *)dd->mixbuffer)[i] << 1;
                            ((WORD *)dd->mixbuffer)[i + 1] = ((WORD *)dd->mixbuffer)[i + 1] << 1;
                        }
                        readcycles--;
                    }

                    written = ALSA_Write(dd->alsahandle, framesptr, min(framesready,
                                         framesfree));
                    if(written == ALSA_XRUN) {
                        D(bug("[Alsa] ALSA_Write() == XRUN %d, %d\n", framesfree, framesready));
                        if (ALSA_Prepare(dd->alsahandle) < 0)
                            goto playback_error;
                        /* Refresh availability after prepare before retrying. */
                        break;
                    }

                    if (written <= 0) {
                        if (written < 0 && !ALSA_Retryable(written))
                            goto playback_error;
                        SmallDelay(SysBase);
                        break;
                    }
                    framesready -= written;
                    framesfree  -= written;
                    framesptr += written * 4;

                    CallHookA(AudioCtrl->ahiac_PostTimerFunc, (Object *) AudioCtrl, 0);
                }
            }
        }
        goto playback_done;

playback_error:
        ALSA_DropAndClose(dd->alsahandle);
        dd->alsahandle = NULL;
        /* The controller still owns the buffers and stop handshake. */
        Wait(stop);
    }

playback_done:
    FreeSignal(dd->slavesignal);
    dd->slavesignal = -1;

    Forbid();

    // Tell the Master we're dying

    Signal((struct Task *) dd->mastertask, 1L << dd->mastersignal);

    dd->slavetask = NULL;

    // Multitaking will resume when we are dead.
}

AROS_UFH3(LONG, CaptureEntry,
          AROS_UFHA(STRPTR, argPtr, A0),
          AROS_UFHA(ULONG, argSize, D0),
          AROS_UFHA(struct ExecBase *, SysBase, A6))
{
    AROS_USERFUNC_INIT
    struct AHIAudioCtrlDrv *AudioCtrl;
    struct AlsaBase *AlsaBase;
    struct DriverBase *AHIsubBase;
    ULONG filled = 0;
    ULONG offset = 0;
    unsigned suspended = 0;

    AudioCtrl = FindTask(NULL)->tc_UserData;
    AlsaBase = dd->ahisubbase;
    AHIsubBase = (struct DriverBase *)AlsaBase;

    while (!(SetSignal(0, 0) & SIGBREAKF_CTRL_C)) {
        WORD *buffer = dd->capturebuffers + offset;
        LONG frames = ALSA_Read(dd->capturehandle, buffer + filled * 2,
                                dd->captureframes - filled);
        if (frames <= 0) {
            if (frames < 0) {
                LONG result = ALSA_RecoverCapture(dd->capturehandle, frames);
                if (result < 0)
                    break;
                if (result == ALSA_CAPTURE_SUSPENDED) {
                    if (++suspended == 50)
                        break;
                } else if (result == ALSA_CAPTURE_RECOVERED) {
                    suspended = 0;
                }
                if (result != ALSA_CAPTURE_RETRY)
                    filled = 0;
            }
            Delay(1);
            continue;
        }
        suspended = 0;
        filled += frames;
        if (filled == dd->captureframes) {
            struct AHIRecordMessage message = {AHIST_S16S, buffer, filled};
            if (!(SetSignal(0, 0) & SIGBREAKF_CTRL_C))
                CallHookPkt(AudioCtrl->ahiac_SamplerFunc, AudioCtrl, &message);
            filled = 0;
            offset ^= dd->captureframes * 2;
        }
    }

    ALSA_DropAndClose(dd->capturehandle);
    dd->capturehandle = NULL;
    /* After an I/O failure the owner still controls reclamation. */
    Wait(SIGBREAKF_CTRL_C);
    Forbid();
    dd->capturetask = NULL;
    Signal((struct Task *)dd->mastertask, 1UL << dd->capturesignal);
    return 0;
    AROS_USERFUNC_EXIT
}
