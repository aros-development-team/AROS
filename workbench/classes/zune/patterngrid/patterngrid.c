/* Copyright (C) 2026, The AROS Development Team. All rights reserved. */

#define MUIMASTER_YES_INLINE_STDARG
#include <devices/inputevent.h>
#include <exec/memory.h>
#include <graphics/rastport.h>
#include <graphics/text.h>
#include <intuition/intuition.h>
#include <proto/alib.h>
#include <proto/exec.h>
#include <proto/graphics.h>
#include <proto/intuition.h>
#include <proto/muimaster.h>
#include <proto/utility.h>
#include <string.h>
#include "patterngrid_private.h"
#include "patterngrid_geometry.h"
#include "patterngrid_clipboard.h"

/****** PatternGrid.mcc/MUIC_PatternGrid *************************************
*
*   NAME
*       MUIC_PatternGrid
*
*   SUPERCLASS
*       Area.mui
*
*   DESCRIPTION
*       Display and edit a rectangular model with zero-based row, column,
*       and field indices. Each column has one or more fixed-width fields;
*       field widths are measured in nominal character widths. The class
*       uses the object's font (fixed by default) and MUI pens.
*
*       The application owns the model. The class copies the column
*       descriptors, not the contents of the cells. The class requests text
*       only for visible fields that have room for text. The marker, cursor,
*       selection, and view origin have separate state. Selection includes
*       whole cells, not partial fields.
*
*   NOTES
*       Call methods in the task that owns the MUI application. Keep
*       borrowed hooks and their data alive until model replacement or
*       disposal.
*       Hooks run synchronously. Do not call mutating grid methods from a
*       hook, change the window handler list, or dispose the object during
*       hooks or notifications. Defer such operations to the event loop.
*       The class does not own model synchronization or undo.
*
*       MUIM_PatternGrid_Copy and MUIM_PatternGrid_Paste transfer FTXT/CHRS
*       text using application-supplied hooks. The application defines the
*       text representation and owns model edits.
*
*       Click a visible cell to focus the grid. Drag to select cells. Use the
*       configured MUI navigation keys to move the cursor; hold down Shift
*       to extend the selection when MUI delivers a navigation action.
*       Keyboard navigation brings the cursor into view.
*
*       Use MUIM_PatternGrid_SetView and the viewport attributes to connect
*       external scroll bars. View origins use row and field indices, not
*       pixels. Dragging outside the grid does not scroll the view.
*       A drag ends on release, loss of the left button, window deactivation,
*       disabling, hiding, or replacement of the model.
*
*/

/****** PatternGrid.mcc/MUIA_PatternGrid_Rows ********************************
*
*   NAME
*       MUIA_PatternGrid_Rows -- [..G], ULONG
*
*   FUNCTION
*       Number of model rows. Initially zero; set with MUIM_PatternGrid_SetModel.
*
*/

/****** PatternGrid.mcc/MUIA_PatternGrid_Columns *****************************
*
*   NAME
*       MUIA_PatternGrid_Columns -- [..G], ULONG
*
*   FUNCTION
*       Number of model columns. Initially zero; set with MUIM_PatternGrid_SetModel.
*
*/

/****** PatternGrid.mcc/MUIA_PatternGrid_CursorRow ***************************
*
*   NAME
*       MUIA_PatternGrid_CursorRow -- [..G], ULONG
*
*   FUNCTION
*       Zero-based cursor row, or MUIV_PatternGrid_None when the model is empty.
*
*/

/****** PatternGrid.mcc/MUIA_PatternGrid_CursorColumn ************************
*
*   NAME
*       MUIA_PatternGrid_CursorColumn -- [..G], ULONG
*
*   FUNCTION
*       Zero-based cursor column, or MUIV_PatternGrid_None when the model is empty.
*
*/

/****** PatternGrid.mcc/MUIA_PatternGrid_CursorField *************************
*
*   NAME
*       MUIA_PatternGrid_CursorField -- [..G], ULONG
*
*   FUNCTION
*       Zero-based cursor field within the cursor column, or
*       MUIV_PatternGrid_None when the model is empty.
*
*/

/****** PatternGrid.mcc/MUIA_PatternGrid_FirstRow ****************************
*
*   NAME
*       MUIA_PatternGrid_FirstRow -- [..G], ULONG
*
*   FUNCTION
*       Zero-based first row of the view. Initially zero. Set with
*       MUIM_PatternGrid_SetView.
*
*/

/****** PatternGrid.mcc/MUIA_PatternGrid_FirstColumn *************************
*
*   NAME
*       MUIA_PatternGrid_FirstColumn -- [..G], ULONG
*
*   FUNCTION
*       Zero-based first column of the view. Initially zero. Set with
*       MUIM_PatternGrid_SetView.
*
*/

/****** PatternGrid.mcc/MUIA_PatternGrid_FirstField **************************
*
*   NAME
*       MUIA_PatternGrid_FirstField -- [..G], ULONG
*
*   FUNCTION
*       Zero-based first field within MUIA_PatternGrid_FirstColumn. Initially
*       zero. Set with MUIM_PatternGrid_SetView.
*
*/

/****** PatternGrid.mcc/MUIA_PatternGrid_VisibleRows *************************
*
*   NAME
*       MUIA_PatternGrid_VisibleRows -- [..G], ULONG
*
*   FUNCTION
*       Number of rows intersecting the inner drawing area, including a partial
*       final row. Zero when hidden or empty. Read again after layout or
*       font changes.
*
*/

/****** PatternGrid.mcc/MUIA_PatternGrid_VisibleColumns **********************
*
*   NAME
*       MUIA_PatternGrid_VisibleColumns -- [..G], ULONG
*
*   FUNCTION
*       Number of columns intersecting the inner drawing area, including partial
*       columns. Zero when hidden or empty. Read again after layout or
*       font changes.
*
*/

/****** PatternGrid.mcc/MUIA_PatternGrid_MarkerRow ***************************
*
*   NAME
*       MUIA_PatternGrid_MarkerRow -- [ISG], ULONG
*
*   FUNCTION
*       Independent marker row. Default MUIV_PatternGrid_None; any out-of-range
*       value hides the marker. Reads return the stored value.
*
*/

/****** PatternGrid.mcc/MUIA_PatternGrid_ReadOnly ****************************
*
*   NAME
*       MUIA_PatternGrid_ReadOnly -- [ISG], BOOL
*
*   FUNCTION
*       When TRUE, prevents edit-hook calls and MUIM_PatternGrid_Paste.
*       Navigation, selection, and MUIM_PatternGrid_Copy remain available.
*       Default FALSE.
*
*/

