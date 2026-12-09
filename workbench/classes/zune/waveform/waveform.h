#ifndef ZUNE_WAVEFORM_H
#define ZUNE_WAVEFORM_H
#include <libraries/mui.h>

#define MUIC_Waveform "Waveform.mcc"
#define MUIB_Waveform (MUIB_AROS | 0x00000F00)

#define MUIA_Waveform_Position (MUIB_Waveform | 0x01) /* ISG ULONG */
#define MUIA_Waveform_Selected (MUIB_Waveform | 0x02) /* .SG ULONG */
#define MUIM_Waveform_SetSamples (MUIB_Waveform | 0x03)
#define MUIV_Waveform_Position_None 0xffffffffUL
#define MUIV_Waveform_Position_Max 65535UL

struct MUIP_Waveform_SetSamples
{
    STACKED ULONG MethodID;
    STACKED const WORD *Samples;
    STACKED ULONG Count;
};

#define WaveformObject MUIOBJMACRO_START(MUIC_Waveform)
#endif
