/*
    Copyright (C) 1995-2026, The AROS Development Team. All rights reserved.
*/

#define MUIMASTER_YES_INLINE_STDARG

#include <exec/types.h>
#include <dos/dos.h>
#include <utility/date.h>

#include <aros/debug.h>
#include <aros/asmcall.h>

#include <proto/alib.h>
#include <proto/locale.h>
#include <proto/muimaster.h>
#include <proto/graphics.h>
#include <proto/intuition.h>
#include <proto/utility.h>
#include <proto/timer.h>

#include <string.h>
#include <stdio.h>
#include <math.h>

#include "clock.h"
#include "clock_private.h"

#define SHADOW_OFFX 4
#define SHADOW_OFFY 4

#define TEXT_SPACING 2      /* between the lines of text and the clock face */
#define SECS_PER_DAY (24 * 60 * 60)
#define TEXTBUFSIZE  64


/****** Clock.mcc/MUIC_Clock ************
*
*   NAME
*       MUIC_Clock
*
*   SUPERCLASS
*       Area.mui
*
*   DESCRIPTION
*       Analog or digital clock, initialized from MUIA_Clock_Time or the
*       system clock. The date can be shown below the time.
*       An Application timer refreshes Time from the system clock once per
*       delivered tick unless Frozen; it does not increment a custom time.
*
*   NOTES
*       Time is copied on input and borrowed on Get. Setup/Cleanup own the
*       timer handler; Show/Hide own the highlight pen.
*
*   BUGS
*       Frozen does not redraw or remove the timer. Individual time tags
*       are not processed during construction. Ticked is notification-only.
*       Time notifications during a timer call may contain a stack pointer;
*       copy it synchronously or query Time. Failed graphics allocation skips drawing.
*
*/
/****** Clock.mcc/MUIA_Clock_Time ************
*
*   NAME
*       MUIA_Clock_Time
*
*   FUNCTION
*       Get or replace the displayed ClockData.
*
*   INPUTS
*       Initialize, set, get; non-NULL ClockData pointer for input.
*
*   NOTES
*       Input is copied; Get returns a pointer borrowed until object disposal,
*       with contents subject to updates. No input validation. A non-frozen
*       timer refresh replaces it. Set redraws but does not emit Ticked or
*       individual component notifications. Timer notifications can carry a
*       temporary input pointer; do not retain it.
*
*/
/****** Clock.mcc/MUIA_Clock_Hour ************
*
*   NAME
*       MUIA_Clock_Hour
*
*   FUNCTION
*       Get or set the hour in ClockData.
*
*   INPUTS
*       Set, get; UWORD, 0..23. Not parsed during construction.
*
*   NOTES
*       No range validation or carrying; redraws and may notify this tag.
*       No Time/Ticked notification. A non-frozen tick overwrites the value.
*
*/
/****** Clock.mcc/MUIA_Clock_Min ************
*
*   NAME
*       MUIA_Clock_Min
*
*   FUNCTION
*       Get or set minutes in ClockData.
*
*   INPUTS
*       Set, get; UWORD, 0..59. Not parsed during construction.
*
*   NOTES
*       No range validation or carrying; redraws and may notify this tag.
*       No Time/Ticked notification. A non-frozen tick overwrites the value.
*
*/
/****** Clock.mcc/MUIA_Clock_Sec ************
*
*   NAME
*       MUIA_Clock_Sec
*
*   FUNCTION
*       Get or set seconds in ClockData.
*
*   INPUTS
*       Set, get; UWORD, 0..59. Not parsed during construction.
*
*   NOTES
*       No range validation or carrying; redraws and may notify this tag.
*       No Time/Ticked notification. A non-frozen tick overwrites the value.
*
*/
/****** Clock.mcc/MUIA_Clock_Frozen ************
*
*   NAME
*       MUIA_Clock_Frozen
*
*   FUNCTION
*       Suspend timer-driven Time refreshes.
*
*   INPUTS
*       Initialize, set, get; BOOL, default FALSE.
*
*   NOTES
*       The timer remains registered. Explicit Time and component setters
*       still work. Changing Frozen alone does not redraw.
*
*/
/****** Clock.mcc/MUIA_Clock_EditHand ************
*
*   NAME
*       MUIA_Clock_EditHand
*
*   FUNCTION
*       Select the hand highlighted while Frozen.
*
*   INPUTS
*       Initialize, set, get; WORD, default -1; 0=hour, 1=minute,
*       2=second (MUIV_Clock_EditHand_*).
*
*   NOTES
*       Other values highlight nothing. Set redraws; this is not an
*       interactive editing facility.
*
*/
/****** Clock.mcc/MUIA_Clock_Digital ************
*
*   NAME
*       MUIA_Clock_Digital
*
*   FUNCTION
*       Show the time as text instead of a clock face.
*
*   INPUTS
*       Initialize, set, get; BOOL, default FALSE.
*
*   NOTES
*       The text uses the font of the object (MUIA_Font). EditHand has no
*       visible effect in this mode.
*       Set redraws, but the minimum size is only recalculated when the
*       window is laid out again, e.g. by closing and opening it.
*
*/
/****** Clock.mcc/MUIA_Clock_24Hour ************
*
*   NAME
*       MUIA_Clock_24Hour
*
*   FUNCTION
*       Select 24 hour instead of 12 hour (AM/PM) display.
*
*   INPUTS
*       Initialize, set, get; BOOL, default FALSE.
*
*   NOTES
*       Only affects the digital display. The AM and PM strings are taken
*       from the current locale.
*       Set redraws, but the minimum size is only recalculated when the
*       window is laid out again, e.g. by closing and opening it.
*
*/
/****** Clock.mcc/MUIA_Clock_ShowSeconds ************
*
*   NAME
*       MUIA_Clock_ShowSeconds
*
*   FUNCTION
*       Show the seconds, as second hand or as digits.
*
*   INPUTS
*       Initialize, set, get; BOOL, default TRUE.
*
*   NOTES
*       The timer interval does not depend on this attribute.
*       Set redraws, but the minimum size is only recalculated when the
*       window is laid out again, e.g. by closing and opening it.
*
*/
/****** Clock.mcc/MUIA_Clock_ShowDate ************
*
*   NAME
*       MUIA_Clock_ShowDate
*
*   FUNCTION
*       Show the date below the time.
*
*   INPUTS
*       Initialize, set, get; BOOL, default FALSE.
*
*   NOTES
*       The date is taken from ClockData and formatted with the short date
*       format of the current locale (loc_ShortDateFormat). Dates before
*       1978 are not shown.
*       Set redraws, but the minimum size is only recalculated when the
*       window is laid out again, e.g. by closing and opening it.
*
*/
/****** Clock.mcc/MUIA_Clock_Ticked ************
*
*   NAME
*       MUIA_Clock_Ticked
*
*   FUNCTION
*       Notify listeners after a non-frozen timer refresh.
*
*   INPUTS
*       Notification tag TRUE; no stored setter/getter value.
*
*   NOTES
*       Emitted after Time on each delivered non-frozen timer call, even
*       when time is unchanged. Direct setters do not emit Ticked. Use
*       EveryTime notifications when every delivery matters.
*
*/
/****** Clock.mcc/MUIM_Clock_Timer ************
*
*   NAME
*       MUIM_Clock_Timer
*
*   SYNOPSIS
*       IPTR result = DoMethod(obj, MUIM_Clock_Timer);
*
*   FUNCTION
*       Refresh Time from the system clock unless Frozen.
*
*   INPUTS
*       Live Clock object; no payload.
*
*   RESULT
*       Always zero; no error status.
*
*   NOTES
*       Sets Time followed by Ticked=TRUE. The Time notification may
*       expose temporary ClockData; do not retain that pointer. This method
*       does not enforce a one-second interval or advance custom time.
*
*/

