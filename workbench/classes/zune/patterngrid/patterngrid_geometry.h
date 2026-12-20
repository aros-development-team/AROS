/* Copyright (C) 2026, The AROS Development Team. All rights reserved. */

#ifndef PATTERNGRID_GEOMETRY_H
#define PATTERNGRID_GEOMETRY_H

#include "patterngrid.h"

/* Validate dimensions and every supplied field width before copying the layout.
 * Nonempty rows require columns; nonzero columns require a readable descriptor array. */
static BOOL Grid_ValidLayout(ULONG rows, ULONG columns,
    const struct PatternGrid_Column *layout)
{
    ULONG c, f;
    if (rows > MUIV_PatternGrid_MaxRows || columns > MUIV_PatternGrid_MaxColumns
        || (rows && !columns) || (columns && !layout))
        return FALSE;
    for (c = 0; c < columns; c++)
    {
        if (!layout[c].Fields || layout[c].Fields > MUIV_PatternGrid_MaxFields)
            return FALSE;
        for (f = 0; f < layout[c].Fields; f++)
            if (!layout[c].Width[f] || layout[c].Width[f] > MUIV_PatternGrid_MaxText)
                return FALSE;
    }
    return TRUE;
}

/* Return the smaller unsigned value. */
static ULONG Grid_Min(ULONG a, ULONG b)
{
    return a < b ? a : b;
}

/* Return the larger unsigned value. */
static ULONG Grid_Max(ULONG a, ULONG b)
{
    return a > b ? a : b;
}

/* Validate both inclusive endpoints and normalize them independently.
 * On failure leave the caller-provided output range unchanged. */
static BOOL Grid_Range(struct PatternGrid_Range *out,
    const struct PatternGrid_Range *in, ULONG rows, ULONG columns)
{
    if (!in || in->FirstRow >= rows || in->LastRow >= rows
        || in->FirstColumn >= columns || in->LastColumn >= columns)
        return FALSE;
    {
        struct PatternGrid_Range r;
        r.FirstRow = Grid_Min(in->FirstRow, in->LastRow);
        r.LastRow = Grid_Max(in->FirstRow, in->LastRow);
        r.FirstColumn = Grid_Min(in->FirstColumn, in->LastColumn);
        r.LastColumn = Grid_Max(in->FirstColumn, in->LastColumn);
        *out = r;
    }
    return TRUE;
}

/* Test whether a cell lies within a normalized inclusive rectangle. */
static BOOL Grid_Contains(const struct PatternGrid_Range *r, ULONG row, ULONG col)
{
    return row >= r->FirstRow && row <= r->LastRow
        && col >= r->FirstColumn && col <= r->LastColumn;
}

/* Width is in pixels. Layout is validated; font width is a positive UWORD. */
static ULONG Grid_FieldWidth(const struct PatternGrid_Column *col,
    ULONG field, ULONG unit)
{
    return (ULONG)col->Width[field] * unit + 4;
}

/* Count intersecting rows, including a partial final row, bounded by the
 * remaining model rows. Return zero for an empty view or invalid line height. */
static ULONG Grid_VisibleRows(ULONG rows, ULONG first, ULONG height, ULONG line)
{
    if (!line || first >= rows || !height)
        return 0;
    return Grid_Min(rows - first, height / line + (height % line != 0));
}

/* Count intersecting columns from a valid field origin, including partial
 * columns, using the supplied pixel width and nominal font width. */
static ULONG Grid_VisibleColumns(const struct PatternGrid_Column *layout,
    ULONG columns, ULONG first, ULONG firstField, ULONG width, ULONG unit)
{
    ULONG c, f;
    for (c = first; c < columns && width; c++)
        for (f = c == first ? firstField : 0; f < layout[c].Fields; f++)
        {
            ULONG span = Grid_FieldWidth(&layout[c], f, unit);
            if (span >= width)
                return c - first + 1;
            width -= span;
        }
    return c - first;
}

/* Map a horizontal pixel offset to a field from the current view origin.
 * Write the caller-provided indices only when a field is hit. */
static BOOL Grid_Hit(const struct PatternGrid_Column *layout, ULONG columns,
    ULONG first, ULONG firstField, ULONG x, ULONG unit, ULONG *column, ULONG *field)
{
    ULONG c, f;
    for (c = first; c < columns; c++)
        for (f = c == first ? firstField : 0; f < layout[c].Fields; f++)
        {
            ULONG span = Grid_FieldWidth(&layout[c], f, unit);
            if (x < span)
            {
                *column = c;
                *field = f;
                return TRUE;
            }
            x -= span;
        }
    return FALSE;
}

/* Keep the current origin if the complete cursor field fits. Otherwise,
 * move the origin to the cursor field, even when that field is too wide. */
static void Grid_EnsureView(const struct PatternGrid_Column *layout,
    ULONG *first, ULONG *firstField, ULONG col, ULONG field,
    ULONG width, ULONG unit)
{
    ULONG c, f;
    if (col < *first || (col == *first && field < *firstField))
        goto move;
    for (c = *first; c <= col; c++)
        for (f = c == *first ? *firstField : 0; f < layout[c].Fields; f++)
        {
            ULONG span = Grid_FieldWidth(&layout[c], f, unit);
            if (span > width)
                goto move;
            if (c == col && f == field)
                return;
            width -= span;
        }
move:
    *first = col;
    *firstField = field;
}

#endif
