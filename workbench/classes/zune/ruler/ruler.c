/*
    Copyright (C) 2026, The AROS Development Team. All rights reserved.
*/
#define MUIMASTER_YES_INLINE_STDARG
#include <devices/inputevent.h>
#include <exec/memory.h>
#include <graphics/rastport.h>
#include <intuition/intuition.h>
#include <proto/alib.h>
#include <proto/exec.h>
#include <proto/graphics.h>
#include <proto/intuition.h>
#include <proto/muimaster.h>
#include <proto/utility.h>
#include <string.h>
#include "ruler_private.h"

#define RULER_MAX ((QUAD)(((UQUAD)1 << 63) - 1))
#define RULER_MIN (-RULER_MAX - 1)

/****** Ruler.mcc/MUIC_Ruler ***********************************************
*
*   NAME
*       MUIC_Ruler
*
*   SUPERCLASS
*       Area.mui
*
*   DESCRIPTION
*       Draw a horizontal or vertical scale, an optional cursor, and
*       passive marks. Coordinates are signed 48.16 fixed point; scale
*       is positive 16.16 units per pixel. A reversed view decreases
*       toward the right or bottom. Grid marks are aligned to zero.
*       The application controls scrolling, zoom, snapping, and units.
*       Use independent objects for independent axes. By default the
*       cross-axis dimension is compact and font-relative. Vertical
*       rulers reserve room for a signed three-digit label and ticks.
*       At construction, use MUIA_FixWidth or MUIA_FixWidthTxt
*       for wider vertical labels,
*       or MUIA_FixHeight or MUIA_FixHeightTxt for horizontal rulers.
*       Labels that do not fit are omitted; ticks remain visible.
*
*       Call methods in the owning Application task. Label hooks must
*       not mutate or dispose the object during drawing.
*
*/
/****** Ruler.mcc/MUIA_Ruler_Horiz *****************************************
*
*   NAME
*       MUIA_Ruler_Horiz
*
*   FUNCTION
*       [I.G], BOOL.
*       Select horizontal (TRUE, default) or vertical (FALSE) layout
*       at construction. The orientation cannot be changed afterwards.
*
*/
/****** Ruler.mcc/MUIA_Ruler_Changed ***************************************
*
*   NAME
*       MUIA_Ruler_Changed
*
*   FUNCTION
*       [..G], ULONG.
*       Notification serial, initially zero. A valid primary press, or a drag
*       to a different coordinate, increments the serial modulo 2^32.
*       Read the coordinate using MUIM_Ruler_GetPosition. The cursor
*       is never changed by mouse input. Input is clamped to the axis.
*
*/
/****** Ruler.mcc/MUIM_Ruler_SetView ****************************************
*
*   NAME
*       MUIM_Ruler_SetView
*
*   FUNCTION
*       Replace the scale and cursor configuration.
*
*   SYNOPSIS
*       BOOL ok = DoMethod(obj, MUIM_Ruler_SetView, view);
*
*   INPUTS
*       View - Readable struct RulerView. Origin is the coordinate at
*              pixel zero. Scale is a nonzero ULONG in 16.16 units per
*              pixel. Major and Minor are signed 48.16 intervals and must
*              be nonnegative; zero disables that grid. Cursor is a
*              signed 48.16 coordinate; CursorVisible enables it. Reverse
*              reverses the direction.
*              LabelHook may be NULL for integer labels (truncated
*              toward zero). Otherwise CallHookPkt receives the ruler
*              object and a struct RulerLabel with Value and initially
*              empty Text. Write a terminated label of at most 63 bytes;
*              return TRUE to draw it, FALSE to suppress it.
*
*   RESULT
*       TRUE on success, FALSE for invalid arguments. On failure the
*       previous view remains unchanged. The structure is copied; the
*       hook is borrowed and must remain valid until replaced or disposal.
*       Defaults: origin zero, scale one, major ten, minor one, hidden
*       cursor, forward direction, no hook.
*
*/
/****** Ruler.mcc/MUIM_Ruler_GetView ****************************************
*
*   NAME
*       MUIM_Ruler_GetView
*
*   FUNCTION
*       Copy the current view.
*
*   SYNOPSIS
*       BOOL ok = DoMethod(obj, MUIM_Ruler_GetView, view);
*
*   INPUTS
*       View - Writable struct RulerView.
*
*   RESULT
*       TRUE on success, FALSE for NULL. The copied hook remains borrowed.
*
*/
/****** Ruler.mcc/MUIM_Ruler_SetMarkers *************************************
*
*   NAME
*       MUIM_Ruler_SetMarkers
*
*   FUNCTION
*       Replace the passive marks.
*
*   SYNOPSIS
*       BOOL ok = DoMethod(obj, MUIM_Ruler_SetMarkers, markers, count);
*
*   INPUTS
*       Markers - Readable array of Count native QUAD coordinates.
*       Count   - Zero to clear (Markers may be NULL), or up to
*                 MUIV_Ruler_MaxMarkers.
*
*   RESULT
*       TRUE on success. FALSE on invalid input or allocation failure;
*       the previous marks remain unchanged. The array is copied.
*
*/
/****** Ruler.mcc/MUIM_Ruler_PixelToValue ***********************************
*
*   NAME
*       MUIM_Ruler_PixelToValue
*
*   FUNCTION
*       Convert an axis offset to a coordinate.
*
*   SYNOPSIS
*       BOOL ok = DoMethod(obj, MUIM_Ruler_PixelToValue, pixel, value);
*
*   INPUTS
*       Pixel - Signed LONG offset from the content's left or top edge.
*       Value - Writable QUAD pointer.
*
*   RESULT
*       TRUE on success; FALSE for NULL or coordinate overflow. The
*       output is unchanged on failure. No visible-area clamp is applied.
*
*/
/****** Ruler.mcc/MUIM_Ruler_ValueToPixel ***********************************
*
*   NAME
*       MUIM_Ruler_ValueToPixel
*
*   FUNCTION
*       Convert a coordinate to an axis offset.
*
*   SYNOPSIS
*       BOOL ok = DoMethod(obj, MUIM_Ruler_ValueToPixel, value, pixel);
*
*   INPUTS
*       Value - Readable QUAD pointer.
*       Pixel - Writable LONG pointer.
*
*   RESULT
*       TRUE on success; FALSE for NULL or LONG overflow. Rounds down
*       toward negative infinity. Output is unchanged on failure.
*
*/
/****** Ruler.mcc/MUIM_Ruler_GetPosition ************************************
*
*   NAME
*       MUIM_Ruler_GetPosition
*
*   FUNCTION
*       Copy the last requested mouse position.
*
*   SYNOPSIS
*       BOOL ok = DoMethod(obj, MUIM_Ruler_GetPosition, value);
*
*   INPUTS
*       Value - Writable QUAD pointer.
*
*   RESULT
*       TRUE after a valid press or drag; otherwise FALSE, including NULL.
*       Output is unchanged on failure. View changes retain this value.
*
*/