/****** PatternGrid.mcc/MUIA_PatternGrid_Quiet *******************************
*
*   NAME
*       MUIA_PatternGrid_Quiet -- [ISG], BOOL
*
*   FUNCTION
*       When TRUE, defers class-requested redraws. Setting FALSE requests
*       pending redraws when the object is shown.
*       Default FALSE. External MUI redraws are not suppressed.
*
*/

/****** PatternGrid.mcc/MUIA_PatternGrid_Changed *****************************
*
*   NAME
*       MUIA_PatternGrid_Changed -- [..GN], ULONG
*
*   FUNCTION
*       Change serial, initially zero. Increments modulo 2^32 on successful
*       model, cursor, or selection operations, changed view origins, and accepted
*       edit keys or MUIM_PatternGrid_Paste. Read the other attributes on
*       notification. MUIA_PatternGrid_Quiet does not suppress notifications.
*       Layout alone does not emit this notification; query the viewport
*       after layout.
*
*/

/* Return the nonnegative width of the inner drawing area. */
static ULONG Grid_Width(Object *obj)
{
    return _mwidth(obj) > 0 ? _mwidth(obj) : 0;
}

/* Return the nonnegative height of the inner drawing area. */
static ULONG Grid_Height(Object *obj)
{
    return _mheight(obj) > 0 ? _mheight(obj) : 0;
}

/* Return the nominal character width; use one pixel without a usable font width. */
static ULONG Grid_Unit(Object *obj)
{
    return _font(obj) && _font(obj)->tf_XSize > 0 ? _font(obj)->tf_XSize : 1;
}

/* Return the row height including four pixels of padding, or five without a font. */
static ULONG Grid_Line(Object *obj)
{
    return _font(obj) ? (ULONG)_font(obj)->tf_YSize + 4 : 5;
}

/* Request pending full or partial redraws only while shown and not quiet.
 * Dirty state remains pending until drawing completes. */
static void Grid_Flush(Object *obj, struct PatternGrid_DATA *data)
{
    if (data->shown && !data->quiet && (data->fullRedraw || data->dirtyValid))
        MUI_Redraw(obj, data->fullRedraw ? MADF_DRAWOBJECT : MADF_DRAWUPDATE);
}

/* Accumulate an inclusive dirty rectangle; NULL requests a full redraw.
 * The caller supplies normalized, valid coordinates. */
static void Grid_Mark(struct PatternGrid_DATA *data,
    const struct PatternGrid_Range *r)
{
    if (!r)
        data->fullRedraw = TRUE;
    else if (!data->dirtyValid)
    {
        data->dirty = *r;
        data->dirtyValid = TRUE;
    }
    else
    {
        data->dirty.FirstRow = Grid_Min(data->dirty.FirstRow, r->FirstRow);
        data->dirty.FirstColumn = Grid_Min(data->dirty.FirstColumn, r->FirstColumn);
        data->dirty.LastRow = Grid_Max(data->dirty.LastRow, r->LastRow);
        data->dirty.LastColumn = Grid_Max(data->dirty.LastColumn, r->LastColumn);
    }
}

/* Record the requested dirty region and request drawing when permitted. */
static void Grid_Invalidate(Object *obj, struct PatternGrid_DATA *data,
    const struct PatternGrid_Range *r)
{
    Grid_Mark(data, r);
    Grid_Flush(obj, data);
}

/* Mark every cell in a valid model row; ignore absent or out-of-range rows. */
static void Grid_MarkRow(struct PatternGrid_DATA *data, ULONG row)
{
    struct PatternGrid_Range r;
    if (row >= data->rows || !data->columns)
        return;
    r.FirstRow = r.LastRow = row;
    r.FirstColumn = 0;
    r.LastColumn = data->columns - 1;
    Grid_Mark(data, &r);
}

/* Mark the current selection and cursor cell for repaint before or after a state change. */
static void Grid_MarkCursor(struct PatternGrid_DATA *data)
{
    struct PatternGrid_Range r;
    if (data->selected)
        Grid_Mark(data, &data->selection);
    if (data->row < data->rows && data->column < data->columns)
    {
        r.FirstRow = r.LastRow = data->row;
        r.FirstColumn = r.LastColumn = data->column;
        Grid_Mark(data, &r);
    }
}

/* State is committed before the notification. No callbacks may dispose the
 * object or change its event-handler membership during dispatch. */
static void Grid_Changed(Object *obj, struct PatternGrid_DATA *data)
{
    ULONG serial = ++data->changed;
    SetAttrs(obj, MUIA_PatternGrid_Changed, serial, TAG_DONE);
}

/* Test zero-based row and column indices against the current model dimensions. */
static BOOL Grid_ValidCell(const struct PatternGrid_DATA *data, ULONG row, ULONG col)
{
    return row < data->rows && col < data->columns;
}

/* Move the view to the cursor if shown and nonempty. Return TRUE only
 * when an origin changes; the caller owns redraw and notification. */
static BOOL Grid_Ensure(Object *obj, struct PatternGrid_DATA *data)
{
    ULONG row = data->firstRow, col = data->firstColumn, field = data->firstField;
    ULONG visible;
    if (data->row == MUIV_PatternGrid_None || !data->shown)
        return FALSE;
    visible = Grid_Height(obj) / Grid_Line(obj);
    if (!visible)
        visible = 1;
    if (data->row < data->firstRow)
        data->firstRow = data->row;
    else if (data->row - data->firstRow >= visible)
        data->firstRow = data->row - visible + 1;
    Grid_EnsureView(data->layout, &data->firstColumn, &data->firstField,
        data->column, data->field, Grid_Width(obj), Grid_Unit(obj));
    return row != data->firstRow || col != data->firstColumn || field != data->firstField;
}

/* Window.mui's GetDefaultEvents() already includes IDCMP_MOUSEMOVE and
 * IDCMP_INACTIVEWINDOW on AROS. Changing only these dispatch bits leaves
 * the native window IDCMP mask unchanged and preserves live list traversal.
 * Do not remove/reinsert the handler from a pass-through callback. */
static void Grid_SetDragging(struct PatternGrid_DATA *data, BOOL active)
{
    data->dragging = active;
    data->ehn.ehn_Events = IDCMP_RAWKEY | IDCMP_MOUSEBUTTONS;
    if (active)
        data->ehn.ehn_Events |= IDCMP_MOUSEMOVE | IDCMP_INACTIVEWINDOW;
}

