/*
    Copyright (C) 2026, The AROS Development Team. All rights reserved.
    Author: Michele Dipace (@kaffeine1)

    Host-only fields referenced by the extracted device commands.
*/

#ifndef AHI_ABORTIO_HOST_DEVICE_H
#define AHI_ABORTIO_HOST_DEVICE_H

#include <exec/io.h>

#define AHICMD_WRITTEN (0x8000 | CMD_WRITE)
#define AHI_DEBUG_LOW  1U
#define AHIST_M16S     1U
#define AHI_NOSOUND    0xffffU
#define AHISF_IMM      (1U << 0)

#define NOCHANNEL   65535
#define FREE        (-1)
#define MUTE        (-2)
#define MAXSOUNDS   128
#define SOUND_FREE  0

struct AHIRequest {
    struct IOStdReq ahir_Std;
    IPTR ahir_Extras;
    ULONG ahir_Type;
    ULONG ahir_Frequency;
    struct AHIRequest *ahir_Link;
};

struct Extras {
    UWORD Channel;
    UWORD Sound;
};

#define GetExtras(req) ((struct Extras *)(req)->ahir_Extras)

struct Voice {
    struct AHIRequest *PlayingRequest;
    struct AHIRequest *QueuedRequest;
    struct AHIRequest *NextRequest;
    ULONG NextOffset;
};

struct AHIAudioCtrl;
struct Library;

struct AHIAudioCtrlDrv {
    int32_t ahiac_PlayerFreq;
};

struct AHIPrivAudioCtrl {
    struct AHIAudioCtrlDrv ac;
    struct Library *ahiac_SubLib;
};

struct SignalSemaphore {
    UBYTE unused;
};

struct Task {
    ULONG signals;
};

struct AHIDevUnit {
    struct Unit Unit;
    struct SignalSemaphore Lock;
    struct MinList ReadList;
    struct MinList PlayingList;
    struct MinList SilentList;
    struct MinList WaitingList;
    struct Voice *Voices;
    struct AHIAudioCtrl *AudioCtrl;
    struct Task *Master;
    BYTE SampleSignal;
    UBYTE Sounds[MAXSOUNDS];
};

struct AHIBase {
    UBYTE ahib_DebugLevel;
};

#endif /* AHI_ABORTIO_HOST_DEVICE_H */
