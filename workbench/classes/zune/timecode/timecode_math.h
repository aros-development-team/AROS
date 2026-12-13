#ifndef ZUNE_TIMECODE_MATH_H
#define ZUNE_TIMECODE_MATH_H

/* Copyright (C) 2026, The AROS Development Team. All rights reserved. */

#include "timecode.h"

#define TIMECODE_FIELDS 4
#define TIMECODE_BUFSIZE 22
#define TIMECODE_MAX ((QUAD)(((UQUAD)1 << 63) - 1))
#define TIMECODE_MIN (-TIMECODE_MAX - 1)

ULONG Timecode_Radix(const struct TimecodeState *state, ULONG unit);
BOOL Timecode_ValidState(const struct TimecodeState *state, ULONG unit);
void Timecode_Format(QUAD value, ULONG radix, BOOL raw,
    char fields[TIMECODE_FIELDS][TIMECODE_BUFSIZE]);
BOOL Timecode_Parse(const char *const fields[TIMECODE_FIELDS], ULONG radix,
    BOOL raw, QUAD *value);
QUAD Timecode_Step(const struct TimecodeState *state, ULONG radix,
    BOOL raw, ULONG field, BOOL increase);

#endif /* ZUNE_TIMECODE_MATH_H */