/* Construct an Area with fixed-font and keyboard-navigation defaults.
 * Initialize an empty model, optional initial attributes and the idle handler node. */
IPTR PatternGrid__OM_NEW(Class *cl, Object *obj, struct opSet *msg)
{
    struct PatternGrid_DATA *data;
    obj = (Object *)DoSuperNewTags(cl, obj, NULL,
        MUIA_Font, MUIV_Font_Fixed, MUIA_CycleChain, TRUE,
        MUIA_FillArea, TRUE, TAG_MORE, (IPTR)msg->ops_AttrList);
    if (!obj)
        return 0;
    data = INST_DATA(cl, obj);
    memset(data, 0, sizeof(*data));
    data->row = data->column = data->field = MUIV_PatternGrid_None;
    data->markerRow = GetTagData(MUIA_PatternGrid_MarkerRow,
        MUIV_PatternGrid_None, msg->ops_AttrList);
    data->readOnly = !!GetTagData(MUIA_PatternGrid_ReadOnly, FALSE, msg->ops_AttrList);
    data->quiet = !!GetTagData(MUIA_PatternGrid_Quiet, FALSE, msg->ops_AttrList);
    Grid_SetDragging(data, FALSE);
    data->ehn.ehn_Priority = 1;
    data->ehn.ehn_Flags = MUI_EHF_GUIMODE;
    data->ehn.ehn_Object = obj;
    data->ehn.ehn_Class = cl;
    return (IPTR)obj;
}

/* Release the owned column layout and delegate disposal to Area.
 * Hooks and the model belong to the application. */
IPTR PatternGrid__OM_DISPOSE(Class *cl, Object *obj, Msg msg)
{
    struct PatternGrid_DATA *data = INST_DATA(cl, obj);
    if (data->layout)
        FreeVec(data->layout);
    return DoSuperMethodA(cl, obj, msg);
}

/* Apply mutable grid attributes and delegate to Area. Cancel a drag on
 * direct or inherited disable; reject mutations while a grid hook is active. */
IPTR PatternGrid__OM_SET(Class *cl, Object *obj, struct opSet *msg)
{
    struct PatternGrid_DATA *data = INST_DATA(cl, obj);
    struct TagItem *tags = msg->ops_AttrList, *tag;
    IPTR result;
    if (data->busy)
        return 0;
    while ((tag = NextTagItem(&tags)))
    {
        switch (tag->ti_Tag)
        {
            case MUIA_PatternGrid_MarkerRow:
                if (data->markerRow != (ULONG)tag->ti_Data)
                {
                    Grid_MarkRow(data, data->markerRow);
                    data->markerRow = tag->ti_Data;
                    Grid_MarkRow(data, data->markerRow);
                }
                break;
            case MUIA_PatternGrid_ReadOnly:
                data->readOnly = !!tag->ti_Data;
                break;
            case MUIA_PatternGrid_Quiet:
                data->quiet = !!tag->ti_Data;
                break;
            case MUIA_Disabled:
                if (tag->ti_Data)
                    Grid_SetDragging(data, FALSE);
                break;
        }
    }
    Grid_Flush(obj, data);
    result = DoSuperMethodA(cl, obj, (Msg)msg);
    /* The Area getter includes the inherited disable count. A Group may
     * disable its child using the private nested-disable attribute. */
    if (data->dragging && XGET(obj, MUIA_Disabled))
        Grid_SetDragging(data, FALSE);
    return result;
}

/* Return model, cursor, selection-independent view and state attributes.
 * Calculate visible counts from the current inner area; delegate other queries. */
IPTR PatternGrid__OM_GET(Class *cl, Object *obj, struct opGet *msg)
{
    struct PatternGrid_DATA *data = INST_DATA(cl, obj);
    IPTR val;
    switch (msg->opg_AttrID)
    {
        case MUIA_PatternGrid_Rows: val = data->rows; break;
        case MUIA_PatternGrid_Columns: val = data->columns; break;
        case MUIA_PatternGrid_CursorRow: val = data->row; break;
        case MUIA_PatternGrid_CursorColumn: val = data->column; break;
        case MUIA_PatternGrid_CursorField: val = data->field; break;
        case MUIA_PatternGrid_FirstRow: val = data->firstRow; break;
        case MUIA_PatternGrid_FirstColumn: val = data->firstColumn; break;
        case MUIA_PatternGrid_FirstField: val = data->firstField; break;
        case MUIA_PatternGrid_MarkerRow: val = data->markerRow; break;
        case MUIA_PatternGrid_ReadOnly: val = data->readOnly; break;
        case MUIA_PatternGrid_Quiet: val = data->quiet; break;
        case MUIA_PatternGrid_Changed: val = data->changed; break;
        case MUIA_PatternGrid_VisibleRows:
            val = data->shown ? Grid_VisibleRows(data->rows, data->firstRow,
                Grid_Height(obj), Grid_Line(obj)) : 0;
            break;
        case MUIA_PatternGrid_VisibleColumns:
            val = data->shown && data->rows ? Grid_VisibleColumns(data->layout,
                data->columns, data->firstColumn, data->firstField,
                Grid_Width(obj), Grid_Unit(obj)) : 0;
            break;
        default: return DoSuperMethodA(cl, obj, (Msg)msg);
    }
    *msg->opg_Storage = val;
    return TRUE;
}