/*** Methods ****************************************************************/
/*
 * Copy Time or obtain system time; initialize Frozen/EditHand, the
 * display options and the deferred Application timer. Individual time components are ignored
 * at construction. Return object or zero on superclass failure.
 */
IPTR Clock__OM_NEW(Class *cl, Object *obj, struct opSet *msg)
{
    struct Clock_DATA *data;
    struct TagItem      *ti;
    
    obj = (Object *) DoSuperNewTags
    (
        cl, obj, NULL,
    
        MUIA_InnerLeft,   4,
        MUIA_InnerTop,    4,
        MUIA_InnerRight,  4,
        MUIA_InnerBottom, 4,
        
        TAG_MORE, (IPTR) msg->ops_AttrList
    );
        
    if (!obj) return 0;
    
    data = INST_DATA(cl, obj);
    data->frozen = GetTagData(MUIA_Clock_Frozen, FALSE, msg->ops_AttrList) ? TRUE : FALSE;
    data->edithand = (WORD)GetTagData(MUIA_Clock_EditHand, (IPTR)-1, msg->ops_AttrList);
    data->editpen = -1;
    data->digital     = GetTagData(MUIA_Clock_Digital, FALSE, msg->ops_AttrList) ? TRUE : FALSE;
    data->hour24      = GetTagData(MUIA_Clock_24Hour, FALSE, msg->ops_AttrList) ? TRUE : FALSE;
    data->showseconds = GetTagData(MUIA_Clock_ShowSeconds, TRUE, msg->ops_AttrList) ? TRUE : FALSE;
    data->showdate    = GetTagData(MUIA_Clock_ShowDate, FALSE, msg->ops_AttrList) ? TRUE : FALSE;
    
    if ((ti = FindTagItem(MUIA_Clock_Time, msg->ops_AttrList)))
    {
        struct ClockData *cd = (struct ClockData *)ti->ti_Data;
        
        data->clockdata = *cd;
    }
    else
    {
        struct timeval tv;
        
        GetSysTime(&tv);
        Amiga2Date(tv.tv_secs, &data->clockdata);
    }
    
    data->locale = LocaleBase ? OpenLocale(NULL) : NULL;

    data->ihn.ihn_Flags  = MUIIHNF_TIMER;
    data->ihn.ihn_Method = MUIM_Clock_Timer;
    data->ihn.ihn_Object = obj;
    data->ihn.ihn_Millis = 1000;
    
    return (IPTR)obj;
}