/*
 * Convert an axis offset using the current view. Return FALSE without
 * writing the result if adding the signed displacement would overflow.
 */
static BOOL Ruler_Value(const struct RulerView *v, LONG pixel, QUAD *out)
{
    QUAD delta = (QUAD)pixel * v->Scale;
    if (v->Reverse)
        delta = -delta;
    if ((delta > 0 && v->Origin > RULER_MAX - delta) ||
        (delta < 0 && v->Origin < RULER_MIN - delta))
        return FALSE;
    *out = v->Origin + delta;
    return TRUE;
}

/*
 * Map a coordinate to a signed axis offset, rounding down. Unsigned
 * distance arithmetic preserves the full range of the two coordinates.
 * Leave the result unchanged if it cannot be represented as a LONG.
 */
static BOOL Ruler_Pixel(const struct RulerView *v, QUAD value, LONG *out)
{
    BOOL negative = value < v->Origin;
    UQUAD distance = negative ? (UQUAD)v->Origin - (UQUAD)value
        : (UQUAD)value - (UQUAD)v->Origin;
    UQUAD pixel = distance / v->Scale;
    if (v->Reverse && distance)
        negative = !negative;
    if (negative && distance % v->Scale)
        ++pixel;
    if (pixel > (negative ? 2147483648ULL : 2147483647ULL))
        return FALSE;
    *out = negative ? (LONG)(-(QUAD)pixel) : (LONG)pixel;
    return TRUE;
}

