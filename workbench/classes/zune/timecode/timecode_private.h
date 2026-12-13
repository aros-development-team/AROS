#ifndef ZUNE_TIMECODE_PRIVATE_H
#define ZUNE_TIMECODE_PRIVATE_H

/* Copyright (C) 2026, The AROS Development Team. All rights reserved. */

#include "timecode_math.h"

struct Timecode_DATA
{
    struct TimecodeState state;
    Object *fields[TIMECODE_FIELDS];
    ULONG unit;
    ULONG format;
    ULONG serial;
    BOOL notifying;
};

struct TimecodeField_DATA
{
    Object *owner;
    struct Timecode_DATA *ownerData;
    ULONG index;
    ULONG columns;
    BOOL registered;
    struct MUI_EventHandlerNode handler;
};

extern struct MUI_CustomClass *timecode_field_mcc;

#endif /* ZUNE_TIMECODE_PRIVATE_H */
