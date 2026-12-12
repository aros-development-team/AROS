#ifndef WAVEFORM_PRIVATE_H
#define WAVEFORM_PRIVATE_H
#include <libraries/mui.h>

#define WAVEFORM_MAX_BINS 4096UL
struct Waveform_Bin
{
    WORD min;
    WORD max;
};

struct Waveform_DATA
{
    struct Waveform_Bin *bins;
    ULONG count;
    ULONG position;
    ULONG selected;
    struct MUI_EventHandlerNode ehn;
    BOOL shown;
};
#endif