/****** PatternGrid.mcc/MUIM_PatternGrid_SetModel ****************************
*
*   NAME
*       MUIM_PatternGrid_SetModel
*
*   SYNOPSIS
*       BOOL ok = DoMethod(obj, MUIM_PatternGrid_SetModel, rows, columns,
*           layout, displayHook, editHook);
*
*   FUNCTION
*       Replace the model dimensions, column layout, and hooks. The class
*       copies the layout but does not copy or own the model contents.
*
*   INPUTS
*       rows - Number of rows, from zero through MUIV_PatternGrid_MaxRows.
*       columns - Number of columns, from zero through MUIV_PatternGrid_MaxColumns.
*                 A nonzero row count requires at least one column.
*       layout - Readable array of columns PatternGrid_Column descriptors. Each
*                descriptor has 1 through MUIV_PatternGrid_MaxFields fields, each
*                with a width of 1 through MUIV_PatternGrid_MaxText nominal
*                character widths. May be NULL if columns is zero.
*       displayHook - Required when rows is nonzero. Receives the grid object
*                     and a PatternGrid_DisplayMessage identifying Row,
*                     Column, and Field. Write up to
*                     MUIV_PatternGrid_MaxText bytes to Text and return the
*                     number of bytes written. Return zero for an empty field.
*                     The class limits the length and shortens text to fit. Use the
*                     current font's encoding.
*       editHook - Optional. Receives a PatternGrid_EditMessage for unclaimed
*                  raw key-down events while the enabled grid has focus and is
*                  writable, excluding Command-qualified keys. Code, Qualifier,
*                  and Event describe the event. Return nonzero if the addressed
*                  cell changed, or zero to reject the edit. The grid consumes
*                  the delivered key in either case. On acceptance, use the
*                  MUIA_PatternGrid_Changed notification to invalidate other
*                  affected cells or advance the cursor.
*
*   RESULT
*       TRUE if the model was replaced; FALSE for invalid arguments,
*       allocation failure, or a call from a grid hook. On failure, the
*       previous model remains unchanged.
*
*   NOTES
*       Replacement clears the selection, resets the viewport, and moves the
*       cursor to the first field or sets it to MUIV_PatternGrid_None if the
*       model is empty. MUIA_PatternGrid_MarkerRow is unchanged. Non-NULL hooks
*       must have an entry point. The class borrows the hooks until model
*       replacement or disposal. Hook messages, including Event, are valid
*       only during the synchronous call.
*
*/
IPTR PatternGrid__MUIM_PatternGrid_SetModel(Class *cl, Object *obj,
    struct MUIP_PatternGrid_SetModel *msg)
{
    struct PatternGrid_DATA *data = INST_DATA(cl, obj);
    struct PatternGrid_Column *layout = NULL;
    if (data->busy || !Grid_ValidLayout(msg->Rows, msg->Columns, msg->Layout)
        || (msg->Rows && !msg->DisplayHook)
        || (msg->DisplayHook && !msg->DisplayHook->h_Entry)
        || (msg->EditHook && !msg->EditHook->h_Entry))
        return FALSE;
    if (msg->Columns)
    {
        ULONG size;
        size = msg->Columns * sizeof(*layout);
        layout = AllocVec(size, MEMF_ANY);
        if (!layout)
            return FALSE;
        CopyMem((APTR)msg->Layout, layout, size);
    }
    if (data->layout)
        FreeVec(data->layout);
    data->layout = layout;
    data->rows = msg->Rows;
    data->columns = msg->Columns;
    data->displayHook = msg->DisplayHook;
    data->editHook = msg->EditHook;
    data->row = data->column = data->field = msg->Rows ? 0 : MUIV_PatternGrid_None;
    data->firstRow = data->firstColumn = data->firstField = 0;
    data->selected = FALSE;
    Grid_SetDragging(data, FALSE);
    data->dirtyValid = FALSE;
    Grid_Invalidate(obj, data, NULL);
    Grid_Changed(obj, data);
    return TRUE;
}

/****** PatternGrid.mcc/MUIM_PatternGrid_SetCursor ***************************
*
*   NAME
*       MUIM_PatternGrid_SetCursor
*
*   SYNOPSIS
*       BOOL ok = DoMethod(obj, MUIM_PatternGrid_SetCursor, row, column,
*           field, extend);
*
*   FUNCTION
*       Move the cursor to a valid field. If the grid is shown, adjust the
*       viewport as needed to show the cursor. The marker is unchanged.
*
*   INPUTS
*       row - Zero-based row index.
*       column - Zero-based column index.
*       field - Zero-based field index within column.
*       extend - Nonzero selects the rectangle from the selection anchor to
*                the new cell. If there is no selection, the previous cursor
*                cell becomes the anchor. Zero clears the selection.
*
*   RESULT
*       TRUE on success; FALSE for invalid indices or a call from a grid hook.
*
*/
IPTR PatternGrid__MUIM_PatternGrid_SetCursor(Class *cl, Object *obj,
    struct MUIP_PatternGrid_SetCursor *msg)
{
    struct PatternGrid_DATA *data = INST_DATA(cl, obj);
    struct PatternGrid_Range r;
    if (data->busy || !Grid_ValidCell(data, msg->Row, msg->Column)
        || msg->Field >= data->layout[msg->Column].Fields)
        return FALSE;
    Grid_MarkCursor(data);
    if (msg->Extend)
    {
        if (!data->selected)
        {
            data->anchorRow = data->row;
            data->anchorColumn = data->column;
        }
        r.FirstRow = data->anchorRow;
        r.FirstColumn = data->anchorColumn;
        r.LastRow = msg->Row;
        r.LastColumn = msg->Column;
        if (!Grid_Range(&data->selection, &r, data->rows, data->columns))
            return FALSE;
        data->selected = TRUE;
    }
    else
        data->selected = FALSE;
    data->row = msg->Row;
    data->column = msg->Column;
    data->field = msg->Field;
    Grid_MarkCursor(data);
    if (Grid_Ensure(obj, data))
        data->fullRedraw = TRUE;
    Grid_Flush(obj, data);
    Grid_Changed(obj, data);
    return TRUE;
}

/****** PatternGrid.mcc/MUIM_PatternGrid_SetView *****************************
*
*   NAME
*       MUIM_PatternGrid_SetView
*
*   SYNOPSIS
*       BOOL ok = DoMethod(obj, MUIM_PatternGrid_SetView, firstRow,
*           firstColumn, firstField);
*
*   FUNCTION
*       Set the view origin without moving the cursor, marker, or selection.
*       If the first field is wider than the viewport, it appears partially
*       at the left edge. Empty space after the last row or column is allowed.
*
*   INPUTS
*       firstRow - Zero-based first row of the view.
*       firstColumn - Zero-based first column of the view.
*       firstField - Zero-based first field within firstColumn.
*
*   RESULT
*       TRUE for a valid origin; FALSE for invalid indices or a call from a
*       grid hook. On failure, the previous origin remains unchanged.
*
*/
IPTR PatternGrid__MUIM_PatternGrid_SetView(Class *cl, Object *obj,
    struct MUIP_PatternGrid_SetView *msg)
{
    struct PatternGrid_DATA *data = INST_DATA(cl, obj);
    if (data->busy || !Grid_ValidCell(data, msg->FirstRow, msg->FirstColumn)
        || msg->FirstField >= data->layout[msg->FirstColumn].Fields)
        return FALSE;
    if (data->firstRow != msg->FirstRow || data->firstColumn != msg->FirstColumn
        || data->firstField != msg->FirstField)
    {
        data->firstRow = msg->FirstRow;
        data->firstColumn = msg->FirstColumn;
        data->firstField = msg->FirstField;
        Grid_Invalidate(obj, data, NULL);
        Grid_Changed(obj, data);
    }
    return TRUE;
}

