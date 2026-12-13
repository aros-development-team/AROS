/*
 * Waveform display adapted from the column-rendering approach in
 * MCC_AudioPlayer/src/AudioPlayer.c (blob cba72291063e55b2f8190dda03cad0665fc886b6).
 * Copyright (c) 2026 Cameron Armstrong
 *
 * Permission is hereby granted, free of charge, to any person obtaining a copy
 * of this software and associated documentation files (the "Software"), to deal
 * in the Software without restriction, including without limitation the rights
 * to use, copy, modify, merge, publish, distribute, sublicense, and/or sell
 * copies of the Software, and to permit persons to whom the Software is
 * furnished to do so, subject to the following conditions:
 *
 * The above copyright notice and this permission notice shall be included in all
 * copies or substantial portions of the Software.
 *
 * THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR
 * IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY,
 * FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT. IN NO EVENT SHALL THE
 * AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER
 * LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING FROM,
 * OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER DEALINGS IN THE
 * SOFTWARE.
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
#include "waveform.h"
#include "waveform_private.h"

/****** Waveform.mcc/MUIC_Waveform ****************************************
*
*   NAME
*       MUIC_Waveform
*
*   SUPERCLASS
*       Area.mui
*
*   DESCRIPTION
*       Display one signed 16-bit signal as a minimum/maximum envelope.
*       The class retains at most 4096 bins, not the caller's samples.
*       Supply samples or an existing envelope. The optional viewport
*       selects bins; positions and range endpoints remain normalized to
*       the entire stored signal. Range selection is opt-in.
*       Use independent objects for independent signal channels.
*       No file, device, timer, frequency analysis, or player is involved.
*
*   NOTES
*       Call methods from the owning Application task. The signal is
*       reduced to a bounded envelope synchronously; do not change the
*       source array during that call. Resolution above 4096 bins is
*       not retained. Replacing the signal preserves the requested
*       viewport, marker, and selection, and ends any active drag.
*
*/
/****** Waveform.mcc/MUIM_Waveform_SetSamples ******************************
*
*   NAME
*       MUIM_Waveform_SetSamples -- Replace the displayed signal.
*
*   SYNOPSIS
*       BOOL ok = DoMethod(obj, MUIM_Waveform_SetSamples, samples, count);
*
*   FUNCTION
*       Replace the displayed signal. Every sample contributes to a bin.
*
*   INPUTS
*       Samples - Pointer to count readable native WORD values.
*       Count   - Number of samples, at most 2147483647.
*                 Zero clears the display; Samples may then be NULL.
*
*   RESULT
*       TRUE on success. FALSE for invalid arguments or allocation failure.
*       On failure the previous signal is preserved. No pointer is retained.
*       The requested viewport, marker, and selection are unchanged.
*       A successful replacement ends any active drag.
*
*/
/****** Waveform.mcc/MUIA_Waveform_Position ********************************
*
*   NAME
*       MUIA_Waveform_Position -- [ISG], ULONG
*
*   FUNCTION
*       Set or read an application-owned display marker. Values 0 through
*       65535 map from the left to the right edge of the entire signal.
*       Other values suppress the marker. Default
*       MUIV_Waveform_Position_None. A marker outside the visible viewport
*       or without signal data is not drawn. No time units are implied.
*
*/
/****** Waveform.mcc/MUIA_Waveform_Selected ********************************
*
*   NAME
*       MUIA_Waveform_Selected -- [.SG], ULONG
*
*   FUNCTION
*       Read or set the last requested position in the entire signal.
*       A primary mouse button press inside the visible, enabled signal
*       updates this value through ordinary MUI notification. The default
*       is MUIV_Waveform_Position_None. A range drag does not change it
*       after the initial press. The class never changes Position in
*       response to a selection. The application decides whether to seek,
*       change the marker, or ignore the request.
*
*/

