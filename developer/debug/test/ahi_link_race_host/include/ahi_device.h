/*
    Copyright (C) 2026, The AROS Development Team. All rights reserved.

    Host-only fields referenced by the extracted device commands.
*/

#ifndef AHI_LINK_RACE_HOST_DEVICE_H
#define AHI_LINK_RACE_HOST_DEVICE_H

#include <exec/io.h>

#define AHICMD_WRITTEN      (0x8000 | CMD_WRITE)
#define AHI_DEBUG_LOW       1U
#define AHIST_M16S          1U
#define AHIST_DYNAMICSAMPLE 1U
#define AHI_NOSOUND         0xffffU
#define AHISF_IMM           (1U << 0)

#define AHIE_OK             0U
#define AHIE_UNKNOWN        1U
#define AHIE_BADSAMPLETYPE  2U

#define NOCHANNEL   65535
#define FREE        (-1)
#define MUTE        (-2)
#define PLAY        (-3)
#define MAXSOUNDS   128
#define SOUND_FREE  0
#define SOUND_IN_USE 1

#define VF_STARTED  (1U << 0)

#define TAG_DONE          0UL
#define AHIP_BeginChannel 1UL
#define AHIP_Freq         2UL
#define AHIP_Vol          3UL
#define AHIP_Pan          4UL
#define AHIP_Sound        5UL
#define AHIP_Offset       6UL
#define AHIP_Length       7UL
#define AHIP_LoopFreq     8UL
#define AHIP_LoopVol      9UL
#define AHIP_LoopPan      10UL
#define AHIP_LoopSound    11UL
#define AHIP_LoopOffset   12UL
#define AHIP_LoopLength   13UL
#define AHIP_EndChannel   14UL

struct AHIRequest {
    struct IOStdReq ahir_Std;
    IPTR ahir_Extras;
    ULONG ahir_Type;
    ULONG ahir_Frequency;
    Fixed ahir_Volume;
    Fixed ahir_Position;
    struct AHIRequest *ahir_Link;
};

struct Extras {
    UWORD Channel;
    UWORD Sound;
    Fixed VolumeScale;
};

#define GetExtras(req) ((struct Extras *)(req)->ahir_Extras)

struct Voice {
    UWORD NextSound;
    UBYTE Flags;
    UBYTE Pad;
    Fixed NextVolume;
    Fixed NextPan;
    ULONG NextFrequency;
    ULONG NextOffset;
    ULONG NextLength;
    struct AHIRequest *NextRequest;
    struct AHIRequest *QueuedRequest;
    struct AHIRequest *PlayingRequest;
};

struct AHISampleInfo {
    ULONG ahisi_Type;
    APTR ahisi_Address;
    ULONG ahisi_Length;
};

struct AHIAudioCtrl {
    UBYTE unused;
};

struct Library {
    UBYTE unused;
};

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
    UWORD Channels;
    struct MinList ReadList;
    struct MinList PlayingList;
    struct MinList SilentList;
    struct MinList WaitingList;
    struct MinList RequestQueue;
    struct Voice *Voices;
    struct AHIAudioCtrl *AudioCtrl;
    struct Task *Master;
    BYTE SampleSignal;
    UBYTE Sounds[MAXSOUNDS];
};

struct AHIBase {
    UBYTE ahib_DebugLevel;
};

#endif /* AHI_LINK_RACE_HOST_DEVICE_H */
