/*
 * Copyright (C) 2026, The AROS Development Team. All rights reserved.
 */
#define MUIMASTER_YES_INLINE_STDARG
#include <exec/memory.h>
#include <devices/inputevent.h>
#include <graphics/rastport.h>
#include <intuition/intuition.h>
#include <proto/alib.h>
#include <proto/exec.h>
#include <proto/graphics.h>
#include <proto/intuition.h>
#include <proto/muimaster.h>
#include <proto/utility.h>
#include <string.h>
#include "curve.h"
#include "curve_private.h"

/****** Curve.mcc/MUIC_Curve ***********************************************
*
*   NAME
*       MUIC_Curve
*
*   SUPERCLASS
*       Area.mui
*
*   DESCRIPTION
*       Edit one ordered curve of signed LONG coordinate pairs. Supports
*       hold, linear and smoothstep interpolation. Coordinates are independent
*       of the view dimensions; the four range attributes describe the view.
*       The class owns all copied points and has no timer or file interface.
*
*   NOTES
*       Call methods from the owning Application task. Supply strictly
*       increasing X coordinates; duplicate X values are not accepted.
*       A primary click selects or inserts a point, dragging moves it, and
*       Shift + primary click removes a hit point. The class does not
*       implement undo, playback, multiple curves, or Bezier handles.
*       A drag ends on primary-button release, loss of the left-button
*       qualifier, window deactivation, or a request to disable the object.
*       At most 65535 points are retained.
*
*/
/****** Curve.mcc/MUIM_Curve_SetPoints **************************************
*
*   NAME
*       MUIM_Curve_SetPoints -- Replace all points transactionally.
*
*   SYNOPSIS
*       BOOL ok = DoMethod(obj, MUIM_Curve_SetPoints, points, count);
*
*   INPUTS
*       Points - Readable Curve_Point array for the duration of the call.
*                May be NULL only if Count is zero.
*       Count  - Number of points, from zero through 65535. X values must
*                be strictly increasing. All LONG coordinates are accepted.
*
*   RESULT
*       TRUE on success, FALSE on invalid input or allocation failure.
*       On failure the previous curve is unchanged. No caller pointer is
*       retained. Successful replacement clears the selected point.
*
*/
/****** Curve.mcc/MUIM_Curve_InsertPoint ************************************
*
*   NAME
*       MUIM_Curve_InsertPoint -- Insert a point at its sorted position.
*
*   SYNOPSIS
*       BOOL ok = DoMethod(obj, MUIM_Curve_InsertPoint, x, y, &index);
*
*   INPUTS
*       X, Y  - Signed LONG coordinates.
*       Index - Optional output for the inserted index; may be NULL.
*
*   RESULT
*       TRUE if inserted. FALSE for duplicate X, full storage or allocation
*       failure. Successful insertion selects the new point and ends any
*       active drag. On failure the previous points, selection, and drag
*       state are unchanged.
*
*/
/****** Curve.mcc/MUIM_Curve_RemovePoint ************************************
*
*   NAME
*       MUIM_Curve_RemovePoint -- Delete one point by index.
*
*   SYNOPSIS
*       BOOL ok = DoMethod(obj, MUIM_Curve_RemovePoint, index);
*
*   INPUTS
*       Index - Zero-based index from the current ordered curve.
*
*   RESULT
*       TRUE on success, FALSE if Index is out of range.
*       Selection is cleared by deletion.
*
*/
/****** Curve.mcc/MUIM_Curve_MovePoint **************************************
*
*   NAME
*       MUIM_Curve_MovePoint -- Change a point without reordering it.
*
*   SYNOPSIS
*       BOOL ok = DoMethod(obj, MUIM_Curve_MovePoint, index, x, y);
*
*   INPUTS
*       Index - Existing zero-based point index.
*       X, Y  - New LONG coordinates. X must remain strictly between
*               the two neighboring X coordinates when they exist.
*
*   RESULT
*       TRUE if valid, including an unchanged point. FALSE for an invalid
*       index or an ordering violation. SnapX does not affect this method.
*
*/
/****** Curve.mcc/MUIM_Curve_GetPoint ****************************************
*
*   NAME
*       MUIM_Curve_GetPoint -- Copy a point to caller storage.
*
*   SYNOPSIS
*       BOOL ok = DoMethod(obj, MUIM_Curve_GetPoint, index, &point);
*
*   INPUTS
*       Index - Zero-based point index.
*       Point - Writable Curve_Point destination; must not be NULL.
*
*   RESULT
*       TRUE if copied; FALSE on invalid index or NULL destination.
*
*/
/****** Curve.mcc/MUIM_Curve_Evaluate ****************************************
*
*   NAME
*       MUIM_Curve_Evaluate -- Evaluate the curve at an X coordinate.
*
*   SYNOPSIS
*       BOOL ok = DoMethod(obj, MUIM_Curve_Evaluate, x, &y);
*
*   INPUTS
*       X - Signed LONG sample coordinate, including outside point limits.
*       Y - Writable LONG destination; must not be NULL.
*
*   RESULT
*       TRUE if the curve has at least one point. FALSE for an empty curve
*       or NULL output. Before and after all points the endpoint value is
*       held. Smooth mode uses the cubic smoothstep within each segment,
*       with no overshoot. Interpolated values are rounded to the nearest
*       LONG, with ties away from zero.
*
*/
/****** Curve.mcc/MUIM_Curve_GetCursor **************************************
*
*   NAME
*       MUIM_Curve_GetCursor -- Read the last pointer position in curve units.
*
*   SYNOPSIS
*       BOOL valid = DoMethod(obj, MUIM_Curve_GetCursor, &point);
*
*   INPUTS
*       Point - Writable Curve_Point destination; must not be NULL.
*
*   RESULT
*       TRUE if a cursor position has been recorded and the object is
*       shown and enabled. FALSE if no position is available, the object
*       is hidden or disabled, or Point is NULL. The destination is not
*       modified on failure.
*
*   NOTES
*       Reports coordinates from the last recorded non-drag mouse move,
*       using the view range at the time of that event. A move outside
*       the object invalidates the cursor when no drag is active. Window
*       deactivation and object disablement also invalidate the cursor.
*       The method does not change the curve or selection.
*
*/
/****** Curve.mcc/MUIA_Curve_Interpolation **********************************
*
*   NAME
*       MUIA_Curve_Interpolation -- [ISG], ULONG
*
*   FUNCTION
*       Select Hold (0), Linear (1), or Smooth (2). Smooth uses cubic
*       smoothstep between points; each segment has zero end slope.
*       Default: Linear. An invalid initial value prevents construction;
*       invalid subsequent values leave the mode unchanged.
*
*/
/****** Curve.mcc/MUIA_Curve_SnapX *******************************************
*
*   NAME
*       MUIA_Curve_SnapX -- [ISG], ULONG
*
*   FUNCTION
*       Horizontal mouse-edit snapping interval. Zero disables snapping.
*       The grid is anchored at MinX. The snapped coordinate is limited
*       to the visible X range. During a drag, neighboring points can
*       further limit X to preserve strict ordering, even off the grid.
*       Programmatic point methods use the supplied coordinates exactly.
*
*/
/****** Curve.mcc/MUIA_Curve_MinX ********************************************
*
*   NAME
*       MUIA_Curve_MinX -- [ISG], LONG
*
*   FUNCTION
*       Left boundary of the visible X range. MinX must be less than MaxX.
*       The default range is 0 through 100. All existing point values are
*       retained when the view changes. An invalid initial range prevents
*       construction; an invalid subsequent range update is ignored.
*
*/
/****** Curve.mcc/MUIA_Curve_MaxX ********************************************
*
*   NAME
*       MUIA_Curve_MaxX -- [ISG], LONG
*
*   FUNCTION
*       Right boundary of the visible X range. See MUIA_Curve_MinX.
*
*/
/****** Curve.mcc/MUIA_Curve_MinY ********************************************
*
*   NAME
*       MUIA_Curve_MinY -- [ISG], LONG
*
*   FUNCTION
*       Bottom boundary of the visible Y range. MinY must be less than
*       MaxY; defaults are 0 and 100. Changing the view does not change
*       point coordinates. An invalid initial range prevents construction;
*       an invalid subsequent range update is ignored.
*
*/
/****** Curve.mcc/MUIA_Curve_MaxY ********************************************
*
*   NAME
*       MUIA_Curve_MaxY -- [ISG], LONG
*
*   FUNCTION
*       Top boundary of the visible Y range. See MUIA_Curve_MinY.
*
*/
/****** Curve.mcc/MUIA_Curve_Revision ****************************************
*
*   NAME
*       MUIA_Curve_Revision -- [..G], ULONG
*
*   FUNCTION
*       Increments on each successful replacement, insertion or removal,
*       and on a move that changes a coordinate. It wraps at ULONG
*       maximum. Use this attribute to observe point changes.
*
*/
/****** Curve.mcc/MUIA_Curve_Count *******************************************
*
*   NAME
*       MUIA_Curve_Count -- [..G], ULONG
*
*   FUNCTION
*       Number of retained points, from zero through 65535. Read points
*       by index using MUIM_Curve_GetPoint.
*
*/
/****** Curve.mcc/MUIA_Curve_Selected ****************************************
*
*   NAME
*       MUIA_Curve_Selected -- [..G], ULONG
*
*   FUNCTION
*       Current zero-based selected point index, or
*       MUIV_Curve_NoPoint. Selection does not itself edit curve data.
*
*/