/****** Waveform.mcc/MUIM_Waveform_SetEnvelope *****************************
*
*   NAME
*       MUIM_Waveform_SetEnvelope -- Replace the stored envelope.
*
*   SYNOPSIS
*       BOOL ok = DoMethod(obj, MUIM_Waveform_SetEnvelope, bins, count);
*
*   FUNCTION
*       Copy a precomputed envelope without decoding or reducing samples.
*       Each bin represents a contiguous, equally sized interval of the
*       caller's signal. Supply bins in signal order. The caller defines
*       the sampling interval and manages any higher-resolution cache.
*
*   INPUTS
*       Bins  - Pointer to Count readable struct Waveform_Bin values.
*               Each min and max is a native signed WORD; min <= max.
*               The array must remain valid and unchanged during the call.
*       Count - Number of bins, up to MUIV_Waveform_Envelope_MaxBins.
*               Zero clears the envelope; Bins may then be NULL.
*
*   RESULT
*       TRUE if replaced or cleared. FALSE for an invalid count, NULL
*       pointer with nonzero count, inverted bin, or allocation failure.
*       On failure the previous envelope and state are preserved. No
*       pointer is retained. On success the requested viewport, marker,
*       and selection are preserved, and any active drag ends.
*
*   NOTES
*       Call from the owning Application task.
*
*   SEE ALSO
*       MUIM_Waveform_SetSamples, MUIA_Waveform_Origin, MUIA_Waveform_Scale
*
*/
/****** Waveform.mcc/MUIA_Waveform_Origin **********************************
*
*   NAME
*       MUIA_Waveform_Origin -- [ISG], ULONG
*
*   FUNCTION
*       Set or read the requested first visible bin, zero-based. Default
*       zero. An origin at or beyond the stored bin count displays no
*       signal and accepts no pointer selection. The requested value is
*       preserved when the envelope changes. Changing it ends an active
*       range drag. Position and selection endpoints are not changed.
*
*   SEE ALSO
*       MUIA_Waveform_Scale
*
*/
/****** Waveform.mcc/MUIA_Waveform_Scale ***********************************
*
*   NAME
*       MUIA_Waveform_Scale -- [ISG], ULONG
*
*   FUNCTION
*       Set or read the requested number of visible bins from Origin.
*       Zero (the default) displays all remaining bins. Larger requests
*       are clipped to the available bins without changing the attribute.
*       The class scales this interval to the drawing width. No time or
*       amplitude scaling is implied. Changing Scale ends an active range
*       drag. Replacing the envelope preserves the requested value.
*
*   NOTES
*       With N stored bins, a visible interval [Origin, Origin + count]
*       maps to floor(Origin * 65535 / N) through
*       floor((Origin + count) * 65535 / N), inclusive. A one-pixel
*       viewport reports its left endpoint. Positions outside this
*       interval are clipped for range rendering, not for attribute reads.
*
*   SEE ALSO
*       MUIA_Waveform_Origin, MUIA_Waveform_Position
*
*/
/****** Waveform.mcc/MUIA_Waveform_SelStart ********************************
*
*   NAME
*       MUIA_Waveform_SelStart -- [ISG], ULONG
*
*   FUNCTION
*       Set or read one endpoint of the highlighted range in normalized
*       full-signal units (0..65535). Default Position_None. If either
*       endpoint is outside the valid range, no selection is drawn.
*       Application-set endpoints need not be ordered; drawing uses their
*       minimum and maximum, clipped to the visible viewport. A pointer
*       drag in RangeSelect mode stores the ordered lower and upper values.
*       Range highlighting does not change Position or Selected.
*
*   SEE ALSO
*       MUIA_Waveform_SelEnd, MUIA_Waveform_RangeSelect
*
*/
/****** Waveform.mcc/MUIA_Waveform_SelEnd **********************************
*
*   NAME
*       MUIA_Waveform_SelEnd -- [ISG], ULONG
*
*   FUNCTION
*       Set or read the other endpoint of the highlighted range in
*       normalized full-signal units (0..65535). Default Position_None.
*       The same visibility and ordering rules as SelStart apply. Set both
*       endpoints in one SetAttrs call to update the range together.
*
*   SEE ALSO
*       MUIA_Waveform_SelStart, MUIA_Waveform_RangeSelect
*
*/
/****** Waveform.mcc/MUIA_Waveform_RangeSelect *****************************
*
*   NAME
*       MUIA_Waveform_RangeSelect -- [ISG], BOOL
*
*   FUNCTION
*       Enable primary-button range selection. Default FALSE preserves
*       the point-selection behavior. A press inside the signal sets
*       Selected and initializes both range endpoints. Motion with the
*       button held updates the ordered endpoints; release finalizes the
*       range. Horizontal motion beyond the drawing area is clamped to
*       the visible interval. Ordinary MUI notifications report the
*       endpoint changes. Position is never changed automatically.
*
*   NOTES
*       Disabling range selection or the object, hiding the object,
*       changing the viewport or signal, losing window activation, or
*       losing the button ends the drag without clearing the last range.
*       The class requests motion and deactivation only during a range drag.
*       The application can display a range even when drag selection is
*       disabled. No scrolling, time conversion, or playback is involved.
*
*   SEE ALSO
*       MUIA_Waveform_SelStart, MUIA_Waveform_SelEnd, MUIA_Waveform_Selected
*
*/