/*
 * Request object redraw only while the object is shown. Hidden objects
 * retain their updated data for the next draw.
 */
static void Ruler_Redraw(Object *obj, const struct Ruler_DATA *data)
{
    if (data->shown)
        MUI_Redraw(obj, MADF_DRAWOBJECT);
}

/*
 * Subscribe to motion and window deactivation only during a primary-button
 * drag. Re-register the same node so Window recomputes its event mask.
 * Call only on consuming primary-button transitions, never on a
 * pass-through event or from a synchronous notification.
 */
static void Ruler_Listen(Object *obj, struct Ruler_DATA *data, BOOL drag)
{
    ULONG events = IDCMP_MOUSEBUTTONS;
    if (drag)
        events |= IDCMP_MOUSEMOVE | IDCMP_INACTIVEWINDOW;
    if (data->ehn.ehn_Events != events)
    {
        if (data->handlerAdded)
            DoMethod(_win(obj), MUIM_Window_RemEventHandler, (IPTR)&data->ehn);
        data->ehn.ehn_Events = events;
        if (data->handlerAdded)
            DoMethod(_win(obj), MUIM_Window_AddEventHandler, (IPTR)&data->ehn);
    }
    data->dragging = drag;
}

/*
 * Cancel without relinking the handler. Window's GetDefaultEvents includes
 * all three ruler events, so narrowing this node's filter cannot change
 * the native window IDCMP mask. HandleInputEvent reads the filter directly.
 * This keeps the traversal links stable even during a notification.
 */
static void Ruler_CancelDrag(struct Ruler_DATA *data)
{
    data->dragging = FALSE;
    data->ehn.ehn_Events = IDCMP_MOUSEBUTTONS;
}

/*
 * Construct an Area object and initialize its instance defaults. Record
 * the orientation and construction-time native fixed-size override.
 */
IPTR Ruler__OM_NEW(Class *cl, Object *obj, struct opSet *msg)
{
    struct Ruler_DATA *data;
    obj = (Object *)DoSuperMethodA(cl, obj, (Msg)msg);
    if (!obj)
        return 0;
    data = INST_DATA(cl, obj);
    memset(data, 0, sizeof(*data));
    data->horiz = !!GetTagData(MUIA_Ruler_Horiz, TRUE, msg->ops_AttrList);
    if (data->horiz)
        data->explicitThickness =
            GetTagData(MUIA_FixHeight, 0, msg->ops_AttrList) != 0 ||
            GetTagData(MUIA_FixHeightTxt, 0, msg->ops_AttrList) != 0;
    else
        data->explicitThickness =
            GetTagData(MUIA_FixWidth, 0, msg->ops_AttrList) != 0 ||
            GetTagData(MUIA_FixWidthTxt, 0, msg->ops_AttrList) != 0;
    data->view.Scale = MUIV_Ruler_One;
    data->view.Major = 10 * MUIV_Ruler_One;
    data->view.Minor = MUIV_Ruler_One;
    data->ehn.ehn_Events = IDCMP_MOUSEBUTTONS;
    data->ehn.ehn_Object = obj;
    data->ehn.ehn_Class = cl;
    return (IPTR)obj;
}

/*
 * Release the owned marker array before disposing the superclass object.
 * The label hook is borrowed and is not released here.
 */
IPTR Ruler__OM_DISPOSE(Class *cl, Object *obj, Msg msg)
{
    const struct Ruler_DATA *data = INST_DATA(cl, obj);
    if (data->markers)
        FreeVec(data->markers);
    return DoSuperMethodA(cl, obj, msg);
}

/*
 * Cancel an active drag when the object is disabled directly or by a
 * parent group, then forward the original message to the superclass.
 */
