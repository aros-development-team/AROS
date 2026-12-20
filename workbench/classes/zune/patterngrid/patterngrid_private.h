/* Copyright (C) 2026, The AROS Development Team. All rights reserved. */

#ifndef PATTERNGRID_PRIVATE_H
#define PATTERNGRID_PRIVATE_H

#include "patterngrid.h"

struct PatternGrid_DATA
{
    struct PatternGrid_Column *layout;
    struct Hook *displayHook, *editHook;
    ULONG rows, columns;
    ULONG row, column, field;
    ULONG firstRow, firstColumn, firstField, markerRow;
    ULONG anchorRow, anchorColumn, changed;
    struct PatternGrid_Range selection, dirty;
    BOOL selected, dragging, shown, readOnly, quiet, busy;
    BOOL dirtyValid, fullRedraw;
    struct MUI_EventHandlerNode ehn;
};

#endif
