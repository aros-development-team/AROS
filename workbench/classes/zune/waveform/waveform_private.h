#ifndef WAVEFORM_PRIVATE_H
#define WAVEFORM_PRIVATE_H
#include "waveform.h"

#define WAVEFORM_MAX_BINS MUIV_Waveform_Envelope_MaxBins

struct Waveform_View
{
    ULONG first;
    ULONG count;
    ULONG low;
    ULONG high;
};

struct Waveform_DATA
{
    struct Waveform_Bin *bins;
    ULONG count;
    ULONG position;
    ULONG selected;
    ULONG origin;
    ULONG scale;
    ULONG sel_start;
    ULONG sel_end;
    ULONG drag_anchor;
    BOOL range_select;
    BOOL dragging;
    struct MUI_EventHandlerNode ehn;
    BOOL shown;
};
#endif
