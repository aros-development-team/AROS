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
*       A marker and a separate mouse selection use normalized positions.
*       Use independent objects for independent signal channels.
*       No file, device, timer, frequency analysis, or player is involved.
*
*   NOTES
*       Call methods from the owning Application task. The signal is
*       reduced to a bounded envelope synchronously; do not change the
*       source array during that call. Resolution above 4096 bins is
*       not retained. Replacing the signal does not move the marker.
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
*       The application-controlled marker position is unchanged.
*
*/
/****** Waveform.mcc/MUIA_Waveform_Position ********************************
*
*   NAME
*       MUIA_Waveform_Position -- [ISG], ULONG
*
*   FUNCTION
*       Set or read an application-owned display marker. Values 0 through
*       65535 map from the left to the right edge. Other values suppress
*       the marker. Default MUIV_Waveform_Position_None. No marker is
*       drawn without signal data. No time units are implied.
*
*/
/****** Waveform.mcc/MUIA_Waveform_Selected ********************************
*
*   NAME
*       MUIA_Waveform_Selected -- [.SG], ULONG
*
*   FUNCTION
*       Read or set the last requested normalized position. A primary mouse
*       button press inside the visible, enabled signal updates this value
*       through ordinary MUI notification. The default is
*       MUIV_Waveform_Position_None. The class
*       never changes Position in response to a selection. The application
*       decides whether to seek, change the marker, or ignore the request.
*
*/

/* Request a full redraw only while the object has a visible Area. */
static void Waveform_Redraw(Object *obj, struct Waveform_DATA *data)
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
        }
    }
    if (redraw)
        Waveform_Redraw(obj, data);
    return handled + DoSuperMethodA(cl, obj, (Msg)msg);
}

/* Read the class-owned attributes; delegate all inherited attributes. */
IPTR Waveform__OM_GET(Class *cl, Object *obj, struct opGet *msg)
{
    struct Waveform_DATA *data = INST_DATA(cl, obj);
    switch (msg->opg_AttrID)
    {
        case MUIA_Waveform_Position:
            *msg->opg_Storage = data->position;
            return TRUE;
        case MUIA_Waveform_Selected:
            *msg->opg_Storage = data->selected;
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
    if (data->bins)
        FreeVec(data->bins);
    data->bins = bins;
    data->count = n;
    Waveform_Redraw(obj, data);
    return TRUE;
}

/* Draw a bounded column envelope, preserving extrema when bins are merged.
 * Follow the native Area background and RastPort contract. */
IPTR Waveform__MUIM_Draw(Class *cl, Object *obj, struct MUIP_Draw *msg)
{
    struct Waveform_DATA *data = INST_DATA(cl, obj);
    struct RastPort *rp;
    LONG left, top, w, h;
    ULONG x;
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
    SetAPen(rp, _pens(obj)[MPEN_SHADOW]);
    Move(rp, left, Waveform_Y(0, top, h));
    Draw(rp, left + w - 1, Waveform_Y(0, top, h));
    SetAPen(rp, _pens(obj)[MPEN_TEXT]);
    for (x = 0; data->count && x < (ULONG)w; ++x)
    {
        ULONG first = x * data->count / (ULONG)w;
        ULONG end = (x + 1) * data->count / (ULONG)w;
        ULONG i;
        WORD lo = data->bins[first].min;
        WORD hi = data->bins[first].max;
        for (i = first + 1; i < end; ++i)
        {
            if (data->bins[i].min < lo) lo = data->bins[i].min;
            if (data->bins[i].max > hi) hi = data->bins[i].max;
        }
        if (Waveform_Y(hi, top, h) == Waveform_Y(lo, top, h))
            WritePixel(rp, left + (LONG)x, Waveform_Y(hi, top, h));
        else
        {
            Move(rp, left + (LONG)x, Waveform_Y(hi, top, h));
            Draw(rp, left + (LONG)x, Waveform_Y(lo, top, h));
        }
    }
    if (data->count && data->position <= MUIV_Waveform_Position_Max)
    {
        LONG marker = left + (LONG)(data->position * (ULONG)(w - 1)
            / MUIV_Waveform_Position_Max);
        SetAPen(rp, _pens(obj)[MPEN_FILL]);
        Move(rp, marker, top);
        Draw(rp, marker, top + h - 1);
    }
    return 0;
}

/* Report primary-button selection independently of the display marker.
 * No object data is accessed after dispatching the notification. */
IPTR Waveform__MUIM_HandleEvent(Class *cl, Object *obj,
    struct MUIP_HandleEvent *msg)
{
    struct Waveform_DATA *data = INST_DATA(cl, obj);
    struct IntuiMessage *imsg = msg->imsg;
    IPTR disabled = FALSE;
    LONG x, y, w, h;
    ULONG selected;
    if (!data->shown || !data->count || !imsg ||
        imsg->Class != IDCMP_MOUSEBUTTONS || imsg->Code != SELECTDOWN)
        return DoSuperMethodA(cl, obj, (Msg)msg);
    GetAttr(MUIA_Disabled, obj, &disabled);
    x = imsg->MouseX - _mleft(obj);
    y = imsg->MouseY - _mtop(obj);
    w = _mwidth(obj);
    h = _mheight(obj);
    if (disabled || w <= 0 || w > 32768 || h <= 0 || h > 32768 ||
        x < 0 || x >= w || y < 0 || y >= h)
        return DoSuperMethodA(cl, obj, (Msg)msg);
    selected = w == 1 ? 0 : (ULONG)x * MUIV_Waveform_Position_Max
        / (ULONG)(w - 1);
    set(obj, MUIA_Waveform_Selected, selected);
    return MUI_EventHandlerRC_Eat;
}
