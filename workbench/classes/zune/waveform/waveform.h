#ifndef ZUNE_WAVEFORM_H
#define ZUNE_WAVEFORM_H

/*
    Copyright (C) 2026, The AROS Development Team. All rights reserved.
*/

#include <libraries/mui.h>

#define MUIC_Waveform "Waveform.mcc"
#define MUIB_Waveform (MUIB_AROS | 0x00000F00)

#define MUIA_Waveform_Position      (MUIB_Waveform | 0x01) /* ISG ULONG */
#define MUIA_Waveform_Selected      (MUIB_Waveform | 0x02) /* .SG ULONG */
#define MUIA_Waveform_Origin        (MUIB_Waveform | 0x05) /* ISG ULONG */
#define MUIA_Waveform_Scale         (MUIB_Waveform | 0x06) /* ISG ULONG */
#define MUIA_Waveform_SelStart      (MUIB_Waveform | 0x07) /* ISG ULONG */
#define MUIA_Waveform_SelEnd        (MUIB_Waveform | 0x08) /* ISG ULONG */
#define MUIA_Waveform_RangeSelect   (MUIB_Waveform | 0x09) /* ISG BOOL */

#define MUIM_Waveform_SetSamples    (MUIB_Waveform | 0x03)
#define MUIM_Waveform_SetEnvelope   (MUIB_Waveform | 0x04)

#define MUIV_Waveform_Position_None 0xffffffffUL
#define MUIV_Waveform_Position_Max 65535UL
#define MUIV_Waveform_Envelope_MaxBins 4096UL

struct Waveform_Bin
{
    WORD min;
    WORD max;
};

struct MUIP_Waveform_SetSamples
{
    STACKED ULONG MethodID;
    STACKED const WORD *Samples;
    STACKED ULONG Count;
};

struct MUIP_Waveform_SetEnvelope
{
    STACKED ULONG MethodID;
    STACKED const struct Waveform_Bin *Bins;
    STACKED ULONG Count;
};

#define WaveformObject MUIOBJMACRO_START(MUIC_Waveform)
#endif
