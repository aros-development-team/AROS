#ifndef ZUNE_TIMECODE_H
#define ZUNE_TIMECODE_H

/*
    Copyright (C) 2026, The AROS Development Team. All rights reserved.
*/

#include <libraries/mui.h>
#include <exec/types.h>

#define MUIC_Timecode "Timecode.mcc"
#define MUIB_Timecode (MUIB_AROS | 0x00001200UL)

#define MUIA_Timecode_Unit         (MUIB_Timecode | 0x01) /* I.G ULONG */
#define MUIA_Timecode_Format       (MUIB_Timecode | 0x02) /* I.G ULONG */
#define MUIA_Timecode_InitialState (MUIB_Timecode | 0x03) /* I.. const struct TimecodeState * */
#define MUIA_Timecode_ChangeSerial (MUIB_Timecode | 0x04) /* ..G ULONG */

#define MUIV_Timecode_Unit_Milliseconds 0UL
#define MUIV_Timecode_Unit_Frames       1UL
#define MUIV_Timecode_Format_Segmented  0UL
#define MUIV_Timecode_Format_Raw        1UL

#define MUIF_Timecode_AllowNegative (1UL << 0)
#define MUIF_Timecode_ReadOnly      (1UL << 1)

struct TimecodeState
{
    QUAD Value;
    QUAD Minimum;
    QUAD Maximum;
    ULONG FpsNumerator;
    ULONG FpsDenominator;
    ULONG Flags;
};

#define MUIM_Timecode_SetState  (MUIB_Timecode | 0x10)
#define MUIM_Timecode_GetState  (MUIB_Timecode | 0x11)
#define MUIM_Timecode_SetValue  (MUIB_Timecode | 0x12)
#define MUIM_Timecode_GetValue  (MUIB_Timecode | 0x13)
#define MUIM_Timecode_Commit    (MUIB_Timecode | 0x14)
#define MUIM_Timecode_Cancel    (MUIB_Timecode | 0x15)

struct MUIP_Timecode_SetState
{
    STACKED ULONG MethodID;
    STACKED const struct TimecodeState *State;
    STACKED ULONG Notify;
};

struct MUIP_Timecode_GetState
{
    STACKED ULONG MethodID;
    STACKED struct TimecodeState *State;
};

struct MUIP_Timecode_SetValue
{
    STACKED ULONG MethodID;
    STACKED const QUAD *Value;
    STACKED ULONG Notify;
};

struct MUIP_Timecode_GetValue
{
    STACKED ULONG MethodID;
    STACKED QUAD *Value;
};

struct MUIP_Timecode_Commit
{
    STACKED ULONG MethodID;
};

struct MUIP_Timecode_Cancel
{
    STACKED ULONG MethodID;
};

#define TimecodeObject MUIOBJMACRO_START(MUIC_Timecode)

#endif /* ZUNE_TIMECODE_H */