/****** PatternGrid.mcc/MUIM_PatternGrid_SetSelection ************************
*
*   NAME
*       MUIM_PatternGrid_SetSelection
*
*   SYNOPSIS
*       BOOL ok = DoMethod(obj, MUIM_PatternGrid_SetSelection, range);
*
*   FUNCTION
*       Set a rectangular selection. The class normalizes the inclusive
*       endpoints; the first supplied endpoint remains the anchor for
*       subsequent extension. The cursor, marker, and viewport are unchanged.
*
*   INPUTS
*       range - Pointer to a readable PatternGrid_Range, or NULL to clear the
*               selection. The class copies the range; it does not retain the
*               pointer. Either endpoint may come first.
*
*   RESULT
*       TRUE on success; FALSE for out-of-range indices or a call from a grid
*       hook. On failure, the previous selection remains unchanged.
*
*/
IPTR PatternGrid__MUIM_PatternGrid_SetSelection(Class *cl, Object *obj,
    struct MUIP_PatternGrid_SetSelection *msg)
{
    struct PatternGrid_DATA *data = INST_DATA(cl, obj);
    if (data->busy)
        return FALSE;
    if (msg->Range)
    {
        struct PatternGrid_Range r;
        if (!Grid_Range(&r, msg->Range, data->rows, data->columns))
            return FALSE;
        if (data->selected)
            Grid_Mark(data, &data->selection);
        data->selection = r;
        Grid_Mark(data, &r);
        data->anchorRow = msg->Range->FirstRow;
        data->anchorColumn = msg->Range->FirstColumn;
    }
    else if (data->selected)
        Grid_Mark(data, &data->selection);
    data->selected = msg->Range != NULL;
    Grid_Flush(obj, data);
    Grid_Changed(obj, data);
    return TRUE;
}

/****** PatternGrid.mcc/MUIM_PatternGrid_GetSelection ************************
*
*   NAME
*       MUIM_PatternGrid_GetSelection
*
*   SYNOPSIS
*       BOOL ok = DoMethod(obj, MUIM_PatternGrid_GetSelection, range);
*
*   FUNCTION
*       Copy the normalized inclusive selection.
*
*   INPUTS
*       range - Pointer to a writable PatternGrid_Range.
*
*   RESULT
*       TRUE if a selection was copied; FALSE if there is no selection or
*       range is NULL. On failure, no data is written.
*
*/
IPTR PatternGrid__MUIM_PatternGrid_GetSelection(Class *cl, Object *obj,
    struct MUIP_PatternGrid_GetSelection *msg)
{
    const struct PatternGrid_DATA *data = INST_DATA(cl, obj);
    if (!msg->Range || !data->selected)
        return FALSE;
    *msg->Range = data->selection;
    return TRUE;
}

/****** PatternGrid.mcc/MUIM_PatternGrid_EnsureVisible ***********************
*
*   NAME
*       MUIM_PatternGrid_EnsureVisible
*
*   SYNOPSIS
*       BOOL ok = DoMethod(obj, MUIM_PatternGrid_EnsureVisible);
*
*   FUNCTION
*       Adjust the viewport to show the cursor. If a field or row is too large
*       to fit, position it at the start of the view when necessary.
*
*   RESULT
*       TRUE if the grid is shown and has a cursor, even when the origin is
*       unchanged; FALSE if hidden, empty, or called from a grid hook.
*
*/
IPTR PatternGrid__MUIM_PatternGrid_EnsureVisible(Class *cl, Object *obj,
    struct MUIP_PatternGrid_EnsureVisible *msg)
{
    struct PatternGrid_DATA *data = INST_DATA(cl, obj);
    (void)msg;
    if (data->busy || !data->shown || data->row == MUIV_PatternGrid_None)
        return FALSE;
    if (Grid_Ensure(obj, data))
    {
        Grid_Invalidate(obj, data, NULL);
        Grid_Changed(obj, data);
    }
    return TRUE;
}

/****** PatternGrid.mcc/MUIM_PatternGrid_RedrawCell **************************
*
*   NAME
*       MUIM_PatternGrid_RedrawCell
*
*   SYNOPSIS
*       BOOL ok = DoMethod(obj, MUIM_PatternGrid_RedrawCell, row, column);
*
*   FUNCTION
*       Request a redraw of one cell without modifying the model.
*
*   INPUTS
*       row - Zero-based row index.
*       column - Zero-based column index.
*
*   RESULT
*       TRUE for a valid cell; FALSE for invalid indices or a call from a grid hook.
*
*/
IPTR PatternGrid__MUIM_PatternGrid_RedrawCell(Class *cl, Object *obj,
    struct MUIP_PatternGrid_RedrawCell *msg)
{
    struct PatternGrid_DATA *data = INST_DATA(cl, obj);
    struct PatternGrid_Range r;
    if (data->busy || !Grid_ValidCell(data, msg->Row, msg->Column))
        return FALSE;
    r.FirstRow = r.LastRow = msg->Row;
    r.FirstColumn = r.LastColumn = msg->Column;
    Grid_Invalidate(obj, data, &r);
    return TRUE;
}

/****** PatternGrid.mcc/MUIM_PatternGrid_RedrawRange *************************
*
*   NAME
*       MUIM_PatternGrid_RedrawRange
*
*   SYNOPSIS
*       BOOL ok = DoMethod(obj, MUIM_PatternGrid_RedrawRange, range);
*
*   FUNCTION
*       Request a redraw of the visible cells in an inclusive range. Pending
*       ranges may be merged or superseded by a full redraw.
*
*   INPUTS
*       range - Pointer to a readable PatternGrid_Range. Either endpoint may
*               come first. The class does not retain the pointer.
*
*   RESULT
*       TRUE for a valid range; FALSE if range is NULL, an endpoint is out of
*       bounds, or the method is called from a grid hook.
*
*/
IPTR PatternGrid__MUIM_PatternGrid_RedrawRange(Class *cl, Object *obj,
    struct MUIP_PatternGrid_RedrawRange *msg)
{
    struct PatternGrid_DATA *data = INST_DATA(cl, obj);
    struct PatternGrid_Range r;
    if (data->busy || !Grid_Range(&r, msg->Range, data->rows, data->columns))
        return FALSE;
    Grid_Invalidate(obj, data, &r);
    return TRUE;
}