/* Redraw a visible object before notifying consumers of a data change. */
static void Curve_Redraw(Object *obj, struct Curve_DATA *data)
{
    if (data->shown)
        MUI_Redraw(obj, MADF_DRAWOBJECT);
}

/* Signal only after all state mutations; notification may dispose obj. */
static void Curve_Changed(Object *obj, struct Curve_DATA *data)
{
    ++data->revision;
    Curve_Redraw(obj, data);
    set(obj, MUIA_Curve_Revision, data->revision);
}

/* Find the first entry whose X is greater than or equal to x. */
static ULONG Curve_LowerBound(const struct Curve_DATA *data, LONG x)
{
    ULONG lo = 0, hi = data->count;
    while (lo < hi)
    {
        ULONG mid = lo + (hi - lo) / 2;
        if (data->points[mid].X < x)
            lo = mid + 1;
        else
            hi = mid;
    }
    return lo;
}

/* Round a bounded double to a signed LONG without overflowing the cast. */
static LONG Curve_Round(double value)
{
    if (value >= 2147483647.0)
        return 2147483647L;
    if (value <= -2147483648.0)
        return (-2147483647L - 1L);
    return (LONG)(value >= 0.0 ? value + 0.5 : value - 0.5);
}

/* Evaluate in continuous X for rendering; do not quantize pixels to LONG. */
static BOOL Curve_ValueAtDouble(const struct Curve_DATA *data,
                                double x, double *y)
{
    ULONG lo = 0, hi = data->count;
    if (!data->count || !y)
        return FALSE;
    while (lo < hi)
    {
        ULONG mid = lo + (hi - lo) / 2;
        if ((double)data->points[mid].X < x)
            lo = mid + 1;
        else
            hi = mid;
    }
    if (!lo)
        *y = (double)data->points[0].Y;
    else if (lo == data->count)
        *y = (double)data->points[data->count - 1].Y;
    else
    {
        const struct Curve_Point *a, *b;
        double t;
        a = &data->points[lo - 1];
        b = &data->points[lo];
        if (data->interpolation == MUIV_Curve_Interpolation_Hold &&
            x < (double)b->X)
        {
            *y = (double)a->Y;
            return TRUE;
        }
        t = (x - (double)a->X) / ((double)b->X - (double)a->X);
        if (data->interpolation == MUIV_Curve_Interpolation_Smooth)
            t = t * t * (3.0 - 2.0 * t);
        *y = (double)a->Y + t * ((double)b->Y - (double)a->Y);
    }
    return TRUE;
}