/* Request a full redraw only while the object has a visible Area. */
static void Waveform_Redraw(Object *obj, const struct Waveform_DATA *data)
{
    if (data->shown)
        MUI_Redraw(obj, MADF_DRAWOBJECT);
}

/* Map a signed sample to a bounded screen coordinate, with positive up. */
static LONG Waveform_Y(WORD sample, LONG top, ULONG height)
{
    return top + (LONG)(((ULONG)(32767L - sample) * (height - 1))
        / 65535UL);
}

/* Cancel without relinking a node that Window may be traversing. Zune's
 * GetDefaultEvents includes all three IDCMP bits, so clearing the class's
 * delivery mask does not change the native window's subscription. */
static void Waveform_CancelDrag(struct Waveform_DATA *data)
{
    data->dragging = FALSE;
    data->ehn.ehn_Events = IDCMP_MOUSEBUTTONS;
}

/* Change registration only on a consumed button event. No caller may
 * continue Window's event-list traversal after this operation. */
static void Waveform_Listen(Object *obj, struct Waveform_DATA *data, BOOL drag)
{
    DoMethod(_win(obj), MUIM_Window_RemEventHandler, (IPTR)&data->ehn);
    Waveform_CancelDrag(data);
    if (drag)
    {
        data->dragging = TRUE;
        data->ehn.ehn_Events |= IDCMP_MOUSEMOVE | IDCMP_INACTIVEWINDOW;
    }
    DoMethod(_win(obj), MUIM_Window_AddEventHandler, (IPTR)&data->ehn);
}

/* Transfer ownership of a completed envelope, preserving the public state. */
static void Waveform_ReplaceEnvelope(Object *obj, struct Waveform_DATA *data,
    struct Waveform_Bin *bins, ULONG count)
{
    if (data->bins)
        FreeVec(data->bins);
    data->bins = bins;
    data->count = count;
    Waveform_CancelDrag(data);
    Waveform_Redraw(obj, data);
}

/* Resolve the requested viewport without adding an out-of-range count.
 * The stored count is at most 4096, so both normalization products fit ULONG.
 * An empty or entirely out-of-range view has no coordinates. */
static BOOL Waveform_GetView(const struct Waveform_DATA *data,
    struct Waveform_View *view)
{
    if (data->origin >= data->count)
        return FALSE;
    view->first = data->origin;
    view->count = data->count - data->origin;
    if (data->scale && data->scale < view->count)
        view->count = data->scale;
    view->low = view->first * MUIV_Waveform_Position_Max / data->count;
    view->high = (view->first + view->count) * MUIV_Waveform_Position_Max
        / data->count;
    return TRUE;
}

/* Map a position already clipped to a nonempty view to a local column.
 * Width is in 1..32768 and the normalized interval has nonzero length. */
static LONG Waveform_X(const struct Waveform_View *view, ULONG position,
    ULONG width)
{
    return (LONG)((position - view->low) * (width - 1)
        / (view->high - view->low));
}

/* Map a clipped local column back to the full-signal normalized interval. */
static ULONG Waveform_PositionAt(const struct Waveform_View *view, ULONG x,
    ULONG width)
{
    if (width == 1)
        return view->low;
    return view->low + x * (view->high - view->low) / (width - 1);
}