/*
 * Close the locale and delegate disposal; callers must complete Hide/Cleanup and release
 * borrowed ClockData pointers beforehand.
 */
IPTR Clock__OM_DISPOSE(Class *cl, Object *obj, Msg msg)
{
    struct Clock_DATA *data = INST_DATA(cl, obj);

    if (data->locale)
    {
        CloseLocale(data->locale);
        data->locale = NULL;
    }

    return DoSuperMethodA(cl, obj, msg);
}


/*
 * Apply Time/component flags and display options and request redraw except for Frozen-only
 * changes; delegate tags unmodified. Requires valid Time pointer.
 */
IPTR Clock__OM_SET(Class *cl, Object *obj, struct opSet *msg)
{
    struct Clock_DATA *data = INST_DATA(cl, obj);
    struct TagItem       *tags  = msg->ops_AttrList;
    struct TagItem       *tag;
    BOOL                  redraw = FALSE;
    
    while ((tag = NextTagItem(&tags)) != NULL)
    {
        switch(tag->ti_Tag)
        {
            case MUIA_Clock_Time:
                data->clockdata = *(struct ClockData *)tag->ti_Data;
                redraw = TRUE;
                break;

            case MUIA_Clock_Hour:
                data->clockdata.hour = tag->ti_Data;
                redraw = TRUE;
                break;

            case MUIA_Clock_Min:
                data->clockdata.min = tag->ti_Data;
                redraw = TRUE;
                break;

            case MUIA_Clock_Sec:
                data->clockdata.sec = tag->ti_Data;
                redraw = TRUE;
                break;

            case MUIA_Clock_Frozen:
                data->frozen = tag->ti_Data ? TRUE : FALSE;
                break;
                
            case MUIA_Clock_EditHand:
                data->edithand = tag->ti_Data;
                redraw = TRUE;
                break;
                
            case MUIA_Clock_Digital:
                data->digital = tag->ti_Data ? TRUE : FALSE;
                redraw = TRUE;
                break;

            case MUIA_Clock_24Hour:
                data->hour24 = tag->ti_Data ? TRUE : FALSE;
                redraw = TRUE;
                break;

            case MUIA_Clock_ShowSeconds:
                data->showseconds = tag->ti_Data ? TRUE : FALSE;
                redraw = TRUE;
                break;

            case MUIA_Clock_ShowDate:
                data->showdate = tag->ti_Data ? TRUE : FALSE;
                redraw = TRUE;
                break;

        } /* switch(tag->ti_Tag) */
        
    } /* while ((tag = NextTagItem(&tags)) != NULL) */
    
    if (redraw)
    {
         MUI_Redraw(obj, MADF_DRAWUPDATE);
    }
    
    return DoSuperMethodA(cl, obj, (Msg)msg);
}