/* Validate clipboard arguments and snapshot the cursor and normalized
 * selection, or the cursor cell alone. Buffer ownership stays with the caller. */
static BOOL Grid_ClipboardMessage(struct PatternGrid_DATA *data,
    const struct Hook *hook, ULONG limit, struct PatternGrid_ClipboardMessage *m)
{
    if (data->busy || !Grid_ValidCell(data, data->row, data->column)
        || !hook || !hook->h_Entry || !limit || limit > MUIV_PatternGrid_MaxClipboard)
        return FALSE;
    m->Row = data->row;
    m->Column = data->column;
    m->Field = data->field;
    if (data->selected)
        m->Range = data->selection;
    else
    {
        m->Range.FirstRow = m->Range.LastRow = data->row;
        m->Range.FirstColumn = m->Range.LastColumn = data->column;
    }
    return TRUE;
}

/****** PatternGrid.mcc/MUIM_PatternGrid_Copy ********************************
*
*   NAME
*       MUIM_PatternGrid_Copy
*
*   SYNOPSIS
*       BOOL ok = DoMethod(obj, MUIM_PatternGrid_Copy, hook, limit);
*
*   FUNCTION
*       Ask the supplied hook to serialize the selection or cursor cell, then
*       write the returned bytes to clipboard unit 0 as FTXT/CHRS.
*
*   INPUTS
*       hook - Borrowed Hook with an entry point. Receives the grid object and
*              a PatternGrid_ClipboardMessage. Text points to a writable
*              buffer of Capacity bytes; Length is zero. Return the number of
*              bytes written, from 1 through Capacity, or zero to cancel. No
*              terminator is added.
*       limit - Buffer capacity in bytes, from 1 through
*               MUIV_PatternGrid_MaxClipboard.
*
*   RESULT
*       TRUE if the transfer completed; FALSE for invalid arguments, an empty
*       model, a call from a grid hook, allocation or clipboard failure, or
*       hook rejection. This method is available in read-only mode and does
*       not change grid state.
*
*   NOTES
*       Range identifies the selection, or the cursor cell if there is no
*       selection. Row, Column, and Field identify the cursor. The message
*       and buffer are valid only during the synchronous hook.
*       The application defines the text representation and menu shortcuts.
*       A failed write after opening the clipboard may affect its contents.
*
*/
IPTR PatternGrid__MUIM_PatternGrid_Copy(Class *cl, Object *obj,
    struct MUIP_PatternGrid_Copy *msg)
{
    struct PatternGrid_DATA *data = INST_DATA(cl, obj);
    struct PatternGrid_ClipboardMessage m;
    UBYTE *text;
    IPTR count;
    BOOL ok;
    if (!Grid_ClipboardMessage(data, msg->Hook, msg->Limit, &m))
        return FALSE;
    text = AllocVec(msg->Limit, MEMF_CLEAR);
    if (!text)
        return FALSE;
    m.Text = text;
    m.Length = 0;
    m.Capacity = msg->Limit;
    data->busy = TRUE;
    count = CallHookPkt(msg->Hook, obj, &m);
    data->busy = FALSE;
    ok = count > 0 && count <= msg->Limit
        && Grid_WriteClipboard(text, (ULONG)count);
    FreeVec(text);
    return ok;
}

/****** PatternGrid.mcc/MUIM_PatternGrid_Paste *******************************
*
*   NAME
*       MUIM_PatternGrid_Paste
*
*   SYNOPSIS
*       BOOL ok = DoMethod(obj, MUIM_PatternGrid_Paste, hook, limit);
*
*   FUNCTION
*       Read the first FTXT/CHRS chunk from clipboard unit 0 and deliver its
*       complete bytes to the supplied hook. On acceptance, request a full
*       redraw and issue the MUIA_PatternGrid_Changed notification. The class
*       does not interpret the text.
*
*   INPUTS
*       hook - Borrowed Hook with an entry point. Receives the grid object and
*              a PatternGrid_ClipboardMessage. Text contains Length bytes;
*              Capacity equals Length. The text has no terminator. Return TRUE
*              only if the model edit was committed. Return FALSE without
*              modifying the model to reject the edit.
*       limit - Maximum accepted chunk size in bytes, from 1 through
*               MUIV_PatternGrid_MaxClipboard.
*
*   RESULT
*       TRUE if the hook accepted the edit; FALSE if read-only, empty, called
*       from a grid hook, arguments are invalid, the hook rejects the edit, or
*       the clipboard cannot supply a complete nonempty chunk within limit.
*       The hook is not called if clipboard acquisition fails.
*
*   NOTES
*       Range identifies the selection, or the cursor cell if there is no
*       selection. Row, Column, and Field identify the cursor. The message
*       and buffer are valid only during the synchronous hook.
*       The application owns validation, placement, undo, and edit atomicity.
*       Use the MUIA_PatternGrid_Changed notification to adjust the cursor if
*       necessary.
*
*/
IPTR PatternGrid__MUIM_PatternGrid_Paste(Class *cl, Object *obj,
    struct MUIP_PatternGrid_Paste *msg)
{
    struct PatternGrid_DATA *data = INST_DATA(cl, obj);
    struct PatternGrid_ClipboardMessage m;
    UBYTE *text;
    BOOL changed;
    if (data->readOnly || !Grid_ClipboardMessage(data, msg->Hook, msg->Limit, &m))
        return FALSE;
    text = Grid_ReadClipboard(msg->Limit, &m.Length);
    if (!text)
        return FALSE;
    m.Text = text;
    m.Capacity = m.Length;
    data->busy = TRUE;
    changed = !!CallHookPkt(msg->Hook, obj, &m);
    data->busy = FALSE;
    FreeVec(text);
    if (changed)
    {
        Grid_Invalidate(obj, data, NULL);
        Grid_Changed(obj, data);
    }
    return changed;
}

/* Extend Area sizing with a small minimum, a 320 by 160 pixel default
 * contribution and unrestricted maximum dimensions. */
IPTR PatternGrid__MUIM_AskMinMax(Class *cl, Object *obj, struct MUIP_AskMinMax *msg)
{
    DoSuperMethodA(cl, obj, (Msg)msg);
    msg->MinMaxInfo->MinWidth += 8;
    msg->MinMaxInfo->MinHeight += 8;
    msg->MinMaxInfo->DefWidth += 320;
    msg->MinMaxInfo->DefHeight += 160;
    msg->MinMaxInfo->MaxWidth = MUI_MAXMAX;
    msg->MinMaxInfo->MaxHeight = MUI_MAXMAX;
    return TRUE;
}