/* Round only the public LONG result, after continuous interpolation. */
static BOOL Curve_ValueAt(const struct Curve_DATA *data, LONG x, LONG *y)
{
    double value;
    if (!y || !Curve_ValueAtDouble(data, (double)x, &value))
        return FALSE;
    *y = Curve_Round(value);
    return TRUE;
}

/* Convert a coordinate into a clamped Area-relative pixel. */
static LONG Curve_PixelX(const struct Curve_DATA *data, LONG x, LONG width)
{
    double fraction = ((double)x - (double)data->minX) /
                      ((double)data->maxX - (double)data->minX);
    if (fraction <= 0.0) return 0;
    if (fraction >= 1.0) return width - 1;
    return (LONG)(fraction * (double)(width - 1) + 0.5);
}

/* Invert Y because positive curve values go towards the top edge. */
static LONG Curve_PixelY(const struct Curve_DATA *data, double y, LONG height)
{
    double fraction = ((double)data->maxY - (double)y) /
                      ((double)data->maxY - (double)data->minY);
    if (fraction <= 0.0) return 0;
    if (fraction >= 1.0) return height - 1;
    return (LONG)(fraction * (double)(height - 1) + 0.5);
}

/* Map a clamped pixel into the complete signed LONG coordinate range. */
static LONG Curve_CoordX(const struct Curve_DATA *data, LONG x, LONG width)
{
    double fraction = width > 1 ? (double)x / (double)(width - 1) : 0.0;
    return Curve_Round((double)data->minX + fraction *
                       ((double)data->maxX - (double)data->minX));
}

/* Read a mouse Y position, with the top edge equal to MaxY. */
static LONG Curve_CoordY(const struct Curve_DATA *data, LONG y, LONG height)
{
    double fraction = height > 1 ? (double)y / (double)(height - 1) : 0.0;
    return Curve_Round((double)data->maxY - fraction *
                       ((double)data->maxY - (double)data->minY));
}

/* Snap without signed subtraction overflow, anchored at visible MinX. */
static LONG Curve_SnapX(const struct Curve_DATA *data, LONG x)
{
    unsigned long long offset, step, rounded, maximum;
    if (!data->snapX)
        return x;
    step = (unsigned long long)data->snapX;
    offset = (unsigned long long)((long long)x - (long long)data->minX);
    maximum = (unsigned long long)((long long)data->maxX - (long long)data->minX);
    rounded = ((offset + step / 2ULL) / step) * step;
    if (rounded > maximum)
        rounded = (maximum / step) * step;
    return (LONG)((long long)data->minX + (long long)rounded);
}

