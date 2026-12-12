#ifndef AHI_Drivers_Alsa_bridge_alsa_h
#define AHI_Drivers_Alsa_bridge_alsa_h

/*
    Copyright (C) 2015-2026, The AROS Development Team. All rights reserved.
    $Id$
*/

#include <exec/types.h>

#define ALSA_XRUN   (-32)

BOOL ALSA_Init();
VOID ALSA_Cleanup();

VOID ALSA_MixerInit(APTR *handle, APTR *elem, LONG *min, LONG *max);
VOID ALSA_MixerCleanup(APTR handle);
LONG ALSA_MixerGetVolume(APTR elem);
VOID ALSA_MixerSetVolume(APTR elem, LONG volume);

struct AlsaCaptureParams {
    ULONG rate;
    ULONG channels;
    ULONG period;
    ULONG buffer;
};

/* Open and configure an independent nonblocking, native-endian S16 input.
 * Parameters are updated only on success. Returns a negative ALSA error. */
LONG ALSA_OpenCapture(APTR *handle, struct AlsaCaptureParams *params);
/* A nonnegative result is a frame count. Negative results remain intact so
 * the owner can distinguish retry, discontinuity and removal. */
LONG ALSA_Read(APTR handle, APTR buffer, ULONG frames);
enum AlsaCaptureRecovery {
    ALSA_CAPTURE_RECOVERED,
    ALSA_CAPTURE_RETRY,
    ALSA_CAPTURE_SUSPENDED
};
/* One recovery attempt without waiting or sleeping. A negative result is
 * fatal to this stream; SUSPENDED requires a later recovery attempt. */
LONG ALSA_RecoverCapture(APTR handle, LONG error);

APTR ALSA_Open();
VOID ALSA_DropAndClose(APTR handle);

BOOL ALSA_SetHWParams(APTR handle, ULONG *rate);

LONG ALSA_Write(APTR handle, APTR buffer, ULONG size);

LONG ALSA_Prepare(APTR handle);

LONG ALSA_Avail(APTR handle);
BOOL ALSA_Retryable(LONG error);

#endif