/*
 * Return fields or borrowed ClockData through writable storage.
 * Ticked has no getter; otherwise delegate unknown attributes.
 */
IPTR Clock__OM_GET(Class *cl, Object *obj, struct opGet *msg)
{
    struct Clock_DATA *data = INST_DATA(cl, obj);
    IPTR              retval = TRUE;
    
    switch(msg->opg_AttrID)
    {
        case MUIA_Clock_Time:
            *(struct ClockData **)msg->opg_Storage = &data->clockdata;
            break;

        case MUIA_Clock_Hour:
            *msg->opg_Storage = data->clockdata.hour;
            break;

        case MUIA_Clock_Min:
            *msg->opg_Storage = data->clockdata.min;
            break;
            
        case MUIA_Clock_Sec:
            *msg->opg_Storage = data->clockdata.sec;
            break;

        case MUIA_Clock_Frozen:
            *msg->opg_Storage = data->frozen;
            break;
            
        case MUIA_Clock_EditHand:
            *msg->opg_Storage = data->edithand;
            break;
            
        case MUIA_Clock_Digital:
            *msg->opg_Storage = data->digital;
            break;

        case MUIA_Clock_24Hour:
            *msg->opg_Storage = data->hour24;
            break;

        case MUIA_Clock_ShowSeconds:
            *msg->opg_Storage = data->showseconds;
            break;

        case MUIA_Clock_ShowDate:
            *msg->opg_Storage = data->showdate;
            break;

        default:
            retval = DoSuperMethodA(cl, obj, (Msg)msg);
            break;
    }
    
    return retval;
}


/*
 * Register the timer handler after successful Area setup. Failure
 * to register is not reported separately; Cleanup removes the node.
 */
IPTR Clock__MUIM_Setup(Class *cl, Object *obj, struct MUIP_Setup *msg)
{
    struct Clock_DATA *data = INST_DATA(cl, obj);
    
    if (!DoSuperMethodA(cl, obj, (Msg)msg)) return FALSE;

    DoMethod(_app(obj), MUIM_Application_AddInputHandler, (IPTR) &data->ihn);

    return TRUE;
}

/*
 * Acquire highlight pen after successful Show; failed pen allocation
 * falls back to shine. Hide releases the acquired pen.
 */
IPTR Clock__MUIM_Show(Class *cl, Object *obj, struct MUIP_Setup *msg)
{
    struct Clock_DATA *data = INST_DATA(cl, obj);
    
    if (!DoSuperMethodA(cl, obj, (Msg)msg)) return FALSE;

    data->editpen = ObtainBestPen(_screen(obj)->ViewPort.ColorMap,
                                  0xFFFFFFFF,
                                  0xD8D8D8D8,
                                  0x00000000,
                                  OBP_Precision, PRECISION_GUI,
                                  OBP_FailIfBad, FALSE,
                                  TAG_DONE);
    return TRUE;
}

/*
 * Release highlight pen, then delegate Hide. Bitmap survives until
 * Cleanup.
 */
IPTR Clock__MUIM_Hide(Class *cl, Object *obj, struct MUIP_Cleanup *msg)
{
    struct Clock_DATA *data = INST_DATA(cl, obj);
 
    if (data->editpen != -1)
    {
        ReleasePen(_screen(obj)->ViewPort.ColorMap, data->editpen);
        data->editpen = -1;
    }
    
    return DoSuperMethodA(cl, obj, (Msg)msg);
}


/*
 * Release rendering buffers and Application timer handler, then
 * delegate Cleanup. Requires no active timer/draw callbacks.
 */