/* Initialize private storage after the superclass has created the object. */
IPTR Waveform__OM_NEW(Class *cl, Object *obj, struct opSet *msg)
{
    struct Waveform_DATA *data;
    obj = (Object *)DoSuperMethodA(cl, obj, (Msg)msg);
    if (!obj)
        return 0;
    data = INST_DATA(cl, obj);
    data->bins = NULL;
    data->count = 0;
    data->shown = FALSE;
    data->position = (ULONG)GetTagData(MUIA_Waveform_Position,
        MUIV_Waveform_Position_None, msg->ops_AttrList);
    data->selected = MUIV_Waveform_Position_None;
    data->origin = (ULONG)GetTagData(MUIA_Waveform_Origin, 0,
        msg->ops_AttrList);
    data->scale = (ULONG)GetTagData(MUIA_Waveform_Scale, 0,
        msg->ops_AttrList);
    data->sel_start = (ULONG)GetTagData(MUIA_Waveform_SelStart,
        MUIV_Waveform_Position_None, msg->ops_AttrList);
    data->sel_end = (ULONG)GetTagData(MUIA_Waveform_SelEnd,
        MUIV_Waveform_Position_None, msg->ops_AttrList);
    data->range_select = GetTagData(MUIA_Waveform_RangeSelect, FALSE,
        msg->ops_AttrList) != 0;
    data->dragging = FALSE;
    data->drag_anchor = 0;
    data->ehn.ehn_Events = IDCMP_MOUSEBUTTONS;
    data->ehn.ehn_Priority = 0;
    data->ehn.ehn_Flags = 0;
    data->ehn.ehn_Object = obj;
    data->ehn.ehn_Class = cl;
    return (IPTR)obj;
}

/* Release the owned envelope. MUI performs Cleanup before disposal. */
IPTR Waveform__OM_DISPOSE(Class *cl, Object *obj, Msg msg)
{
    struct Waveform_DATA *data = INST_DATA(cl, obj);
    if (data->bins)
        FreeVec(data->bins);
    return DoSuperMethodA(cl, obj, msg);
}

/* Store public values before forwarding the ordinary notification tags. */
IPTR Waveform__OM_SET(Class *cl, Object *obj, struct opSet *msg)
{
    struct Waveform_DATA *data = INST_DATA(cl, obj);
    struct TagItem *tags = msg->ops_AttrList;
    struct TagItem *tag;
    BOOL redraw = FALSE;
    IPTR handled = 0;
    while ((tag = NextTagItem(&tags)))
    {
        switch (tag->ti_Tag)
        {
            case MUIA_Waveform_Position:
                ++handled;
                if (data->position != (ULONG)tag->ti_Data)
                {
                    data->position = (ULONG)tag->ti_Data;
                    redraw = TRUE;
                }
                break;
            case MUIA_Waveform_Selected:
                ++handled;
                data->selected = (ULONG)tag->ti_Data;
                break;
            case MUIA_Waveform_Origin:
                ++handled;
                if (data->origin != (ULONG)tag->ti_Data)
                {
                    data->origin = (ULONG)tag->ti_Data;
                    Waveform_CancelDrag(data);
                    redraw = TRUE;
                }
                break;
            case MUIA_Waveform_Scale:
                ++handled;
                if (data->scale != (ULONG)tag->ti_Data)
                {
                    data->scale = (ULONG)tag->ti_Data;
                    Waveform_CancelDrag(data);
                    redraw = TRUE;
                }
                break;
            case MUIA_Waveform_SelStart:
                ++handled;
                if (data->sel_start != (ULONG)tag->ti_Data)
                {
                    data->sel_start = (ULONG)tag->ti_Data;
                    redraw = TRUE;
                }
                break;
            case MUIA_Waveform_SelEnd:
                ++handled;
                if (data->sel_end != (ULONG)tag->ti_Data)
                {
                    data->sel_end = (ULONG)tag->ti_Data;
                    redraw = TRUE;
                }
                break;
            case MUIA_Waveform_RangeSelect:
                ++handled;
                data->range_select = tag->ti_Data != 0;
                if (!data->range_select)
                    Waveform_CancelDrag(data);
                break;
            case MUIA_Disabled:
            case MUIA_NestedDisabled:
                if (tag->ti_Data)
                    Waveform_CancelDrag(data);
                break;
        }
    }
    if (redraw)
        Waveform_Redraw(obj, data);
    return handled + DoSuperMethodA(cl, obj, (Msg)msg);
}