/* Copy a replacement array only after validating ordering and ownership. */
static BOOL Curve_Replace(struct Curve_DATA *data,
                          const struct Curve_Point *points, ULONG count)
{
    struct Curve_Point *copy = NULL;
    ULONG i;
    if (count > CURVE_MAX_POINTS || (count && !points))
        return FALSE;
    for (i = 1; i < count; ++i)
        if (points[i - 1].X >= points[i].X)
            return FALSE;
    if (count)
    {
        copy = AllocVec(count * sizeof(*copy), MEMF_ANY);
        if (!copy)
            return FALSE;
        CopyMem(points, copy, count * sizeof(*copy));
    }
    if (data->points)
        FreeVec(data->points);
    data->points = copy;
    data->count = count;
    data->selected = MUIV_Curve_NoPoint;
    data->dragging = FALSE;
    return TRUE;
}

/* Allocate insertion storage before releasing the previously owned array. */
static BOOL Curve_Insert(struct Curve_DATA *data, LONG x, LONG y, ULONG *index)
{
    ULONG at;
    struct Curve_Point *copy;
    if (data->count >= CURVE_MAX_POINTS)
        return FALSE;
    at = Curve_LowerBound(data, x);
    if (at < data->count && data->points[at].X == x)
        return FALSE;
    copy = AllocVec((data->count + 1) * sizeof(*copy), MEMF_ANY);
    if (!copy)
        return FALSE;
    if (at)
        CopyMem(data->points, copy, at * sizeof(*copy));
    copy[at].X = x;
    copy[at].Y = y;
    if (at < data->count)
        CopyMem(&data->points[at], &copy[at + 1],
                (data->count - at) * sizeof(*copy));
    if (data->points)
        FreeVec(data->points);
    data->points = copy;
    ++data->count;
    data->dragging = FALSE;
    data->selected = at;
    if (index)
        *index = at;
    return TRUE;
}

/* Remove one point while keeping the other points in their original order. */
static BOOL Curve_Remove(struct Curve_DATA *data, ULONG index)
{
    if (index >= data->count)
        return FALSE;
    --data->count;
    if (!data->count)
    {
        FreeVec(data->points);
        data->points = NULL;
    }
    else if (index < data->count)
        memmove(&data->points[index], &data->points[index + 1],
                (data->count - index) * sizeof(*data->points));
    data->selected = MUIV_Curve_NoPoint;
    data->dragging = FALSE;
    return TRUE;
}

/* Preserve strict X ordering and only mark an actual coordinate change. */
static BOOL Curve_Move(struct Curve_DATA *data, ULONG index, LONG x, LONG y,
                       BOOL *changed)
{
    if (index >= data->count ||
        (index && x <= data->points[index - 1].X) ||
        (index + 1 < data->count && x >= data->points[index + 1].X))
        return FALSE;
    *changed = data->points[index].X != x || data->points[index].Y != y;
    data->points[index].X = x;
    data->points[index].Y = y;
    return TRUE;
}

/* Return the first marker within six pixels on both axes, if any. */
static ULONG Curve_HitPoint(const struct Curve_DATA *data, LONG x, LONG y,
                            LONG width, LONG height)
{
    ULONG i;
    for (i = 0; i < data->count; ++i)
    {
        LONG px, py;
        if (data->points[i].X < data->minX ||
            data->points[i].X > data->maxX ||
            data->points[i].Y < data->minY ||
            data->points[i].Y > data->maxY)
            continue;
        px = Curve_PixelX(data, data->points[i].X, width);
        py = Curve_PixelY(data, data->points[i].Y, height);
        if (px >= x - 6 && px <= x + 6 && py >= y - 6 && py <= y + 6)
            return i;
    }
    return MUIV_Curve_NoPoint;
}