IPTR Clock__MUIM_Cleanup(Class *cl, Object *obj, struct MUIP_Cleanup *msg)
{
    struct Clock_DATA *data = INST_DATA(cl, obj);
 
    if (data->clockbm)
    {
        FreeBitMap(data->clockbm);
        FreeRaster(data->clockraster, data->clockbmw, data->clockbmh);
        data->clockbm = NULL;
        data->clockraster = NULL;
    }
    DoMethod(_app(obj), MUIM_Application_RemInputHandler, (IPTR) &data->ihn);
    
    return DoSuperMethodA(cl, obj, (Msg)msg);
}


/*
 * Write the time as text to buf, which must hold TEXTBUFSIZE bytes.
 */
static void TimeToText(struct Clock_DATA *data, const struct ClockData *cd, char *buf)
{
    UWORD        hour   = cd->hour;
    CONST_STRPTR suffix = "";

    if (!data->hour24)
    {
        if (data->locale)
            suffix = GetLocaleStr(data->locale, (hour < 12) ? AM_STR : PM_STR);
        else
            suffix = (hour < 12) ? "AM" : "PM";
        hour %= 12;
        if (hour == 0) hour = 12;
    }

    if (data->showseconds)
        snprintf(buf, TEXTBUFSIZE, "%d:%02d:%02d%s%s", hour, cd->min, cd->sec,
                 *suffix ? " " : "", suffix);
    else
        snprintf(buf, TEXTBUFSIZE, "%d:%02d%s%s", hour, cd->min,
                 *suffix ? " " : "", suffix);
}


struct TextBuffer
{
    char *pos;
    char *end;      /* last byte, reserved for the terminator */
};

/*
 * FormatDate() callback: append a character to the struct TextBuffer in
 * h_Data. Null bytes are skipped because nested templates such as %x may
 * send them in the middle of the text.
 */
AROS_UFH3S(void, DatePutChar,
    AROS_UFHA(struct Hook *, hook, A0),
    AROS_UFHA(struct Locale *, locale, A2),
    AROS_UFHA(char, c, A1))
{
    AROS_USERFUNC_INIT

    struct TextBuffer *tb = hook->h_Data;

    if (c != '\0' && tb->pos < tb->end) *tb->pos++ = c;

    AROS_USERFUNC_EXIT
}


/*
 * Write the date as text to buf, which must hold TEXTBUFSIZE bytes.
 * The text is empty if the date is invalid or no locale is available.
 */
static void DateToText(struct Clock_DATA *data, const struct ClockData *cd, char *buf)
{
    struct TextBuffer tb = { buf, buf + TEXTBUFSIZE - 1 };
    struct DateStamp  ds = { 0 };
    struct Hook       hook = { { NULL } };
    ULONG             secs = CheckDate((struct ClockData *)cd);

    if (secs != 0 && data->locale)
    {
        ds.ds_Days   = secs / SECS_PER_DAY;
        hook.h_Entry = (HOOKFUNC)AROS_ASMSYMNAME(DatePutChar);
        hook.h_Data  = &tb;

        FormatDate(data->locale, data->locale->loc_ShortDateFormat, &ds, &hook);
    }

    *tb.pos = '\0';
}


/*
 * Draw text horizontally centered, cut off if it is wider than width.
 * The font must be set.
 */
static void DrawCentered(struct RastPort *rp, WORD width, WORD top, const char *text)
{
    struct TextExtent te;
    LONG              len = TextFit(rp, text, strlen(text), &te, NULL, 1, width, rp->TxHeight);

    Move(rp, (width - TextLength(rp, text, len)) / 2, top + rp->TxBaseline);
    Text(rp, text, len);
}


/*
 * Add the size of the clock face or of the time text, and of the date
 * text, to minimum/default Area dimensions; return TRUE.
 */