/* Read the class-owned attributes; delegate all inherited attributes. */
IPTR Waveform__OM_GET(Class *cl, Object *obj, struct opGet *msg)
{
    const struct Waveform_DATA *data = INST_DATA(cl, obj);
    switch (msg->opg_AttrID)
    {
        case MUIA_Waveform_Position:
            *msg->opg_Storage = data->position;
            return TRUE;
        case MUIA_Waveform_Selected:
            *msg->opg_Storage = data->selected;
            return TRUE;
        case MUIA_Waveform_Origin:
            *msg->opg_Storage = data->origin;
            return TRUE;
        case MUIA_Waveform_Scale:
            *msg->opg_Storage = data->scale;
            return TRUE;
        case MUIA_Waveform_SelStart:
            *msg->opg_Storage = data->sel_start;
            return TRUE;
        case MUIA_Waveform_SelEnd:
            *msg->opg_Storage = data->sel_end;
            return TRUE;
        case MUIA_Waveform_RangeSelect:
            *msg->opg_Storage = data->range_select;
            return TRUE;
    }
    return DoSuperMethodA(cl, obj, (Msg)msg);
}

/* Reserve a small minimum and expandable default drawing area. */
IPTR Waveform__MUIM_AskMinMax(Class *cl, Object *obj,
    struct MUIP_AskMinMax *msg)
{
    DoSuperMethodA(cl, obj, (Msg)msg);
    msg->MinMaxInfo->MinWidth += 8;
    msg->MinMaxInfo->MinHeight += 8;
    msg->MinMaxInfo->DefWidth += 160;
    msg->MinMaxInfo->DefHeight += 48;
    msg->MinMaxInfo->MaxWidth = MUI_MAXMAX;
    msg->MinMaxInfo->MaxHeight = MUI_MAXMAX;
    return TRUE;
}

/* Register the native Window event handler after successful Setup. */
IPTR Waveform__MUIM_Setup(Class *cl, Object *obj, struct MUIP_Setup *msg)
{
    struct Waveform_DATA *data = INST_DATA(cl, obj);
    if (!DoSuperMethodA(cl, obj, (Msg)msg))
        return FALSE;
    DoMethod(_win(obj), MUIM_Window_AddEventHandler, (IPTR)&data->ehn);
    return TRUE;
}

/* Remove the event handler before the superclass releases render state. */
IPTR Waveform__MUIM_Cleanup(Class *cl, Object *obj,
    struct MUIP_Cleanup *msg)
{
    struct Waveform_DATA *data = INST_DATA(cl, obj);
    data->shown = FALSE;
    Waveform_CancelDrag(data);
    DoMethod(_win(obj), MUIM_Window_RemEventHandler, (IPTR)&data->ehn);
    return DoSuperMethodA(cl, obj, (Msg)msg);
}

/* Enable interaction and redraw after successful superclass Show. */
IPTR Waveform__MUIM_Show(Class *cl, Object *obj, Msg msg)
{
    struct Waveform_DATA *data = INST_DATA(cl, obj);
    if (!DoSuperMethodA(cl, obj, msg))
        return FALSE;
    data->shown = TRUE;
    return TRUE;
}

/* Disable interaction before the superclass hides the object. */
IPTR Waveform__MUIM_Hide(Class *cl, Object *obj, Msg msg)
{
    struct Waveform_DATA *data = INST_DATA(cl, obj);
    data->shown = FALSE;
    Waveform_CancelDrag(data);
    return DoSuperMethodA(cl, obj, msg);
}

/* Partition all input into contiguous bins. Distribute the remainder
 * without overflowing a sample-index multiplication on pc-i386. */
IPTR Waveform__MUIM_Waveform_SetSamples(Class *cl, Object *obj,
    struct MUIP_Waveform_SetSamples *msg)
{
    struct Waveform_DATA *data = INST_DATA(cl, obj);
    struct Waveform_Bin *bins = NULL;
    ULONG count = msg->Count;
    ULONG n = count < WAVEFORM_MAX_BINS ? count : WAVEFORM_MAX_BINS;
    if (count > 0x7fffffffUL || (count && !msg->Samples))
        return FALSE;
    if (n)
    {
        ULONG i, offset = 0, error = 0;
        ULONG base = count / n;
        ULONG remainder = count % n;
        bins = AllocVec(n * sizeof(*bins), MEMF_ANY);
        if (!bins)
            return FALSE;
        for (i = 0; i < n; ++i)
        {
            ULONG span = base;
            ULONG j;
            WORD lo, hi;
            error += remainder;
            if (error >= n)
            {
                ++span;
                error -= n;
            }
            lo = hi = msg->Samples[offset];
            for (j = 1; j < span; ++j)
            {
                WORD value = msg->Samples[offset + j];
                if (value < lo) lo = value;
                if (value > hi) hi = value;
            }
            bins[i].min = lo;
            bins[i].max = hi;
            offset += span;
        }
    }
    Waveform_ReplaceEnvelope(obj, data, bins, n);
    return TRUE;
}