/* Set up Area, reset the drag state and register the idle window handler.
 * Return FALSE if superclass setup fails. */
IPTR PatternGrid__MUIM_Setup(Class *cl, Object *obj, struct MUIP_Setup *msg)
{
    struct PatternGrid_DATA *data = INST_DATA(cl, obj);
    if (!DoSuperMethodA(cl, obj, (Msg)msg))
        return FALSE;
    Grid_SetDragging(data, FALSE);
    DoMethod(_win(obj), MUIM_Window_AddEventHandler, (IPTR)&data->ehn);
    return TRUE;
}

/* Mark the grid hidden, cancel a drag and remove the window handler
 * before delegating resource cleanup to Area. */
IPTR PatternGrid__MUIM_Cleanup(Class *cl, Object *obj, struct MUIP_Cleanup *msg)
{
    struct PatternGrid_DATA *data = INST_DATA(cl, obj);
    data->shown = FALSE;
    Grid_SetDragging(data, FALSE);
    DoMethod(_win(obj), MUIM_Window_RemEventHandler, (IPTR)&data->ehn);
    return DoSuperMethodA(cl, obj, (Msg)msg);
}

/* On successful Area show, mark the grid visible and request a full
 * redraw; bring the cursor into view when possible. */
IPTR PatternGrid__MUIM_Show(Class *cl, Object *obj, struct MUIP_Show *msg)
{
    struct PatternGrid_DATA *data = INST_DATA(cl, obj);
    IPTR result = DoSuperMethodA(cl, obj, (Msg)msg);
    if (result && !data->shown)
    {
        data->shown = TRUE;
        data->fullRedraw = TRUE;
        Grid_Ensure(obj, data);
    }
    return result;
}

/* Cancel a drag and mark the grid hidden before delegating to Area. */
IPTR PatternGrid__MUIM_Hide(Class *cl, Object *obj, struct MUIP_Hide *msg)
{
    struct PatternGrid_DATA *data = INST_DATA(cl, obj);
    data->shown = FALSE;
    Grid_SetDragging(data, FALSE);
    return DoSuperMethodA(cl, obj, (Msg)msg);
}

/* Paint one nonempty, clipped field using MUI pens. Request text only
 * when the row fits and the field has room; bound the returned length
 * and actual glyph extents before rendering. Draw marker and cursor independently. */
static void Grid_DrawField(Object *obj, struct PatternGrid_DATA *data,
    ULONG row, ULONG col, ULONG field, LONG x, LONG y, ULONG w, ULONG h)
{
    struct RastPort *rp = _rp(obj);
    struct PatternGrid_DisplayMessage m;
    struct TextExtent extent;
    BOOL selected = data->selected && Grid_Contains(&data->selection, row, col);
    BOOL cursor = row == data->row && col == data->column && field == data->field;
    SetAPen(rp, _pens(obj)[selected ? MPEN_FILL : MPEN_BACKGROUND]);
    RectFill(rp, x, y, x + (LONG)w - 1, y + (LONG)h - 1);
    if (row == data->markerRow)
    {
        SetAPen(rp, _pens(obj)[MPEN_MARK]);
        Move(rp, x, y);
        Draw(rp, x + (LONG)w - 1, y);
    }
    if (w > 4 && h >= Grid_Line(obj))
    {
        ULONG n;
        IPTR count;
        memset(&m, 0, sizeof(m));
        m.Row = row;
        m.Column = col;
        m.Field = field;
        count = CallHookPkt(data->displayHook, obj, &m);
        n = count > MUIV_PatternGrid_MaxText ? MUIV_PatternGrid_MaxText : (ULONG)count;
        /* Bound actual glyph extents, not just the nominal advance width. */
        while (n)
        {
            TextExtent(rp, m.Text, n, &extent);
            if (extent.te_Extent.MinX >= -1 && extent.te_Extent.MaxX < (LONG)w - 3
                && extent.te_Extent.MinY >= -(LONG)_font(obj)->tf_Baseline - 1
                && extent.te_Extent.MaxY < (LONG)h - 3 - _font(obj)->tf_Baseline)
                break;
            n--;
        }
        if (n)
        {
            SetAPen(rp, _pens(obj)[selected ? MPEN_SHINE : MPEN_TEXT]);
            Move(rp, x + 2, y + 2 + _font(obj)->tf_Baseline);
            Text(rp, m.Text, n);
        }
    }
    SetAPen(rp, _pens(obj)[cursor ? MPEN_MARK : MPEN_SHADOW]);
    Move(rp, x + (LONG)w - 1, y);
    Draw(rp, x + (LONG)w - 1, y + (LONG)h - 1);
    if (cursor)
    {
        Draw(rp, x, y + (LONG)h - 1);
        Draw(rp, x, y);
        Draw(rp, x + (LONG)w - 1, y);
    }
}

/* Delegate background drawing, then render the visible model fields
 * within the inner area. Restrict updates to pending dirty cells where
 * possible and clear the dirty state after drawing. */
IPTR PatternGrid__MUIM_Draw(Class *cl, Object *obj, struct MUIP_Draw *msg)
{
    struct PatternGrid_DATA *data = INST_DATA(cl, obj);
    IPTR result = DoSuperMethodA(cl, obj, (Msg)msg);
    ULONG row, col, field, dx, dy, w, h, width, height, unit, line;
    BOOL full;
    if (!(msg->flags & (MADF_DRAWOBJECT | MADF_DRAWUPDATE)) || data->busy
        || !_font(obj))
        return result;
    width = Grid_Width(obj);
    height = Grid_Height(obj);
    if (!width || !height)
        return result;
    unit = Grid_Unit(obj);
    line = Grid_Line(obj);
    full = data->fullRedraw || (msg->flags & MADF_DRAWOBJECT) || !data->dirtyValid;
    data->busy = TRUE;
    if (full)
        DoMethod(obj, MUIM_DrawBackground, _mleft(obj), _mtop(obj), width, height,
            _mleft(obj), _mtop(obj), 0);
    SetFont(_rp(obj), _font(obj));
    SetDrMd(_rp(obj), JAM1);
    SetSoftStyle(_rp(obj), 0, AskSoftStyle(_rp(obj)));
    for (row = data->firstRow, dy = 0; row < data->rows && dy < height; row++, dy += h)
    {
        h = Grid_Min(line, height - dy);
        if (!full && (row < data->dirty.FirstRow || row > data->dirty.LastRow))
            continue;
        for (col = data->firstColumn, dx = 0; col < data->columns && dx < width; col++)
            for (field = col == data->firstColumn ? data->firstField : 0;
                field < data->layout[col].Fields && dx < width; field++, dx += w)
            {
                w = Grid_Min(Grid_FieldWidth(&data->layout[col], field, unit), width - dx);
                if (full || Grid_Contains(&data->dirty, row, col))
                    Grid_DrawField(obj, data, row, col, field, _mleft(obj) + (LONG)dx,
                        _mtop(obj) + (LONG)dy, w, h);
            }
    }
    data->busy = data->dirtyValid = data->fullRedraw = FALSE;
    return result;
}