IPTR Clock__MUIM_AskMinMax(Class *cl, Object *obj, struct MUIP_AskMinMax *msg)
{
    struct Clock_DATA *data = INST_DATA(cl, obj);
    struct RastPort    rp;
    struct ClockData   cd;
    char               buf[TEXTBUFSIZE];
    WORD               width = 31, height = 31, len;

    DoSuperMethodA(cl, obj, (Msg)msg);
    
    InitRastPort(&rp);
    SetFont(&rp, _font(obj));

    memset(&cd, 0, sizeof(cd));
    cd.mday  = 28;
    cd.month = 1;
    cd.year  = 2000;

    if (data->digital)
    {
        /* AM and PM may differ in width */
        width  = 0;
        height = _font(obj)->tf_YSize;
        cd.min = 58;
        cd.sec = 58;
        for (cd.hour = 10; cd.hour <= 22; cd.hour += 12)
        {
            TimeToText(data, &cd, buf);
            len = TextLength(&rp, buf, strlen(buf));
            if (len > width) width = len;
        }
    }

    if (data->showdate)
    {
        /* the names of the months differ in width */
        height += TEXT_SPACING + _font(obj)->tf_YSize;
        cd.hour = 0;
        for (cd.month = 1; cd.month <= 12; cd.month++)
        {
            DateToText(data, &cd, buf);
            len = TextLength(&rp, buf, strlen(buf));
            if (len > width) width = len;
        }
    }

    msg->MinMaxInfo->MinWidth  += width;
    msg->MinMaxInfo->MinHeight += height;
    msg->MinMaxInfo->DefWidth  += width;
    msg->MinMaxInfo->DefHeight += height;
    msg->MinMaxInfo->MaxWidth   = MUI_MAXMAX;
    msg->MinMaxInfo->MaxHeight  = MUI_MAXMAX;

    return TRUE;
}


#define MY_PI 3.14159265358979323846

/*
 * Draw a filled hand on an initialized RastPort with AreaInfo/TmpRas.
 * Requires valid geometry and representable WORD coordinates.
 */
static void DrawHand
(
    struct RastPort *rp, WORD cx, WORD cy, DOUBLE angle,
    WORD radius1, WORD radius2
)
{
    WORD x, y;
    
    x = cx + (WORD)(cos(angle + MY_PI) * radius1);
    y = cy - (WORD)(sin(angle + MY_PI) * radius1);
    
    AreaMove(rp, x, y);

    x = cx + (WORD)(cos(angle + MY_PI / 2.0) * radius1);
    y = cy - (WORD)(sin(angle + MY_PI / 2.0) * radius1);
    
    AreaDraw(rp, x, y);
    
    x = cx + (WORD)(cos(angle) * radius2);
    y = cy - (WORD)(sin(angle) * radius2);
    
    AreaDraw(rp, x, y);
    
    x = cx + (WORD)(cos(angle - MY_PI / 2.0) * radius1);
    y = cy - (WORD)(sin(angle - MY_PI / 2.0) * radius1);
     
    AreaDraw(rp, x, y);
    
    x = cx + (WORD)(cos(angle + MY_PI) * radius1);
    y = cy - (WORD)(sin(angle + MY_PI) * radius1);
    
    AreaDraw(rp, x, y);
    
    AreaEnd(rp);
}


/*
 * Draw a line hand; geometry must fit WORD coordinates.
 */
static void DrawThinHand(struct RastPort *rp, WORD cx, WORD cy, DOUBLE angle, WORD radius)
{
    WORD x, y;
    
    Move(rp, cx, cy);
    
    x = cx + (WORD)(cos(angle) * radius);
    y = cy - (WORD)(sin(angle) * radius);
    
    Draw(rp, x, y);
}

/*
 * Draw the clock face with radius r into _rp(obj). left and top are the
 * position of the face including its shadow.
 */
