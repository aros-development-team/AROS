/*
 * Copyright (C) 2026, The AROS Development Team. All rights reserved.
 */
#ifndef CURVE_PRIVATE_H
#define CURVE_PRIVATE_H

#include <libraries/mui.h>
#include "curve.h"

#define CURVE_MAX_POINTS 65535UL

struct Curve_DATA
{
    struct Curve_Point *points;
    ULONG count;
    LONG minX, maxX, minY, maxY;
    ULONG interpolation;
    ULONG snapX;
    ULONG revision;
    ULONG selected;
    struct Curve_Point cursor;
    struct MUI_EventHandlerNode ehn;
    BOOL shown;
    BOOL cursorValid;
    BOOL dragging;
};

#endif /* CURVE_PRIVATE_H */