/* Copy a bounded, valid envelope before releasing the previous one. */
IPTR Waveform__MUIM_Waveform_SetEnvelope(Class *cl, Object *obj,
    struct MUIP_Waveform_SetEnvelope *msg)
{
    struct Waveform_DATA *data = INST_DATA(cl, obj);
    struct Waveform_Bin *bins = NULL;
    ULONG count = msg->Count;
    if (count > WAVEFORM_MAX_BINS || (count && !msg->Bins))
        return FALSE;
    if (count)
    {
        ULONG i;
        for (i = 0; i < count; ++i)
        {
            if (msg->Bins[i].min > msg->Bins[i].max)
                return FALSE;
        }
        bins = AllocVec(count * sizeof(*bins), MEMF_ANY);
        if (!bins)
            return FALSE;
        for (i = 0; i < count; ++i)
            bins[i] = msg->Bins[i];
    }
    Waveform_ReplaceEnvelope(obj, data, bins, count);
    return TRUE;
}

/* Draw the visible envelope and intersect the optional range with it.
 * Preserve extrema when bins are merged; use the native Area background. */
IPTR Waveform__MUIM_Draw(Class *cl, Object *obj, struct MUIP_Draw *msg)
{
    const struct Waveform_DATA *data = INST_DATA(cl, obj);
    struct Waveform_View view;
    struct RastPort *rp;
    LONG left, top, w, h;
    BOOL visible, highlight = FALSE;
    ULONG range_start = 0, range_end = 0;
    DoSuperMethodA(cl, obj, (Msg)msg);
    if (!(msg->flags & (MADF_DRAWOBJECT | MADF_DRAWUPDATE)) || !_rp(obj))
        return 0;
    left = _mleft(obj);
    top = _mtop(obj);
    w = _mwidth(obj);
    h = _mheight(obj);
    if (w <= 0 || h <= 0 || w > 32768 || h > 32768)
        return 0;
    if (!(msg->flags & MADF_DRAWOBJECT))
        DoMethod(obj, MUIM_DrawBackground, left, top, w, h, left, top, 0);
    rp = _rp(obj);
    SetDrMd(rp, JAM1);
    visible = Waveform_GetView(data, &view);
    if (visible && data->sel_start <= MUIV_Waveform_Position_Max &&
        data->sel_end <= MUIV_Waveform_Position_Max)
    {
        range_start = data->sel_start < data->sel_end
            ? data->sel_start : data->sel_end;
        range_end = data->sel_start > data->sel_end
            ? data->sel_start : data->sel_end;
        if (range_start <= view.high && range_end >= view.low)
        {
            if (range_start < view.low)
                range_start = view.low;
            if (range_end > view.high)
                range_end = view.high;
            highlight = TRUE;
            SetAPen(rp, _pens(obj)[MPEN_FILL]);
            RectFill(rp, left + Waveform_X(&view, range_start, w), top,
                left + Waveform_X(&view, range_end, w), top + h - 1);
        }
    }
    SetAPen(rp, _pens(obj)[MPEN_SHADOW]);
    Move(rp, left, Waveform_Y(0, top, h));
    Draw(rp, left + w - 1, Waveform_Y(0, top, h));
    SetAPen(rp, _pens(obj)[MPEN_TEXT]);
    if (visible)
    {
        ULONG x;
        for (x = 0; x < (ULONG)w; ++x)
        {
            ULONG first = view.first + x * view.count / (ULONG)w;
            ULONG end = view.first + (x + 1) * view.count / (ULONG)w;
            ULONG i;
            WORD lo = data->bins[first].min;
            WORD hi = data->bins[first].max;
            LONG yhi, ylo;
            for (i = first + 1; i < end; ++i)
            {
                if (data->bins[i].min < lo) lo = data->bins[i].min;
                if (data->bins[i].max > hi) hi = data->bins[i].max;
            }
            yhi = Waveform_Y(hi, top, h);
            ylo = Waveform_Y(lo, top, h);
            if (yhi == ylo)
                WritePixel(rp, left + (LONG)x, yhi);
            else
            {
                Move(rp, left + (LONG)x, yhi);
                Draw(rp, left + (LONG)x, ylo);
            }
        }
        if (data->position >= view.low && data->position <= view.high)
        {
            LONG marker = left + Waveform_X(&view, data->position, w);
            SetAPen(rp, _pens(obj)[highlight && data->position >= range_start
                && data->position <= range_end ? MPEN_SHINE : MPEN_FILL]);
            Move(rp, marker, top);
            Draw(rp, marker, top + h - 1);
        }
    }
    return 0;
}