static void DrawFace(Object *obj, struct Clock_DATA *data, WORD left, WORD top, WORD r)
{
    WORD   x, y, x2, y2, i, cx, cy, c;
    DOUBLE angle;

    cx = left + r + SHADOW_OFFX;
    cy = top + r + SHADOW_OFFY;
    
    SetDrMd(_rp(obj), JAM1);
    SetAPen(_rp(obj), _pens(obj)[MPEN_HALFSHADOW]);

    for(c = 0; c < 2; c++)
    {
        for(angle = 0.0, i = 0; angle < 2.0 * MY_PI; angle += 2 * MY_PI / 60.0, i++)
        {
            x = cx + (WORD)(cos(angle) * r);
            y = cy - (WORD)(sin(angle) * r);

            if ((i % 5) == 0)
            {
                x2 = cx + (WORD)(cos(angle) * (r * 90 / 100));
                y2 = cy - (WORD)(sin(angle) * (r * 90 / 100));
                Move(_rp(obj), x, y); Draw(_rp(obj), x2, y2);
            }
            else
            {
                WritePixel(_rp(obj), x, y);
            }
        }
        
        cx -= SHADOW_OFFX;
        cy -= SHADOW_OFFY;
        SetAPen(_rp(obj), _dri(obj)->dri_Pens[SHADOWPEN]);
    }
    
    cx += SHADOW_OFFX * 2;
    cy += SHADOW_OFFY * 2;
    
    SetAPen(_rp(obj), _pens(obj)[MPEN_HALFSHADOW]);
    
    for(c = 0; c < 2; c++)
    {
        DOUBLE angle, h;
        
        h = data->clockdata.hour + (data->clockdata.min / 60.0);
        if (h > 12.0) h -= 12.0;
        
        angle = MY_PI / 2.0 + MY_PI * 2.0 * (12.0 - h) / 12.0;
        
        if (c == 1)
        {
            if ((data->edithand == MUIV_Clock_EditHand_Hour) && data->frozen)
            {
                SetAPen(_rp(obj), (data->editpen == -1) ? _dri(obj)->dri_Pens[SHINEPEN] : data->editpen);
            }
            else
            {
                SetAPen(_rp(obj), _dri(obj)->dri_Pens[SHADOWPEN]);
            }
        }
            
        DrawHand(_rp(obj),
                 cx,
                 cy,
                 angle,
                 r * 6 / 100,
                 r * 60 / 100);

        angle = MY_PI / 2.0 + MY_PI * 2.0 * ((double)60 - data->clockdata.min) / 60.0;

        if (c == 1)
        {
            if ((data->edithand == MUIV_Clock_EditHand_Minute) && data->frozen)
            {
                SetAPen(_rp(obj), (data->editpen == -1) ? _dri(obj)->dri_Pens[SHINEPEN] : data->editpen);
            }
            else
            {
                SetAPen(_rp(obj), _dri(obj)->dri_Pens[SHADOWPEN]);
            }
        }

        DrawHand(_rp(obj),
                 cx,
                 cy,
                 angle,
                 r * 4 / 100,
                 r * 85 / 100);
                 
        if (data->showseconds)
        {
            angle = MY_PI / 2.0 + MY_PI * 2.0 * ((double)60 - data->clockdata.sec) / 60.0;

            if (c == 1)
            {
                if ((data->edithand == MUIV_Clock_EditHand_Second) && data->frozen)
                {
                    SetAPen(_rp(obj), (data->editpen == -1) ? _dri(obj)->dri_Pens[SHINEPEN] : data->editpen);
                }
                else
                {
                    SetAPen(_rp(obj), _dri(obj)->dri_Pens[SHADOWPEN]);
                }
            }

            DrawThinHand(_rp(obj), cx, cy, angle, r * 85 / 100);
        }

        cx -= SHADOW_OFFX;
        cy -= SHADOW_OFFY;
        
    }
}


/*
 * Draw using cached/offscreen bitmap and temporary raster. Requires
 * valid graphics lifecycle; allocation failure skips drawing. Returns 0.
 */