/* Verify the initial view before requesting superclass storage. */
IPTR Curve__OM_NEW(Class *cl, Object *obj, struct opSet *msg)
{
    struct Curve_DATA *data;
    LONG minX = (LONG)GetTagData(MUIA_Curve_MinX, 0, msg->ops_AttrList);
    LONG maxX = (LONG)GetTagData(MUIA_Curve_MaxX, 100, msg->ops_AttrList);
    LONG minY = (LONG)GetTagData(MUIA_Curve_MinY, 0, msg->ops_AttrList);
    LONG maxY = (LONG)GetTagData(MUIA_Curve_MaxY, 100, msg->ops_AttrList);
    ULONG mode = (ULONG)GetTagData(MUIA_Curve_Interpolation,
                                   MUIV_Curve_Interpolation_Linear,
                                   msg->ops_AttrList);
    if (minX >= maxX || minY >= maxY ||
        mode > MUIV_Curve_Interpolation_Smooth)
        return 0;
    obj = (Object *)DoSuperMethodA(cl, obj, (Msg)msg);
    if (!obj)
        return 0;
    data = INST_DATA(cl, obj);
    data->points = NULL;
    data->count = 0;
    data->minX = minX;
    data->maxX = maxX;
    data->minY = minY;
    data->maxY = maxY;
    data->interpolation = mode;
    data->snapX = (ULONG)GetTagData(MUIA_Curve_SnapX, 0, msg->ops_AttrList);
    data->selected = MUIV_Curve_NoPoint;
    data->revision = 0;
    data->shown = FALSE;
    data->cursorValid = FALSE;
    data->dragging = FALSE;
    data->ehn.ehn_Events = IDCMP_MOUSEBUTTONS | IDCMP_MOUSEMOVE |
                           IDCMP_INACTIVEWINDOW;
    data->ehn.ehn_Priority = 0;
    data->ehn.ehn_Flags = 0;
    data->ehn.ehn_Object = obj;
    data->ehn.ehn_Class = cl;
    return (IPTR)obj;
}

/* Free only the curve-owned point array; MUI has already run Cleanup. */
IPTR Curve__OM_DISPOSE(Class *cl, Object *obj, Msg msg)
{
    struct Curve_DATA *data = INST_DATA(cl, obj);
    if (data->points)
        FreeVec(data->points);
    return DoSuperMethodA(cl, obj, msg);
}

/* Apply view ranges and cancel interaction across disable notifications. */
IPTR Curve__OM_SET(Class *cl, Object *obj, struct opSet *msg)
{
    struct Curve_DATA *data = INST_DATA(cl, obj);
    struct TagItem *tags = msg->ops_AttrList;
    struct TagItem *tag;
    LONG minX = data->minX, maxX = data->maxX;
    LONG minY = data->minY, maxY = data->maxY;
    ULONG mode = data->interpolation, snapX = data->snapX;
    BOOL redraw = FALSE;
    BOOL checkDisabled = FALSE, cursorCleared = FALSE;
    IPTR handled = 0, result;
    while ((tag = NextTagItem(&tags)))
    {
        switch (tag->ti_Tag)
        {
            case MUIA_Disabled:
            case MUIA_NestedDisabled:
                checkDisabled = TRUE;
                if (tag->ti_Data)
                {
                    /* Cancel before synchronous superclass notifications. */
                    data->dragging = FALSE;
                    if (data->cursorValid)
                    {
                        data->cursorValid = FALSE;
                        cursorCleared = TRUE;
                    }
                }
                break;
            case MUIA_Curve_MinX: minX = (LONG)tag->ti_Data; ++handled; break;
            case MUIA_Curve_MaxX: maxX = (LONG)tag->ti_Data; ++handled; break;
            case MUIA_Curve_MinY: minY = (LONG)tag->ti_Data; ++handled; break;
            case MUIA_Curve_MaxY: maxY = (LONG)tag->ti_Data; ++handled; break;
            case MUIA_Curve_Interpolation:
                if ((ULONG)tag->ti_Data <= MUIV_Curve_Interpolation_Smooth)
                    mode = (ULONG)tag->ti_Data;
                ++handled;
                break;
            case MUIA_Curve_SnapX: snapX = (ULONG)tag->ti_Data; ++handled; break;
        }
    }
    if (minX < maxX && (minX != data->minX || maxX != data->maxX))
    {
        data->minX = minX;
        data->maxX = maxX;
        redraw = TRUE;
    }
    if (minY < maxY && (minY != data->minY || maxY != data->maxY))
    {
        data->minY = minY;
        data->maxY = maxY;
        redraw = TRUE;
    }
    if (mode != data->interpolation)
    {
        data->interpolation = mode;
        redraw = TRUE;
    }
    data->snapX = snapX;
    if (redraw)
        Curve_Redraw(obj, data);
    result = handled + DoSuperMethodA(cl, obj, (Msg)msg);
    if (checkDisabled)
    {
        IPTR disabled = FALSE;
        GetAttr(MUIA_Disabled, obj, &disabled);
        if (disabled)
        {
            data->dragging = FALSE;
            if (data->cursorValid)
            {
                data->cursorValid = FALSE;
                cursorCleared = TRUE;
            }
        }
        if (cursorCleared)
            Curve_Redraw(obj, data);
    }
    return result;
}