/* Handle point selection and optional range drags. Relink only on consumed
 * button events; cancellation on other paths changes only the delivery mask.
 * End a drag before release notifications. Do not access instance data after
 * dispatching an application notification. */
IPTR Waveform__MUIM_HandleEvent(Class *cl, Object *obj,
    struct MUIP_HandleEvent *msg)
{
    struct Waveform_DATA *data = INST_DATA(cl, obj);
    const struct IntuiMessage *imsg = msg->imsg;
    struct Waveform_View view;
    IPTR disabled = FALSE;
    LONG x, y, w, h;
    ULONG selected;
    BOOL press, release;
    if (imsg && imsg->Class == IDCMP_INACTIVEWINDOW)
    {
        Waveform_CancelDrag(data);
        return 0;
    }
    if (imsg && imsg->Class == IDCMP_MOUSEMOVE)
    {
        if (!data->dragging)
            return 0;
        if (!(imsg->Qualifier & IEQUALIFIER_LEFTBUTTON))
        {
            Waveform_CancelDrag(data);
            return 0;
        }
    }
    if (!data->shown || !imsg)
        return DoSuperMethodA(cl, obj, (Msg)msg);
    press = imsg->Class == IDCMP_MOUSEBUTTONS && imsg->Code == SELECTDOWN;
    release = imsg->Class == IDCMP_MOUSEBUTTONS && imsg->Code == SELECTUP;
    if (press)
        Waveform_CancelDrag(data);
    else if (!data->dragging)
        return DoSuperMethodA(cl, obj, (Msg)msg);
    else if (!release && imsg->Class != IDCMP_MOUSEMOVE)
    {
        Waveform_CancelDrag(data);
        return DoSuperMethodA(cl, obj, (Msg)msg);
    }
    GetAttr(MUIA_Disabled, obj, &disabled);
    x = imsg->MouseX - _mleft(obj);
    y = imsg->MouseY - _mtop(obj);
    w = _mwidth(obj);
    h = _mheight(obj);
    if (disabled || w <= 0 || w > 32768 || h <= 0 || h > 32768 ||
        !Waveform_GetView(data, &view))
    {
        Waveform_CancelDrag(data);
        if (imsg->Class == IDCMP_MOUSEMOVE)
            return 0;
        return DoSuperMethodA(cl, obj, (Msg)msg);
    }
    if (press && (x < 0 || x >= w || y < 0 || y >= h))
        return DoSuperMethodA(cl, obj, (Msg)msg);
    if (x < 0)
        x = 0;
    if (x >= w)
        x = w - 1;
    selected = Waveform_PositionAt(&view, x, w);
    if (press)
    {
        if (data->range_select)
        {
            data->drag_anchor = selected;
            Waveform_Listen(obj, data, TRUE);
            SetAttrs(obj, MUIA_Waveform_SelStart, (IPTR)selected,
                MUIA_Waveform_SelEnd, (IPTR)selected,
                MUIA_Waveform_Selected, (IPTR)selected, TAG_DONE);
        }
        else
            set(obj, MUIA_Waveform_Selected, selected);
    }
    else
    {
        ULONG start = selected < data->drag_anchor
            ? selected : data->drag_anchor;
        ULONG end = selected > data->drag_anchor
            ? selected : data->drag_anchor;
        if (release)
            Waveform_Listen(obj, data, FALSE);
        if (start != data->sel_start || end != data->sel_end)
            SetAttrs(obj, MUIA_Waveform_SelStart, (IPTR)start,
                MUIA_Waveform_SelEnd, (IPTR)end, TAG_DONE);
    }
    return MUI_EventHandlerRC_Eat;
}