/* Handle valid mouse hits, drag cancellation and focused key-down
 * events. Return Eat only on consumed interaction paths. Keep the
 * handler list intact while updating the drag subscription mask. */
IPTR PatternGrid__MUIM_HandleEvent(Class *cl, Object *obj, struct MUIP_HandleEvent *msg)
{
    struct PatternGrid_DATA *data = INST_DATA(cl, obj);
    struct IntuiMessage *imsg = msg->imsg;
    ULONG row = data->row, col = data->column, field = data->field;
    BOOL extend;
    if (!imsg)
        return 0;
    if (!data->shown || !data->rows || XGET(obj, MUIA_Disabled))
    {
        Grid_SetDragging(data, FALSE);
        return 0;
    }
    if (imsg->Class == IDCMP_MOUSEBUTTONS && imsg->Code == SELECTUP)
    {
        BOOL dragging = data->dragging;
        Grid_SetDragging(data, FALSE);
        return dragging ? MUI_EventHandlerRC_Eat : 0;
    }
    if (imsg->Class == IDCMP_INACTIVEWINDOW ||
        (imsg->Class == IDCMP_MOUSEMOVE && !(imsg->Qualifier & IEQUALIFIER_LEFTBUTTON)))
    {
        Grid_SetDragging(data, FALSE);
        return 0;
    }
    if (data->busy)
        return 0;
    extend = !!(imsg->Qualifier & (IEQUALIFIER_LSHIFT | IEQUALIFIER_RSHIFT));
    if ((imsg->Class == IDCMP_MOUSEBUTTONS && imsg->Code == SELECTDOWN)
        || (imsg->Class == IDCMP_MOUSEMOVE && data->dragging))
    {
        LONG x, y;
        x = imsg->MouseX - _mleft(obj);
        y = imsg->MouseY - _mtop(obj);
        if (x < 0 || y < 0 || (ULONG)x >= Grid_Width(obj) || (ULONG)y >= Grid_Height(obj))
            return 0;
        row = data->firstRow + (ULONG)y / Grid_Line(obj);
        if (row >= data->rows || !Grid_Hit(data->layout, data->columns,
            data->firstColumn, data->firstField, x, Grid_Unit(obj), &col, &field))
            return 0;
        if (imsg->Class == IDCMP_MOUSEBUTTONS)
        {
            Grid_SetDragging(data, TRUE);
            set(_win(obj), MUIA_Window_ActiveObject, (IPTR)obj);
            /* Focus notifications may hide, disable or replace the model. */
            if (!data->dragging || !data->shown || XGET(obj, MUIA_Disabled))
            {
                Grid_SetDragging(data, FALSE);
                return MUI_EventHandlerRC_Eat;
            }
        }
        else
        {
            if (row == data->row && col == data->column && field == data->field)
                return MUI_EventHandlerRC_Eat;
            extend = TRUE;
        }
        DoMethod(obj, MUIM_PatternGrid_SetCursor, row, col, field, extend);
        return MUI_EventHandlerRC_Eat;
    }
    if (imsg->Class != IDCMP_RAWKEY || (imsg->Code & IECODE_UP_PREFIX)
        || XGET(_win(obj), MUIA_Window_ActiveObject) != (IPTR)obj)
        return 0;
    switch (msg->muikey)
    {
        case MUIKEY_UP: if (row) row--; break;
        case MUIKEY_DOWN: if (row + 1 < data->rows) row++; break;
        case MUIKEY_LEFT:
        case MUIKEY_WORDLEFT:
            if (field) field--;
            else if (col) field = data->layout[--col].Fields - 1;
            break;
        case MUIKEY_RIGHT:
        case MUIKEY_WORDRIGHT:
            if (field + 1 < data->layout[col].Fields) field++;
            else if (col + 1 < data->columns) { col++; field = 0; }
            break;
        case MUIKEY_LINESTART: col = field = 0; break;
        case MUIKEY_LINEEND: col = data->columns - 1; field = data->layout[col].Fields - 1; break;
        case MUIKEY_TOP: row = 0; break;
        case MUIKEY_BOTTOM: row = data->rows - 1; break;
        case MUIKEY_PAGEUP:
        {
            ULONG step = Grid_Max(1, Grid_Height(obj) / Grid_Line(obj));
            row -= Grid_Min(row, step);
            break;
        }
        case MUIKEY_PAGEDOWN:
        {
            ULONG step = Grid_Max(1, Grid_Height(obj) / Grid_Line(obj));
            row += Grid_Min(data->rows - 1 - row, step);
            break;
        }
        case MUIKEY_NONE:
            if (!data->readOnly && data->editHook
                && !(imsg->Qualifier & (IEQUALIFIER_LCOMMAND | IEQUALIFIER_RCOMMAND)))
            {
                struct PatternGrid_EditMessage edit;
                struct PatternGrid_Range r;
                BOOL changed;
                edit.Row = row; edit.Column = col; edit.Field = field;
                edit.Code = imsg->Code; edit.Qualifier = imsg->Qualifier;
                edit.Event = imsg;
                data->busy = TRUE;
                changed = !!CallHookPkt(data->editHook, obj, &edit);
                data->busy = FALSE;
                if (changed)
                {
                    r.FirstRow = r.LastRow = row;
                    r.FirstColumn = r.LastColumn = col;
                    Grid_Invalidate(obj, data, &r);
                    Grid_Changed(obj, data);
                }
                /* Window's parent traversal can otherwise deliver this key again. */
                return MUI_EventHandlerRC_Eat;
            }
            return 0;
        default: return 0;
    }
    if (row != data->row || col != data->column || field != data->field)
        DoMethod(obj, MUIM_PatternGrid_SetCursor, row, col, field, extend);
    return MUI_EventHandlerRC_Eat;
}