/* Read class-owned properties without exposing mutable storage. */
IPTR Curve__OM_GET(Class *cl, Object *obj, struct opGet *msg)
{
    struct Curve_DATA *data = INST_DATA(cl, obj);
    switch (msg->opg_AttrID)
    {
        case MUIA_Curve_MinX: *msg->opg_Storage = (IPTR)data->minX; break;
        case MUIA_Curve_MaxX: *msg->opg_Storage = (IPTR)data->maxX; break;
        case MUIA_Curve_MinY: *msg->opg_Storage = (IPTR)data->minY; break;
        case MUIA_Curve_MaxY: *msg->opg_Storage = (IPTR)data->maxY; break;
        case MUIA_Curve_Interpolation: *msg->opg_Storage = data->interpolation; break;
        case MUIA_Curve_SnapX: *msg->opg_Storage = data->snapX; break;
        case MUIA_Curve_Revision: *msg->opg_Storage = data->revision; break;
        case MUIA_Curve_Selected: *msg->opg_Storage = data->selected; break;
        case MUIA_Curve_Count: *msg->opg_Storage = data->count; break;
        default: return DoSuperMethodA(cl, obj, (Msg)msg);
    }
    return TRUE;
}

/* Request a scalable drawing surface without constraining the parent Group. */
IPTR Curve__MUIM_AskMinMax(Class *cl, Object *obj, struct MUIP_AskMinMax *msg)
{
    DoSuperMethodA(cl, obj, (Msg)msg);
    msg->MinMaxInfo->MinWidth += 8;
    msg->MinMaxInfo->MinHeight += 8;
    msg->MinMaxInfo->DefWidth += 240;
    msg->MinMaxInfo->DefHeight += 120;
    msg->MinMaxInfo->MaxWidth = MUI_MAXMAX;
    msg->MinMaxInfo->MaxHeight = MUI_MAXMAX;
    return TRUE;
}

/* Register mouse input only while a valid Area setup is active. */
IPTR Curve__MUIM_Setup(Class *cl, Object *obj, struct MUIP_Setup *msg)
{
    struct Curve_DATA *data = INST_DATA(cl, obj);
    if (!DoSuperMethodA(cl, obj, (Msg)msg))
        return FALSE;
    DoMethod(_win(obj), MUIM_Window_AddEventHandler, (IPTR)&data->ehn);
    return TRUE;
}

/* End dragging and remove input before the superclass releases render state. */
IPTR Curve__MUIM_Cleanup(Class *cl, Object *obj, struct MUIP_Cleanup *msg)
{
    struct Curve_DATA *data = INST_DATA(cl, obj);
    data->shown = FALSE;
    data->dragging = FALSE;
    data->cursorValid = FALSE;
    DoMethod(_win(obj), MUIM_Window_RemEventHandler, (IPTR)&data->ehn);
    return DoSuperMethodA(cl, obj, (Msg)msg);
}

/* Mark the Area visible only after a successful superclass Show. */
IPTR Curve__MUIM_Show(Class *cl, Object *obj, Msg msg)
{
    struct Curve_DATA *data = INST_DATA(cl, obj);
    if (!DoSuperMethodA(cl, obj, msg))
        return FALSE;
    data->shown = TRUE;
    return TRUE;
}

/* Cancel interaction before Hide; never use the screen after Cleanup. */
IPTR Curve__MUIM_Hide(Class *cl, Object *obj, Msg msg)
{
    struct Curve_DATA *data = INST_DATA(cl, obj);
    data->shown = FALSE;
    data->dragging = FALSE;
    data->cursorValid = FALSE;
    return DoSuperMethodA(cl, obj, msg);
}