IPTR Ruler__OM_SET(Class *cl, Object *obj, struct opSet *msg)
{
    struct Ruler_DATA *data = INST_DATA(cl, obj);
    if (GetTagData(MUIA_Disabled, FALSE, msg->ops_AttrList) ||
        GetTagData(MUIA_NestedDisabled, FALSE, msg->ops_AttrList))
        Ruler_CancelDrag(data);
    return DoSuperMethodA(cl, obj, (Msg)msg);
}

/*
 * Return the construction-time orientation or selection serial. Delegate
 * other attribute requests to the superclass.
 */
IPTR Ruler__OM_GET(Class *cl, Object *obj, struct opGet *msg)
{
    const struct Ruler_DATA *data = INST_DATA(cl, obj);
    switch (msg->opg_AttrID)
    {
        case MUIA_Ruler_Horiz:
            *msg->opg_Storage = data->horiz;
            return TRUE;
        case MUIA_Ruler_Changed:
            *msg->opg_Storage = data->changed;
            return TRUE;
    }
    return DoSuperMethodA(cl, obj, (Msg)msg);
}

/*
 * Extend the superclass size request along the selected axis. Use the
 * current font for the compact cross-axis size, unless a native fixed
 * cross-axis size was supplied at construction.
 */
IPTR Ruler__MUIM_AskMinMax(Class *cl, Object *obj, struct MUIP_AskMinMax *msg)
{
    const struct Ruler_DATA *data = INST_DATA(cl, obj);
    IPTR result = DoSuperMethodA(cl, obj, (Msg)msg);
    LONG thickness;
    if (data->horiz)
    {
        thickness = _font(obj)->tf_YSize + 10;
        msg->MinMaxInfo->MinWidth += 8;
        msg->MinMaxInfo->DefWidth += 160;
        msg->MinMaxInfo->MaxWidth = MUI_MAXMAX;
        msg->MinMaxInfo->MinHeight += 8;
        msg->MinMaxInfo->DefHeight += thickness;
        if (data->explicitThickness)
            msg->MinMaxInfo->MaxHeight = MUI_MAXMAX;
        else
            msg->MinMaxInfo->MaxHeight += thickness;
    }
    else
    {
        struct RastPort rp;
        InitRastPort(&rp);
        SetFont(&rp, _font(obj));
        thickness = TextLength(&rp, "-000", 4) + 10;
        if (thickness < 8)
            thickness = 8;
        msg->MinMaxInfo->MinHeight += 8;
        msg->MinMaxInfo->DefHeight += 160;
        msg->MinMaxInfo->MaxHeight = MUI_MAXMAX;
        msg->MinMaxInfo->MinWidth += 8;
        msg->MinMaxInfo->DefWidth += thickness;
        if (data->explicitThickness)
            msg->MinMaxInfo->MaxWidth = MUI_MAXMAX;
        else
            msg->MinMaxInfo->MaxWidth += thickness;
    }
    return result;
}

/*
 * Set up the Area before registering its instance-owned mouse event
 * handler with the containing window. Start with button events only;
 * motion and deactivation are subscribed for the duration of a drag.
 */
IPTR Ruler__MUIM_Setup(Class *cl, Object *obj, struct MUIP_Setup *msg)
{
    struct Ruler_DATA *data = INST_DATA(cl, obj);
    if (!DoSuperMethodA(cl, obj, (Msg)msg))
        return FALSE;
    DoMethod(_win(obj), MUIM_Window_AddEventHandler, (IPTR)&data->ehn);
    data->handlerAdded = TRUE;
    return TRUE;
}

/*
 * Remove the registered handler before superclass cleanup. Clear the
 * visible and drag states so later setup starts without an active drag.
 */
IPTR Ruler__MUIM_Cleanup(Class *cl, Object *obj, struct MUIP_Cleanup *msg)
{
    struct Ruler_DATA *data = INST_DATA(cl, obj);
    data->shown = FALSE;
    if (data->handlerAdded)
        DoMethod(_win(obj), MUIM_Window_RemEventHandler, (IPTR)&data->ehn);
    data->handlerAdded = FALSE;
    Ruler_CancelDrag(data);
    return DoSuperMethodA(cl, obj, (Msg)msg);
}