IPTR Clock__MUIM_Draw(Class *cl, Object *obj, struct MUIP_Draw *msg)
{
    struct Clock_DATA *data = INST_DATA(cl, obj);
    struct RastPort      *obj_rp;
    struct Region        *region;
    struct Rectangle     rect;
    APTR                 clip = NULL;
    WORD                 width = _mwidth(obj), height = _mheight(obj);
    WORD                 fonth = _font(obj)->tf_YSize;
    WORD                 dateh = data->showdate ? TEXT_SPACING + fonth : 0;
    WORD                 r, y;
    char                 buf[TEXTBUFSIZE];

    region = NewRegion();
    if (region)
    {
        rect.MinX = _left(obj);
        rect.MinY = _top(obj);
        rect.MaxX = _right(obj);
        rect.MaxY = _bottom(obj);
        
        OrRectRegion(region, &rect);
        
        rect.MinX = _mleft(obj);
        rect.MinY = _mtop(obj);
        rect.MaxX = _mright(obj);
        rect.MaxY = _mbottom(obj);
        
        ClearRectRegion(region, &rect);
        
        clip = MUI_AddClipRegion(muiRenderInfo(obj), region);
    }
    
    DoSuperMethodA(cl, obj, (Msg)msg);
  
    if (region)
    {
        MUI_RemoveClipRegion(muiRenderInfo(obj), clip);
    }
    
    if (!(msg->flags & (MADF_DRAWOBJECT | MADF_DRAWUPDATE))) return 0;
        
    if (!data->clockbm || (data->clockbmw != width) || (data->clockbmh != height))
    {
        if (data->clockbm)
        {
            FreeBitMap(data->clockbm);
            FreeRaster(data->clockraster, data->clockbmw, data->clockbmh);
            data->clockraster = NULL;
        }

        data->clockbmw = width;
        data->clockbmh = height;
        
        data->clockbm = AllocBitMap(data->clockbmw,
                                    data->clockbmh,
                                    GetBitMapAttr(_rp(obj)->BitMap, BMA_DEPTH),
                                    BMF_MINPLANES,
                                    _rp(obj)->BitMap);

        if (!data->clockbm) return 0;
        
        data->clockraster = AllocRaster(data->clockbmw, data->clockbmh);
        if (!data->clockraster)
        {
            FreeBitMap(data->clockbm);
            data->clockbm = 0;
            return 0;
        }
        
        InitRastPort(&data->clockrp);
        data->clockrp.BitMap = data->clockbm;
        
        InitArea(&data->clockai, data->areabuf, sizeof(data->areabuf) / 5);
        data->clockrp.AreaInfo = &data->clockai;
        
        InitTmpRas(&data->clocktr, data->clockraster, RASSIZE(data->clockbmw, data->clockbmh));
        data->clockrp.TmpRas = &data->clocktr;
    }
    
    obj_rp = _rp(obj);
    _rp(obj) = &data->clockrp;

    DoMethod(obj, MUIM_DrawBackground, 0, 0, width, height, _mleft(obj), _mtop(obj), 0);

    SetFont(_rp(obj), _font(obj));
    SetDrMd(_rp(obj), JAM1);

    if (data->digital)
    {
        y = (height - fonth - dateh) / 2;

        SetAPen(_rp(obj), _pens(obj)[MPEN_TEXT]);
        TimeToText(data, &data->clockdata, buf);
        DrawCentered(_rp(obj), width, y, buf);
        y += fonth;
    }
    else
    {
        r = (width - SHADOW_OFFX) / 2;
        y = (height - dateh - SHADOW_OFFY) / 2;
        r = (r < y) ? r : y;

        DrawFace(obj, data,
                 (width - (r * 2 + 1 + SHADOW_OFFX)) / 2,
                 (height - dateh - (r * 2 + 1 + SHADOW_OFFY)) / 2,
                 r);
        y = height - dateh;
    }

    if (data->showdate)
    {
        SetAPen(_rp(obj), _pens(obj)[MPEN_TEXT]);
        DateToText(data, &data->clockdata, buf);
        DrawCentered(_rp(obj), width, y + TEXT_SPACING, buf);
    }

    _rp(obj) = obj_rp;

    BltBitMapRastPort(data->clockbm,
                      0,
                      0,
                      _rp(obj),
                      _mleft(obj),
                      _mtop(obj),
                      data->clockbmw,
                      data->clockbmh, 192);
    
    return 0;
}


/*
 * Unless frozen, set Time from system time, then emit Ticked.
 * Time notification uses temporary ClockData; callbacks must copy it.
 * Always returns zero.
 */
IPTR Clock__MUIM_Clock_Timer(Class *cl, Object *obj, Msg msg)
{
    struct Clock_DATA *data;
    struct ClockData      cd;
    struct timeval        tv;
    
    data = INST_DATA(cl, obj);
    
    if (!data->frozen)
    {
        GetSysTime(&tv);
        Amiga2Date(tv.tv_secs, &cd);

        set(obj, MUIA_Clock_Time, &cd);
        set(obj, MUIA_Clock_Ticked, TRUE);
    }
    
    return 0;
}
