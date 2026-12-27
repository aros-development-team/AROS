/*
    Copyright (C) 2026, Andy Rexx. All rights reserved.
*/

#define MUIMASTER_YES_INLINE_STDARG

#include <graphics/text.h>
#include <graphics/rastport.h>
#include <intuition/intuition.h>

#include <proto/alib.h>
#include <proto/graphics.h>
#include <proto/intuition.h>
#include <proto/muimaster.h>
#include <proto/utility.h>

#include <stdio.h>
#include <string.h>

#include "duration.h"
#include "duration_private.h"

/****** Duration.mcc/MUIC_Duration ***************************************
*
*   NAME
*       MUIC_Duration
*
*   SUPERCLASS
*       Area.mui
*
*   DESCRIPTION
*       Display a duration in seconds as HH:MM:SS, or D HH:MM:SS when
*       the duration is at least one day. The day field has no leading
*       zeroes. The hour field is the number of hours within a day.
*
*   NOTES
*       This class does not measure time or provide numeric input. Use
*       MUIA_Numeric_Value to supply the duration, and ordinary Zune
*       notifications to observe changes. The accepted range is fixed at
*       0 through 2147483647 seconds. Negative LONG values become zero.
*       Only the Numeric interfaces documented for this class are supported;
*       Duration is not a subclass of Numeric.mui.
*
*       Layout reserves enough space for the full supported range using the
*       current font. The object can expand horizontally, retains its
*       single-line height and centers the text within the inner area.
*
*   SEE ALSO
*       MUIA_Numeric_Value, MUIM_Numeric_Stringify
*
*/

/****** Duration.mcc/MUIA_Numeric_Value ***********************************
*
*   NAME
*       MUIA_Numeric_Value -- [ISG], LONG
*
*   FUNCTION
*       Read or change the displayed duration, in seconds. Negative values
*       become zero. An explicit Value takes precedence over Default during
*       construction. Setting an unchanged normalized Value suppresses its
*       notification. During OM_SET, the supplied TagItem must be writable.
*
*/

/****** Duration.mcc/MUIA_Numeric_Default *********************************
*
*   NAME
*       MUIA_Numeric_Default -- [ISG], LONG
*
*   FUNCTION
*       Supply the initial Value when no explicit Value is given, and the
*       value restored by MUIM_Numeric_SetDefault. The default is zero.
*       Negative inputs become zero. Changing Default does not change Value.
*       During OM_SET, the supplied TagItem must be writable.
*
*/

/****** Duration.mcc/MUIA_Numeric_Min *************************************
*
*   NAME
*       MUIA_Numeric_Min -- [..G], LONG
*
*   FUNCTION
*       Return zero. Attempts to change the fixed minimum are ignored.
*       During OM_SET, the supplied TagItem must be writable.
*
*/

/****** Duration.mcc/MUIA_Numeric_Max *************************************
*
*   NAME
*       MUIA_Numeric_Max -- [..G], LONG
*
*   FUNCTION
*       Return 2147483647. Attempts to change the fixed maximum are ignored.
*       During OM_SET, the supplied TagItem must be writable.
*
*/

/* Format a signed seconds value into a caller-owned DURATION_BUFSIZE buffer.
 * The longest result is five day digits, one space and eight time characters. */
static void Duration_Format(LONG value, char *buf)
{
    ULONG seconds = value < 0 ? 0 : (ULONG)value;
    ULONG days = seconds / 86400;
    ULONG hours = (seconds / 3600) % 24;
    ULONG minutes = (seconds / 60) % 60;

    seconds %= 60;
    if (days)
        snprintf(buf, DURATION_BUFSIZE, "%lu %02lu:%02lu:%02lu",
            (unsigned long)days, (unsigned long)hours,
            (unsigned long)minutes, (unsigned long)seconds);
    else
        snprintf(buf, DURATION_BUFSIZE, "%02lu:%02lu:%02lu",
            (unsigned long)hours, (unsigned long)minutes,
            (unsigned long)seconds);
}

/* Initialize the default and current value after Area construction. The last
 * explicit Value wins over Default; both are clamped to nonnegative LONG. */