/*
 * Show the superclass object first, then enable ruler redraw and input.
 */
IPTR Ruler__MUIM_Show(Class *cl, Object *obj, Msg msg)
{
    struct Ruler_DATA *data = INST_DATA(cl, obj);
    if (!DoSuperMethodA(cl, obj, msg))
        return FALSE;
    data->shown = TRUE;
    return TRUE;
}

/*
 * Disable ruler redraw and cancel dragging before hiding the superclass.
 */
IPTR Ruler__MUIM_Hide(Class *cl, Object *obj, Msg msg)
{
    struct Ruler_DATA *data = INST_DATA(cl, obj);
    data->shown = FALSE;
    Ruler_CancelDrag(data);
    return DoSuperMethodA(cl, obj, msg);
}

IPTR Ruler__MUIM_Ruler_SetView(Class *cl, Object *obj, struct MUIP_Ruler_SetView *msg)
{
    struct Ruler_DATA *data = INST_DATA(cl, obj);
    if (!msg->View || !msg->View->Scale || msg->View->Major < 0 || msg->View->Minor < 0)
        return FALSE;
    data->view = *msg->View;
    Ruler_Redraw(obj, data);
    return TRUE;
}

IPTR Ruler__MUIM_Ruler_GetView(Class *cl, Object *obj, struct MUIP_Ruler_GetView *msg)
{
    const struct Ruler_DATA *data = INST_DATA(cl, obj);
    if (!msg->View)
        return FALSE;
    *msg->View = data->view;
    return TRUE;
}

IPTR Ruler__MUIM_Ruler_SetMarkers(Class *cl, Object *obj, struct MUIP_Ruler_SetMarkers *msg)
{
    struct Ruler_DATA *data = INST_DATA(cl, obj);
    QUAD *copy = NULL;
    if (msg->Count > MUIV_Ruler_MaxMarkers || (msg->Count && !msg->Markers))
        return FALSE;
    if (msg->Count)
    {
        copy = AllocVec(msg->Count * sizeof(*copy), MEMF_ANY);
        if (!copy)
            return FALSE;
        CopyMem((APTR)msg->Markers, copy, msg->Count * sizeof(*copy));
    }
    if (data->markers)
        FreeVec(data->markers);
    data->markers = copy;
    data->count = msg->Count;
    Ruler_Redraw(obj, data);
    return TRUE;
}

IPTR Ruler__MUIM_Ruler_PixelToValue(Class *cl, Object *obj, struct MUIP_Ruler_PixelToValue *msg)
{
    const struct Ruler_DATA *data = INST_DATA(cl, obj);
    return msg->Value && Ruler_Value(&data->view, msg->Pixel, msg->Value);
}

IPTR Ruler__MUIM_Ruler_ValueToPixel(Class *cl, Object *obj, struct MUIP_Ruler_ValueToPixel *msg)
{
    const struct Ruler_DATA *data = INST_DATA(cl, obj);
    return msg->Value && msg->Pixel && Ruler_Pixel(&data->view, *msg->Value, msg->Pixel);
}

IPTR Ruler__MUIM_Ruler_GetPosition(Class *cl, Object *obj, struct MUIP_Ruler_GetPosition *msg)
{
    const struct Ruler_DATA *data = INST_DATA(cl, obj);
    if (!msg->Value || !data->selected)
        return FALSE;
    *msg->Value = data->position;
    return TRUE;
}

/* Find the first grid coordinate within this pixel, in axis order. */
static BOOL Ruler_Grid(const struct RulerView *v, QUAD value, QUAD interval, QUAD *tick)
{
    QUAD rem, delta;
    if (!interval)
        return FALSE;
    rem = value % interval;
    if (rem < 0)
        rem += interval;
    delta = v->Reverse ? -rem : (rem ? interval - rem : 0);
    if (delta >= (QUAD)v->Scale || delta <= -(QUAD)v->Scale ||
        (delta > 0 && value > RULER_MAX - delta) ||
        (delta < 0 && value < RULER_MIN - delta))
        return FALSE;
    *tick = value + delta;
    return TRUE;
}