/* Draw with only the superclass-provided RastPort and theme pens. */
IPTR Curve__MUIM_Draw(Class *cl, Object *obj, struct MUIP_Draw *msg)
{
    struct Curve_DATA *data = INST_DATA(cl, obj);
    struct RastPort *rp;
    LONG left, top, width, height, x, y;
    DoSuperMethodA(cl, obj, (Msg)msg);
    if (!(msg->flags & (MADF_DRAWOBJECT | MADF_DRAWUPDATE)) || !_rp(obj))
        return 0;
    left = _mleft(obj);
    top = _mtop(obj);
    width = _mwidth(obj);
    height = _mheight(obj);
    if (width <= 0 || height <= 0 || width > 32768 || height > 32768)
        return 0;
    if (!(msg->flags & MADF_DRAWOBJECT))
        DoMethod(obj, MUIM_DrawBackground, left, top, width, height,
                 left, top, 0);
    rp = _rp(obj);
    SetDrMd(rp, JAM1);
    SetAPen(rp, _pens(obj)[MPEN_SHADOW]);
    if (data->minY <= 0 && data->maxY >= 0)
    {
        y = top + Curve_PixelY(data, 0, height);
        Move(rp, left, y);
        Draw(rp, left + width - 1, y);
    }
    if (data->count)
    {
        LONG previousY = 0;
        ULONG i;
        SetAPen(rp, _pens(obj)[MPEN_TEXT]);
        for (x = 0; x < width; ++x)
        {
            double sampleX = (double)data->minX +
                (width > 1 ? (double)x / (double)(width - 1) : 0.0) *
                ((double)data->maxX - (double)data->minX);
            double sampleY;
            Curve_ValueAtDouble(data, sampleX, &sampleY);
            y = top + Curve_PixelY(data, sampleY, height);
            if (x == 0)
                WritePixel(rp, left, y);
            else
            {
                Move(rp, left + x - 1, previousY);
                Draw(rp, left + x, y);
            }
            previousY = y;
        }
        for (i = 0; i < data->count; ++i)
        {
            LONG px = Curve_PixelX(data, data->points[i].X, width);
            LONG py = Curve_PixelY(data, data->points[i].Y, height);
            if (data->points[i].X < data->minX ||
                data->points[i].X > data->maxX ||
                data->points[i].Y < data->minY ||
                data->points[i].Y > data->maxY)
                continue;
            SetAPen(rp, _pens(obj)[i == data->selected ? MPEN_FILL : MPEN_TEXT]);
            RectFill(rp,
                     left + (px > 2 ? px - 2 : 0),
                     top + (py > 2 ? py - 2 : 0),
                     left + (px + 2 < width ? px + 2 : width - 1),
                     top + (py + 2 < height ? py + 2 : height - 1));
        }
    }
    if (data->cursorValid)
    {
        SetAPen(rp, _pens(obj)[MPEN_SHADOW]);
        x = left + Curve_PixelX(data, data->cursor.X, width);
        Move(rp, x, top);
        Draw(rp, x, top + height - 1);
    }
    return 0;
}

/* Feed mouse edits through the same sorted-point operations as the public API. */
IPTR Curve__MUIM_HandleEvent(Class *cl, Object *obj,
                              struct MUIP_HandleEvent *msg)
{
    struct Curve_DATA *data = INST_DATA(cl, obj);
    struct IntuiMessage *imsg = msg->imsg;
    LONG x, y, width, height, px, py;
    BOOL inside, changed;
    ULONG hit;
    if (!data->shown || !imsg)
        return DoSuperMethodA(cl, obj, (Msg)msg);
    if (imsg->Class == IDCMP_INACTIVEWINDOW)
    {
        data->dragging = FALSE;
        if (data->cursorValid)
        {
            data->cursorValid = FALSE;
            Curve_Redraw(obj, data);
        }
        return DoSuperMethodA(cl, obj, (Msg)msg);
    }
    if (imsg->Class != IDCMP_MOUSEMOVE &&
        imsg->Class != IDCMP_MOUSEBUTTONS)
        return DoSuperMethodA(cl, obj, (Msg)msg);
    if (imsg->Class == IDCMP_MOUSEMOVE &&
        !(imsg->Qualifier & IEQUALIFIER_LEFTBUTTON))
        data->dragging = FALSE;
    if (imsg->Class == IDCMP_MOUSEBUTTONS && imsg->Code == SELECTUP)
    {
        if (data->dragging)
        {
            data->dragging = FALSE;
            return MUI_EventHandlerRC_Eat;
        }
        return DoSuperMethodA(cl, obj, (Msg)msg);
    }
    x = (LONG)imsg->MouseX - _mleft(obj);
    y = (LONG)imsg->MouseY - _mtop(obj);
    width = _mwidth(obj);
    height = _mheight(obj);
    if (width <= 0 || height <= 0 || width > 32768 || height > 32768)
        return DoSuperMethodA(cl, obj, (Msg)msg);
    inside = x >= 0 && x < width && y >= 0 && y < height;
    if (imsg->Class == IDCMP_MOUSEMOVE)
    {
        if (data->dragging && data->selected < data->count)
        {
            /* Clamp the pointer while dragging outside the view. */
            px = x < 0 ? 0 : (x >= width ? width - 1 : x);
            py = y < 0 ? 0 : (y >= height ? height - 1 : y);
            x = Curve_SnapX(data, Curve_CoordX(data, px, width));
            y = Curve_CoordY(data, py, height);
            if (data->selected && x <= data->points[data->selected - 1].X)
                x = data->points[data->selected - 1].X + 1;
            if (data->selected + 1 < data->count &&
                x >= data->points[data->selected + 1].X)
                x = data->points[data->selected + 1].X - 1;
            if (Curve_Move(data, data->selected, x, y, &changed) && changed)
            {
                Curve_Changed(obj, data);
                return MUI_EventHandlerRC_Eat;
            }
            return MUI_EventHandlerRC_Eat;
        }
        if (inside)
        {
            struct Curve_Point pointer;
            pointer.X = Curve_CoordX(data, x, width);
            pointer.Y = Curve_CoordY(data, y, height);
            if (!data->cursorValid || pointer.X != data->cursor.X ||
                pointer.Y != data->cursor.Y)
            {
                data->cursor = pointer;
                data->cursorValid = TRUE;
                Curve_Redraw(obj, data);
            }
        }
        else if (data->cursorValid)
        {
            data->cursorValid = FALSE;
            Curve_Redraw(obj, data);
        }
        return DoSuperMethodA(cl, obj, (Msg)msg);
    }
    if (imsg->Code != SELECTDOWN || !inside)
        return DoSuperMethodA(cl, obj, (Msg)msg);
    hit = Curve_HitPoint(data, x, y, width, height);
    if (hit != MUIV_Curve_NoPoint)
    {
        if (imsg->Qualifier & (IEQUALIFIER_LSHIFT | IEQUALIFIER_RSHIFT))
        {
            if (Curve_Remove(data, hit))
            {
                Curve_Changed(obj, data);
                return MUI_EventHandlerRC_Eat;
            }
        }
        data->selected = hit;
        data->dragging = TRUE;
        Curve_Redraw(obj, data);
        return MUI_EventHandlerRC_Eat;
    }
    px = Curve_SnapX(data, Curve_CoordX(data, x, width));
    py = Curve_CoordY(data, y, height);
    hit = Curve_LowerBound(data, px);
    if (hit < data->count && data->points[hit].X == px)
    {
        data->selected = hit;
        data->dragging = TRUE;
        Curve_Redraw(obj, data);
        return MUI_EventHandlerRC_Eat;
    }
    if (Curve_Insert(data, px, py, &hit))
    {
        data->dragging = TRUE;
        Curve_Changed(obj, data);
        return MUI_EventHandlerRC_Eat;
    }
    return DoSuperMethodA(cl, obj, (Msg)msg);
}