Object *Duration__OM_NEW(struct IClass *cl, Object *obj, struct opSet *msg)
{
    struct Duration_DATA *data;
    struct TagItem *state, *tag;
    BOOL value_set = FALSE;

    obj = (Object *)DoSuperMethodA(cl, obj, (Msg)msg);
    if (!obj)
        return NULL;

    data = INST_DATA(cl, obj);
    data->value = data->defvalue = 0;
    for (state = msg->ops_AttrList; (tag = NextTagItem(&state));)
    {
        LONG value = (LONG)tag->ti_Data;

        switch (tag->ti_Tag)
        {
        case MUIA_Numeric_Default:
            data->defvalue = value < 0 ? 0 : value;
            break;
        case MUIA_Numeric_Value:
            data->value = value < 0 ? 0 : value;
            value_set = TRUE;
            break;
        }
    }
    if (!value_set)
        data->value = data->defvalue;

    return obj;
}

/* Store normalized values before delegating notifications. Suppress unchanged
 * Value tags and attempted writes to the fixed limits. Redraw the complete
 * object only when the stored duration changes. Tags must be writable. */
IPTR Duration__OM_SET(struct IClass *cl, Object *obj, struct opSet *msg)
{
    struct Duration_DATA *data = INST_DATA(cl, obj);
    struct TagItem *state, *tag;
    LONG oldvalue = data->value;
    IPTR result;

    for (state = msg->ops_AttrList; (tag = NextTagItem(&state));)
    {
        LONG value = (LONG)tag->ti_Data;

        switch (tag->ti_Tag)
        {
        case MUIA_Numeric_Min:
        case MUIA_Numeric_Max:
            tag->ti_Tag = TAG_IGNORE;
            break;
        case MUIA_Numeric_Default:
            data->defvalue = value < 0 ? 0 : value;
            tag->ti_Data = data->defvalue;
            break;
        case MUIA_Numeric_Value:
            value = value < 0 ? 0 : value;
            tag->ti_Data = value;
            if (value == data->value)
                tag->ti_Tag = TAG_IGNORE;
            else
                data->value = value;
            break;
        }
    }

    result = DoSuperMethodA(cl, obj, (Msg)msg);
    if (oldvalue != data->value)
        MUI_Redraw(obj, MADF_DRAWOBJECT);

    return result;
}

/* Return the current/default duration or fixed limits through IPTR storage.
 * Delegate all other attributes to Area. */
IPTR Duration__OM_GET(struct IClass *cl, Object *obj, struct opGet *msg)
{
    struct Duration_DATA *data = INST_DATA(cl, obj);

    switch (msg->opg_AttrID)
    {
    case MUIA_Numeric_Value:
        *msg->opg_Storage = data->value;
        return TRUE;
    case MUIA_Numeric_Default:
        *msg->opg_Storage = data->defvalue;
        return TRUE;
    case MUIA_Numeric_Min:
        *msg->opg_Storage = 0;
        return TRUE;
    case MUIA_Numeric_Max:
        *msg->opg_Storage = DURATION_MAX;
        return TRUE;
    }
    return DoSuperMethodA(cl, obj, (Msg)msg);
}

/****** Duration.mcc/MUIM_Numeric_Stringify *******************************
*
*   NAME
*       MUIM_Numeric_Stringify
*
*   SYNOPSIS
*       STRPTR text = (STRPTR)DoMethod(obj, MUIM_Numeric_Stringify, value);
*
*   FUNCTION
*       Format a supplied duration without changing the object's Value.
*
*   INPUTS
*       value - Duration in seconds, as a signed LONG. Negative values
*               are formatted as zero.
*
*   RESULT
*       A pointer to an instance-owned string. The pointer remains valid
*       until the next Stringify call on this object or its disposal. Do
*       not modify or free the string.
*
*/
IPTR Duration__MUIM_Numeric_Stringify(struct IClass *cl, Object *obj,
    struct MUIP_Numeric_Stringify *msg)
{
    struct Duration_DATA *data = INST_DATA(cl, obj);

    Duration_Format(msg->value, data->buf);
    return (IPTR)data->buf;
}