/*
 * Format the integral part of a 48.16 coordinate in decimal, truncating
 * toward zero. The caller supplies a buffer of MUIV_Ruler_LabelSize bytes.
 */
static void Ruler_Integer(QUAD value, char *text)
{
    char digits[24];
    ULONG n = 0;
    UQUAD magnitude;
    value /= MUIV_Ruler_One;
    magnitude = value < 0 ? (UQUAD)(-value) : (UQUAD)value;
    if (value < 0)
        *text++ = '-';
    do
    {
        digits[n++] = '0' + magnitude % 10;
        magnitude /= 10;
    } while (magnitude);
    while (n)
        *text++ = digits[--n];
    *text = '\0';
}

/*
 * Draw one inward tick at an axis offset using the current pen. The
 * caller supplies a visible offset and a depth within the content box.
 */
static void Ruler_Tick(Object *obj, BOOL horiz, LONG p, LONG depth)
{
    struct RastPort *rp = _rp(obj);
    LONG left = _mleft(obj), top = _mtop(obj);
    LONG right = _mright(obj), bottom = _mbottom(obj);
    if (horiz)
    {
        Move(rp, left + p, bottom);
        Draw(rp, left + p, bottom - depth + 1);
    }
    else
    {
        Move(rp, right, top + p);
        Draw(rp, right - depth + 1, top + p);
    }
}

/*
 * Draw the visible grid, labels, passive marks, and cursor using native
 * theme pens. Scan at most one position per visible axis pixel; omit
 * labels that do not fit. Label hooks run synchronously during drawing.
 */
IPTR Ruler__MUIM_Draw(Class *cl, Object *obj, struct MUIP_Draw *msg)
{
    const struct Ruler_DATA *data = INST_DATA(cl, obj);
    struct RastPort *rp;
    LONG w, h, length, thickness, p, nextLabel = 0;
    ULONG i;
    IPTR result = DoSuperMethodA(cl, obj, (Msg)msg);
    if (!(msg->flags & (MADF_DRAWOBJECT | MADF_DRAWUPDATE)) || !_rp(obj))
        return result;
    w = _mwidth(obj);
    h = _mheight(obj);
    if (w <= 0 || h <= 0 || w > 32767 || h > 32767)
        return result;
    if (!(msg->flags & MADF_DRAWOBJECT))
        DoMethod(obj, MUIM_DrawBackground, _mleft(obj), _mtop(obj), w, h,
            _mleft(obj), _mtop(obj), 0);
    rp = _rp(obj);
    length = data->horiz ? w : h;
    thickness = data->horiz ? h : w;
    SetFont(rp, _font(obj));
    SetDrMd(rp, JAM1);
    SetAPen(rp, _pens(obj)[MPEN_TEXT]);
    for (p = 0; p < length; ++p)
    {
        QUAD value, tick;
        BOOL major;
        LONG depth;
        if (!Ruler_Value(&data->view, p, &value))
            break;
        major = Ruler_Grid(&data->view, value, data->view.Major, &tick);
        if (!major && !Ruler_Grid(&data->view, value, data->view.Minor, &tick))
            continue;
        depth = major ? 7 : 3;
        if (depth > thickness)
            depth = thickness;
        Ruler_Tick(obj, data->horiz, p, depth);
        if (major && p >= nextLabel)
        {
            struct RulerLabel label;
            LONG n, tw, fh = _font(obj)->tf_YSize;
            label.Value = tick;
            memset(label.Text, 0, sizeof(label.Text));
            if (data->view.LabelHook)
            {
                if (!CallHookPkt(data->view.LabelHook, obj, &label))
                    continue;
                label.Text[sizeof(label.Text) - 1] = '\0';
            }
            else
                Ruler_Integer(tick, label.Text);
            n = 0;
            while (n < (LONG)sizeof(label.Text) && label.Text[n] != '\0')
                ++n;
            tw = TextLength(rp, label.Text, n);
            if (n && data->horiz && tw <= w - p - 2 && fh <= h - depth)
            {
                Move(rp, _mleft(obj) + p + 2, _mtop(obj) + _font(obj)->tf_Baseline);
                Text(rp, label.Text, n);
                nextLabel = p + tw + 5;
            }
            else if (n && !data->horiz && tw <= w - depth - 2 && fh <= h - p)
            {
                Move(rp, _mleft(obj), _mtop(obj) + p + _font(obj)->tf_Baseline);
                Text(rp, label.Text, n);
                nextLabel = p + fh + 2;
            }
        }
    }
    SetAPen(rp, _pens(obj)[MPEN_SHADOW]);
    for (i = 0; i < data->count; ++i)
        if (Ruler_Pixel(&data->view, data->markers[i], &p) && p >= 0 && p < length)
            Ruler_Tick(obj, data->horiz, p, thickness < 10 ? thickness : 10);
    if (data->view.CursorVisible && Ruler_Pixel(&data->view, data->view.Cursor, &p) &&
        p >= 0 && p < length)
    {
        SetAPen(rp, _pens(obj)[MPEN_FILL]);
        Ruler_Tick(obj, data->horiz, p, thickness);
    }
    return result;
}