/* Replace the owned point buffer without exposing caller allocation lifetime. */
IPTR Curve__MUIM_Curve_SetPoints(Class *cl, Object *obj,
                                  struct MUIP_Curve_SetPoints *msg)
{
    struct Curve_DATA *data = INST_DATA(cl, obj);
    if (!Curve_Replace(data, msg->Points, msg->Count))
        return FALSE;
    Curve_Changed(obj, data);
    return TRUE;
}

/* Insert a unique X coordinate; return its index before notifying. */
IPTR Curve__MUIM_Curve_InsertPoint(Class *cl, Object *obj,
                                    struct MUIP_Curve_InsertPoint *msg)
{
    struct Curve_DATA *data = INST_DATA(cl, obj);
    if (!Curve_Insert(data, msg->X, msg->Y, msg->Index))
        return FALSE;
    Curve_Changed(obj, data);
    return TRUE;
}

/* Delete a valid index while preserving ordering and ownership. */
IPTR Curve__MUIM_Curve_RemovePoint(Class *cl, Object *obj,
                                    struct MUIP_Curve_RemovePoint *msg)
{
    struct Curve_DATA *data = INST_DATA(cl, obj);
    if (!Curve_Remove(data, msg->Index))
        return FALSE;
    Curve_Changed(obj, data);
    return TRUE;
}

/* Reject an ordering violation rather than silently moving other points. */
IPTR Curve__MUIM_Curve_MovePoint(Class *cl, Object *obj,
                                  struct MUIP_Curve_MovePoint *msg)
{
    struct Curve_DATA *data = INST_DATA(cl, obj);
    BOOL changed;
    if (!Curve_Move(data, msg->Index, msg->X, msg->Y, &changed))
        return FALSE;
    if (changed)
        Curve_Changed(obj, data);
    return TRUE;
}

/* Return a value copy, never an internal or borrowed point pointer. */
IPTR Curve__MUIM_Curve_GetPoint(Class *cl, Object *obj,
                                 struct MUIP_Curve_GetPoint *msg)
{
    struct Curve_DATA *data = INST_DATA(cl, obj);
    if (!msg->Point || msg->Index >= data->count)
        return FALSE;
    *msg->Point = data->points[msg->Index];
    return TRUE;
}

/* Use the identical interpolation contract for rendering and public sampling. */
IPTR Curve__MUIM_Curve_Evaluate(Class *cl, Object *obj,
                                 struct MUIP_Curve_Evaluate *msg)
{
    struct Curve_DATA *data = INST_DATA(cl, obj);
    return Curve_ValueAt(data, msg->X, msg->Y);
}

/* Read the transient pointer without modifying the curve or selection. */
IPTR Curve__MUIM_Curve_GetCursor(Class *cl, Object *obj,
                                  struct MUIP_Curve_GetCursor *msg)
{
    struct Curve_DATA *data = INST_DATA(cl, obj);
    IPTR disabled = FALSE;
    if (!data->shown || !data->cursorValid || !msg->Point)
        return FALSE;
    GetAttr(MUIA_Disabled, obj, &disabled);
    if (disabled)
        return FALSE;
    *msg->Point = data->cursor;
    return TRUE;
}