/****** Duration.mcc/MUIM_Numeric_SetDefault *******************************
*
*   NAME
*       MUIM_Numeric_SetDefault
*
*   SYNOPSIS
*       DoMethod(obj, MUIM_Numeric_SetDefault);
*
*   FUNCTION
*       Set Value to the stored Default using the normal Value setter.
*
*   RESULT
*       Zero. The result does not report notification or drawing success.
*
*/
IPTR Duration__MUIM_Numeric_SetDefault(struct IClass *cl, Object *obj,
    struct MUIP_Numeric_SetDefault *msg)
{
    struct Duration_DATA *data = INST_DATA(cl, obj);

    (void)msg;
    set(obj, MUIA_Numeric_Value, data->defvalue);
    return 0;
}

/* Reserve the full font-dependent content width and one text line. Allow
 * horizontal expansion. Measure the widest digit instead of traversing the
 * numeric range, including the maximum left and right glyph overhangs. */
IPTR Duration__MUIM_AskMinMax(struct IClass *cl, Object *obj,
    struct MUIP_AskMinMax *msg)
{
    struct RastPort rp;
    struct TextExtent extent;
    const char *chars = "0123456789: ";
    LONG digit = 0, separators = 0, left = 0, right = 0, width;
    int i;

    DoSuperMethodA(cl, obj, (Msg)msg);
    InitRastPort(&rp);
    SetFont(&rp, _font(obj));

    for (i = 0; chars[i]; i++)
    {
        TextExtent(&rp, (STRPTR)&chars[i], 1, &extent);
        if (i < 10)
        {
            if (extent.te_Width > digit)
                digit = extent.te_Width;
        }
        else
            separators += extent.te_Width * (i == 10 ? 2 : 1);
        if (-extent.te_Extent.MinX > left)
            left = -extent.te_Extent.MinX;
        if (extent.te_Extent.MaxX + 1 - extent.te_Width > right)
            right = extent.te_Extent.MaxX + 1 - extent.te_Width;
    }

    width = 11 * digit + separators + left + right;
    msg->MinMaxInfo->MinWidth += width;
    msg->MinMaxInfo->DefWidth += width;
    msg->MinMaxInfo->MaxWidth = MUI_MAXMAX;
    msg->MinMaxInfo->MinHeight += _font(obj)->tf_YSize;
    msg->MinMaxInfo->DefHeight += _font(obj)->tf_YSize;
    msg->MinMaxInfo->MaxHeight += _font(obj)->tf_YSize;

    return TRUE;
}

/* Draw the current duration with the native font and text pen. Area paints
 * the frame/background on full redraws; update-only draws restore the inner
 * background first. Skip text that cannot fit within the assigned area. */
IPTR Duration__MUIM_Draw(struct IClass *cl, Object *obj,
    struct MUIP_Draw *msg)
{
    struct Duration_DATA *data = INST_DATA(cl, obj);
    struct RastPort *rp;
    struct TextExtent extent;
    char buf[DURATION_BUFSIZE];
    LONG length, width, height, x, y;

    DoSuperMethodA(cl, obj, (Msg)msg);
    if (!(msg->flags & (MADF_DRAWOBJECT | MADF_DRAWUPDATE)))
        return 0;
    if (_mwidth(obj) <= 0 || _mheight(obj) <= 0)
        return 0;

    if (!(msg->flags & MADF_DRAWOBJECT))
        DoMethod(obj, MUIM_DrawBackground, _mleft(obj), _mtop(obj),
            _mwidth(obj), _mheight(obj), _mleft(obj), _mtop(obj), 0);

    Duration_Format(data->value, buf);
    /* Duration_Format() always null-terminates this buffer. */
    length = strlen(buf); /* Flawfinder: ignore */
    rp = _rp(obj);
    SetFont(rp, _font(obj));
    TextExtent(rp, buf, length, &extent);
    width = extent.te_Extent.MaxX - extent.te_Extent.MinX + 1;
    height = extent.te_Extent.MaxY - extent.te_Extent.MinY + 1;
    if (width > _mwidth(obj) || height > _mheight(obj))
        return 0;

    x = _mleft(obj) + (_mwidth(obj) - width) / 2 - extent.te_Extent.MinX;
    y = _mtop(obj) + (_mheight(obj) - height) / 2 - extent.te_Extent.MinY;
    SetAPen(rp, _pens(obj)[MPEN_TEXT]);
    SetDrMd(rp, JAM1);
    Move(rp, x, y);
    Text(rp, buf, length);

    return TRUE;
}
