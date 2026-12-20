#ifndef ZUNE_PATTERNGRID_H
#define ZUNE_PATTERNGRID_H

/* Copyright (C) 2026, The AROS Development Team. All rights reserved. */

#include <libraries/mui.h>
#include <utility/hooks.h>

#define MUIC_PatternGrid "PatternGrid.mcc"
#define MUIB_PatternGrid (MUIB_AROS | 0x00001300UL)

#define MUIA_PatternGrid_Rows           (MUIB_PatternGrid | 0x01) /* ..G ULONG */
#define MUIA_PatternGrid_Columns        (MUIB_PatternGrid | 0x02) /* ..G ULONG */
#define MUIA_PatternGrid_CursorRow      (MUIB_PatternGrid | 0x03) /* ..G ULONG */
#define MUIA_PatternGrid_CursorColumn   (MUIB_PatternGrid | 0x04) /* ..G ULONG */
#define MUIA_PatternGrid_CursorField    (MUIB_PatternGrid | 0x05) /* ..G ULONG */
#define MUIA_PatternGrid_FirstRow       (MUIB_PatternGrid | 0x06) /* ..G ULONG */
#define MUIA_PatternGrid_FirstColumn    (MUIB_PatternGrid | 0x07) /* ..G ULONG */
#define MUIA_PatternGrid_VisibleRows    (MUIB_PatternGrid | 0x08) /* ..G ULONG */
#define MUIA_PatternGrid_VisibleColumns (MUIB_PatternGrid | 0x09) /* ..G ULONG */
#define MUIA_PatternGrid_MarkerRow      (MUIB_PatternGrid | 0x0a) /* ISG ULONG */
#define MUIA_PatternGrid_ReadOnly       (MUIB_PatternGrid | 0x0b) /* ISG BOOL */
#define MUIA_PatternGrid_Quiet          (MUIB_PatternGrid | 0x0c) /* ISG BOOL */
#define MUIA_PatternGrid_Changed        (MUIB_PatternGrid | 0x0d) /* ..GN ULONG */
#define MUIA_PatternGrid_FirstField     (MUIB_PatternGrid | 0x0e) /* ..G ULONG */
#define MUIM_PatternGrid_SetModel       (MUIB_PatternGrid | 0x20)
#define MUIM_PatternGrid_SetCursor      (MUIB_PatternGrid | 0x21)
#define MUIM_PatternGrid_SetView        (MUIB_PatternGrid | 0x22)
#define MUIM_PatternGrid_SetSelection   (MUIB_PatternGrid | 0x23)
#define MUIM_PatternGrid_GetSelection   (MUIB_PatternGrid | 0x24)
#define MUIM_PatternGrid_EnsureVisible   (MUIB_PatternGrid | 0x25)
#define MUIM_PatternGrid_RedrawCell     (MUIB_PatternGrid | 0x26)
#define MUIM_PatternGrid_RedrawRange    (MUIB_PatternGrid | 0x27)
#define MUIM_PatternGrid_Copy           (MUIB_PatternGrid | 0x28)
#define MUIM_PatternGrid_Paste          (MUIB_PatternGrid | 0x29)

#define MUIV_PatternGrid_None 0xffffffffUL
#define MUIV_PatternGrid_MaxRows 0x7fffffffUL
#define MUIV_PatternGrid_MaxColumns 256
#define MUIV_PatternGrid_MaxFields 16
#define MUIV_PatternGrid_MaxText 64
#define MUIV_PatternGrid_MaxClipboard (1024UL * 1024UL)

struct PatternGrid_Column
{
    UBYTE Fields;
    UBYTE Width[MUIV_PatternGrid_MaxFields];
};

struct PatternGrid_Range
{
    ULONG FirstRow, FirstColumn, LastRow, LastColumn;
};

/* The display hook fills Text and returns the number of bytes written. */
struct PatternGrid_DisplayMessage
{
    ULONG Row, Column, Field;
    char Text[MUIV_PatternGrid_MaxText + 1];
};

/* The edit hook returns TRUE if the model changed. */
struct IntuiMessage;
struct PatternGrid_EditMessage
{
    ULONG Row, Column, Field;
    UWORD Code, Qualifier;
    const struct IntuiMessage *Event;
};

/* Copy: fill Text and return its byte count (1..Capacity).
 * Paste: Length bytes are supplied; return TRUE only after a committed edit. */
struct PatternGrid_ClipboardMessage
{
    struct PatternGrid_Range Range;
    ULONG Row, Column, Field;
    UBYTE *Text;
    ULONG Length, Capacity;
};

struct MUIP_PatternGrid_SetModel
{
    STACKED ULONG MethodID;
    STACKED ULONG Rows;
    STACKED ULONG Columns;
    STACKED const struct PatternGrid_Column *Layout;
    STACKED struct Hook *DisplayHook;
    STACKED struct Hook *EditHook;
};

struct MUIP_PatternGrid_SetCursor
{
    STACKED ULONG MethodID;
    STACKED ULONG Row;
    STACKED ULONG Column;
    STACKED ULONG Field;
    STACKED ULONG Extend;
};

struct MUIP_PatternGrid_SetView
{
    STACKED ULONG MethodID;
    STACKED ULONG FirstRow;
    STACKED ULONG FirstColumn;
    STACKED ULONG FirstField;
};

struct MUIP_PatternGrid_SetSelection
{
    STACKED ULONG MethodID;
    STACKED const struct PatternGrid_Range *Range;
};

struct MUIP_PatternGrid_GetSelection
{
    STACKED ULONG MethodID;
    STACKED struct PatternGrid_Range *Range;
};

struct MUIP_PatternGrid_EnsureVisible
{
    STACKED ULONG MethodID;
};

struct MUIP_PatternGrid_RedrawCell
{
    STACKED ULONG MethodID;
    STACKED ULONG Row;
    STACKED ULONG Column;
};

struct MUIP_PatternGrid_RedrawRange
{
    STACKED ULONG MethodID;
    STACKED const struct PatternGrid_Range *Range;
};

struct MUIP_PatternGrid_Copy
{
    STACKED ULONG MethodID;
    STACKED struct Hook *Hook;
    STACKED ULONG Limit;
};

struct MUIP_PatternGrid_Paste
{
    STACKED ULONG MethodID;
    STACKED struct Hook *Hook;
    STACKED ULONG Limit;
};

#define PatternGridObject MUIOBJMACRO_START(MUIC_PatternGrid)
#endif