/*
 * Handle primary-button presses and drags in application coordinates.
 * Clamp drag offsets to the visible axis and notify through the
 * superclass without modifying the application-owned cursor. End motion
 * delivery on release, loss of the button qualifier or window deactivation.
 * Only consuming primary-button transitions relink the event handler.
 * Passive cancellation preserves subsequent event delivery.
 */
IPTR Ruler__MUIM_HandleEvent(Class *cl, Object *obj, struct MUIP_HandleEvent *msg)
{
    struct Ruler_DATA *data = INST_DATA(cl, obj);
    const struct IntuiMessage *imsg = msg->imsg;
    LONG x, y, w, h, p, length;
    QUAD value;
    BOOL press;
    IPTR disabled = FALSE;
    if (!data->shown || !imsg)
        return 0;
    if (imsg->Class == IDCMP_INACTIVEWINDOW)
    {
        Ruler_CancelDrag(data);
        return 0;
    }
    GetAttr(MUIA_Disabled, obj, &disabled);
    if (disabled)
    {
        Ruler_CancelDrag(data);
        return 0;
    }
    if (imsg->Class == IDCMP_MOUSEBUTTONS && imsg->Code == SELECTUP && data->dragging)
    {
        Ruler_Listen(obj, data, FALSE);
        return MUI_EventHandlerRC_Eat;
    }
    press = imsg->Class == IDCMP_MOUSEBUTTONS && imsg->Code == SELECTDOWN;
    if (!press && (imsg->Class != IDCMP_MOUSEMOVE || !data->dragging))
        return 0;
    if (!press && !(imsg->Qualifier & IEQUALIFIER_LEFTBUTTON))
    {
        Ruler_CancelDrag(data);
        return 0;
    }
    x = imsg->MouseX - _mleft(obj);
    y = imsg->MouseY - _mtop(obj);
    w = _mwidth(obj);
    h = _mheight(obj);
    if (w <= 0 || h <= 0 || (press && (x < 0 || x >= w || y < 0 || y >= h)))
        return 0;
    if (press)
        Ruler_Listen(obj, data, TRUE);
    p = data->horiz ? x : y;
    length = data->horiz ? w : h;
    if (p < 0) p = 0;
    if (p >= length) p = length - 1;
    if (Ruler_Value(&data->view, p, &value) && (press || !data->selected || value != data->position))
    {
        data->position = value;
        data->selected = TRUE;
        ++data->changed;
        /* Notify through the superclass without accepting external writes. */
        struct TagItem tags[] = {
            { MUIA_Ruler_Changed, data->changed }, { TAG_DONE, 0 }
        };
        DoSuperMethod(cl, obj, OM_SET, (IPTR)tags, NULL);
    }
    return MUI_EventHandlerRC_Eat;
}
