/* Copyright (C) 2026, The AROS Development Team. All rights reserved. */

#define MUIMASTER_YES_INLINE_STDARG

#include <devices/inputevent.h>
#include <devices/rawkeycodes.h>
#include <graphics/rastport.h>
#include <graphics/text.h>
#include <intuition/intuition.h>
#include <proto/alib.h>
#include <proto/graphics.h>
#include <proto/intuition.h>
#include <proto/keymap.h>
#include <proto/muimaster.h>
#include <proto/utility.h>

#include "timecode_private.h"

struct MUI_CustomClass *timecode_field_mcc;

/****** Timecode.mcc/MUIC_Timecode ***************************************
*
*   NAME
*       MUIC_Timecode
*
*   SUPERCLASS
*       Group.mui
*
*   DESCRIPTION
*       Display and edit a signed 64-bit time position using native fields.
*       The application supplies the position and owns its timebase.
*       The class neither measures time nor controls playback.
*
*   NOTES
*       Call methods from the owning Application task. The unit and field
*       format are fixed at construction. Use SetState to change the value,
*       bounds, frame rate or input policy atomically. Use GetValue to read
*       the complete committed value; it cannot fit in a pc-i386 tag datum.
*       Private children belong to the class. Do not add, remove, dispose,
*       or directly change their attributes.
*
*       Enter commits all edited fields. A colon (or period before the
*       millisecond field) moves to the next field; Tab follows the native
*       cycle chain. Up/Down and the wheel step a field from the committed
*       position, discarding uncommitted text. Escape cancels an edit when
*       delivered to the field; window-level key actions retain precedence.
*       A successful application update discards pending edits, even when
*       the value is unchanged. ReadOnly prevents user changes, not updates
*       by the application. Fields remain enabled for focus, text selection
*       and copying unless disabled separately. No drop-frame timecode is
*       implemented.
*
*       ChangeSerial is an ordinary native notification attribute. During
*       notification, getters are valid, but mutators return FALSE. As for
*       other Zune event handlers, do not dispose the source or change event
*       handler membership synchronously from its notification callback.
*
*/

/****** Timecode.mcc/MUIA_Timecode_Unit ***********************************
*
*   NAME
*       MUIA_Timecode_Unit -- [I.G], ULONG
*
*   FUNCTION
*       Select milliseconds (default) or frame indexes at construction.
*       The stored integer is never reinterpreted or converted implicitly.
*       To change units, create another object and supply a converted value.
*
*/

/****** Timecode.mcc/MUIA_Timecode_Format *********************************
*
*   NAME
*       MUIA_Timecode_Format -- [I.G], ULONG
*
*   FUNCTION
*       Select Segmented (default) or Raw at construction. Segmented
*       milliseconds use HH:MM:SS.mmm; segmented frames use HH:MM:SS:FF
*       (three frame digits when the nominal rate exceeds 100). Hours do
*       not wrap at midnight. Raw displays a signed frame index and is
*       supported only in frame units. Invalid choices fail construction.
*
*/

/****** Timecode.mcc/MUIA_Timecode_InitialState ***************************
*
*   NAME
*       MUIA_Timecode_InitialState -- [I..], const struct TimecodeState *
*
*   FUNCTION
*       Copy the complete initial state synchronously. An omitted or NULL
*       pointer selects value zero, range 0 through 9223372036854775807,
*       rate 25/1, and editable nonnegative input. Invalid state fails
*       construction. The caller retains ownership of its structure.
*
*       Minimum <= Value <= Maximum. Negative bounds require AllowNegative.
*       Flags may contain AllowNegative and ReadOnly only. A positive frame
*       rate is required; rounding numerator/denominator to the nearest
*       integer (ties upward) must yield 1 through 999. Non-drop-frame
*       labels use that nominal radix, not elapsed wall-clock time.
*
*/

/****** Timecode.mcc/MUIA_Timecode_ChangeSerial ***************************
*
*   NAME
*       MUIA_Timecode_ChangeSerial -- [..G], ULONG
*
*   FUNCTION
*       Read the change serial, initially zero. The serial increments modulo
*       2^32 for each changed committed value, including silent updates.
*       Notify on MUIV_EveryTime to observe notifying changes. Read the
*       committed position with GetValue or GetState from the callback.
*       Identical values and metadata-only updates do not notify.
*
*/

/* Return the count of owned input fields for the fixed presentation. */
static ULONG Timecode_FieldCount(const struct Timecode_DATA *data)
{
    return data->format == MUIV_Timecode_Format_Raw ? 1 : TIMECODE_FIELDS;
}

/* Render the complete committed position into child-owned text buffers.
 * No child notification escapes this refresh. */
static void Timecode_Refresh(struct Timecode_DATA *data)
{
    char text[TIMECODE_FIELDS][TIMECODE_BUFSIZE];
    ULONG i;

    Timecode_Format(data->state.Value, Timecode_Radix(&data->state, data->unit),
        data->format == MUIV_Timecode_Format_Raw, text);
    for (i = 0; i < Timecode_FieldCount(data); i++)
    {
        SetAttrs(data->fields[i], MUIA_NoNotify, TRUE,
            MUIA_String_NoInput, (IPTR)((data->state.Flags & MUIF_Timecode_ReadOnly) != 0),
            MUIA_String_Contents, (IPTR)text[i], TAG_DONE);
    }
}

/* Install a validated state before notifying. The stack tag list is private;
 * call Group directly to publish the serial without forwarding to children.
 * Reject recursive mutation during synchronous application notification. */
static BOOL Timecode_Apply(Class *cl, Object *obj, struct Timecode_DATA *data,
    const struct TimecodeState *state, BOOL notify)
{
    BOOL changed;

    if (data->notifying || !Timecode_ValidState(state, data->unit))
        return FALSE;
    changed = data->state.Value != state->Value;
    data->state = *state;
    Timecode_Refresh(data);
    if (changed)
    {
        data->serial++;
        if (notify)
        {
            struct TagItem tags[] = {
                { MUIA_Group_Forward, FALSE },
                { MUIA_Timecode_ChangeSerial, data->serial },
                { TAG_DONE, 0 }
            };
            struct opSet msg = { OM_SET, tags, NULL };
            data->notifying = TRUE;
            DoSuperMethodA(cl, obj, (Msg)&msg);
            data->notifying = FALSE;
        }
    }
    return TRUE;
}

/* The disabled state includes disabled ancestors through the native Area
 * contract. Programmatic state methods deliberately do not use this test. */
static BOOL Timecode_CanEdit(Object *obj, const struct Timecode_DATA *data)
{
    IPTR disabled = FALSE;
    get(obj, MUIA_Disabled, &disabled);
    return !disabled && !data->notifying &&
        !(data->state.Flags & MUIF_Timecode_ReadOnly);
}

/* Allocate one native String subclass, initialize its owner before adding it,
 * and transfer ownership to the group only after successful creation. */
static Object *Timecode_NewField(Object *owner, struct Timecode_DATA *data,
    ULONG index)
{
    struct TimecodeField_DATA *fieldData;
    Object *field;
    ULONG columns = index == 0 ?
        (data->format == MUIV_Timecode_Format_Raw ? 20 :
            (data->unit == MUIV_Timecode_Unit_Milliseconds ? 14 : 17)) :
        (index == 3 ? 3 : 2);
    ULONG capacity = index == 0 ? TIMECODE_BUFSIZE : columns + 1;

    field = NewObject(timecode_field_mcc->mcc_Class, NULL,
        MUIA_Frame, MUIV_Frame_String,
        MUIA_CycleChain, TRUE,
        MUIA_String_MaxLen, capacity,
        MUIA_String_Columns, columns,
        MUIA_String_Format, MUIV_String_Format_Right,
        MUIA_String_Accept, (IPTR)(index == 0 ? "-0123456789" : "0123456789"),
        MUIA_String_StayActive, TRUE,
        TAG_DONE);
    if (!field)
        return NULL;
    fieldData = INST_DATA(timecode_field_mcc->mcc_Class, field);
    fieldData->owner = owner;
    fieldData->ownerData = data;
    fieldData->index = index;
    fieldData->columns = columns;
    fieldData->registered = FALSE;
    fieldData->handler = (struct MUI_EventHandlerNode){ 0 };
    data->fields[index] = field;
    DoMethod(owner, OM_ADDMEMBER, (IPTR)field);
    return field;
}

/* Construct a native text separator. The group owns it after attachment. */
static BOOL Timecode_AddText(Object *owner, CONST_STRPTR text)
{
    Object *label = MUI_NewObject(MUIC_Text,
        MUIA_Text_Contents, (IPTR)text,
        MUIA_Text_SetMin, TRUE,
        MUIA_Text_SetMax, TRUE,
        TAG_DONE);
    if (!label)
        return FALSE;
    DoMethod(owner, OM_ADDMEMBER, (IPTR)label);
    return TRUE;
}

/* Validate configuration before creating anything. Attach only successfully
 * created children; Group disposal owns all attached children on failure. */
IPTR Timecode__OM_NEW(Class *cl, Object *obj, struct opSet *msg)
{
    struct TimecodeState initial = { 0, 0, TIMECODE_MAX, 25, 1, 0 };
    const struct TimecodeState *supplied;
    struct Timecode_DATA *data;
    struct TagItem *copy = NULL, *cursor, *tag;
    ULONG unit, format, i;

    unit = GetTagData(MUIA_Timecode_Unit, MUIV_Timecode_Unit_Milliseconds,
        msg->ops_AttrList);
    format = GetTagData(MUIA_Timecode_Format, MUIV_Timecode_Format_Segmented,
        msg->ops_AttrList);
    supplied = (const struct TimecodeState *)GetTagData(MUIA_Timecode_InitialState,
        0, msg->ops_AttrList);
    if (supplied)
        initial = *supplied;
    if (!Timecode_ValidState(&initial, unit) ||
        (format != MUIV_Timecode_Format_Segmented &&
         (format != MUIV_Timecode_Format_Raw || unit != MUIV_Timecode_Unit_Frames)))
        return 0;
    cursor = msg->ops_AttrList;
    while ((tag = NextTagItem(&cursor)))
        if (tag->ti_Tag == MUIA_Group_Child)
            return 0;
    if (msg->ops_AttrList)
    {
        copy = CloneTagItems(msg->ops_AttrList);
        if (!copy)
            return 0;
    }
    cursor = copy;
    while ((tag = NextTagItem(&cursor)))
    {
        switch (tag->ti_Tag)
        {
            case MUIA_Group_Horiz:
            case MUIA_Group_Columns:
            case MUIA_Group_Rows:
            case MUIA_Group_PageMode:
            case MUIA_Timecode_Unit:
            case MUIA_Timecode_Format:
            case MUIA_Timecode_InitialState:
            case MUIA_Timecode_ChangeSerial:
                tag->ti_Tag = TAG_IGNORE;
                break;
        }
    }
    obj = (Object *)DoSuperNewTags(cl, obj, NULL,
        MUIA_Group_Horiz, TRUE,
        MUIA_Group_SameHeight, TRUE,
        MUIA_Group_HorizSpacing, 2,
        TAG_MORE, (IPTR)copy);
    if (copy)
        FreeTagItems(copy);
    if (!obj)
        return 0;

    data = INST_DATA(cl, obj);
    data->unit = unit;
    data->format = format;
    data->state = initial;
    data->serial = 0;
    data->notifying = FALSE;
    for (i = 0; i < Timecode_FieldCount(data); i++)
    {
        if (i && !Timecode_AddText(obj, (i == 3 &&
            unit == MUIV_Timecode_Unit_Milliseconds) ? "." : ":"))
            goto failed;
        if (!Timecode_NewField(obj, data, i))
            goto failed;
    }
    if (format == MUIV_Timecode_Format_Raw && !Timecode_AddText(obj, "frames"))
        goto failed;
    Timecode_Refresh(data);
    return (IPTR)obj;

failed:
    CoerceMethod(cl, obj, OM_DISPOSE);
    return 0;
}

/* Forward ordinary native attributes using a private copy. The class's
 * construction-only and read-only attributes cannot generate forged events. */
IPTR Timecode__OM_SET(Class *cl, Object *obj, struct opSet *msg)
{
    struct opSet forwarded = *msg;
    struct TagItem *copy, *cursor, *tag;
    IPTR result;

    if (!msg->ops_AttrList)
        return DoSuperMethodA(cl, obj, (Msg)msg);
    copy = CloneTagItems(msg->ops_AttrList);
    if (!copy)
        return 0;
    cursor = copy;
    while ((tag = NextTagItem(&cursor)))
    {
        switch (tag->ti_Tag)
        {
            case MUIA_Timecode_Unit:
            case MUIA_Timecode_Format:
            case MUIA_Timecode_InitialState:
            case MUIA_Timecode_ChangeSerial:
            case MUIA_Group_Columns:
            case MUIA_Group_Rows:
            case MUIA_Group_PageMode:
            case MUIA_Group_Child:
                tag->ti_Tag = TAG_IGNORE;
                break;
        }
    }
    forwarded.ops_AttrList = copy;
    result = DoSuperMethodA(cl, obj, (Msg)&forwarded);
    FreeTagItems(copy);
    return result;
}

/* Return scalar configuration and serial. The 64-bit state uses copy methods. */
IPTR Timecode__OM_GET(Class *cl, Object *obj, struct opGet *msg)
{
    struct Timecode_DATA *data = INST_DATA(cl, obj);
    switch (msg->opg_AttrID)
    {
        case MUIA_Timecode_Unit: *msg->opg_Storage = data->unit; return TRUE;
        case MUIA_Timecode_Format: *msg->opg_Storage = data->format; return TRUE;
        case MUIA_Timecode_ChangeSerial: *msg->opg_Storage = data->serial; return TRUE;
    }
    return DoSuperMethodA(cl, obj, (Msg)msg);
}

/****** Timecode.mcc/MUIM_Timecode_SetState *******************************
*
*   NAME
*       MUIM_Timecode_SetState -- Replace the committed state.
*
*   SYNOPSIS
*       BOOL ok = DoMethod(obj, MUIM_Timecode_SetState, (IPTR)&state, TRUE);
*
*   INPUTS
*       State - Pointer to one readable native struct TimecodeState.
*       Notify - TRUE to notify on a changed value, FALSE for a silent update.
*
*   RESULT
*       TRUE on success; FALSE for NULL, invalid state, or recursive mutation
*       during notification. On failure, committed state and edits are
*       unchanged. On success, pending edits are discarded. No pointer is
*       retained. The value is not converted when the frame rate changes.
*
*/
IPTR Timecode__MUIM_Timecode_SetState(Class *cl, Object *obj,
    struct MUIP_Timecode_SetState *msg)
{
    struct Timecode_DATA *data = INST_DATA(cl, obj);
    struct TimecodeState next;
    if (!msg->State)
        return FALSE;
    next = *msg->State;
    return Timecode_Apply(cl, obj, data, &next, msg->Notify != 0);
}

/****** Timecode.mcc/MUIM_Timecode_GetState *******************************
*
*   NAME
*       MUIM_Timecode_GetState -- Copy the complete committed state.
*
*   SYNOPSIS
*       BOOL ok = DoMethod(obj, MUIM_Timecode_GetState, (IPTR)&state);
*
*   INPUTS
*       State - Pointer to writable, aligned native struct TimecodeState.
*
*   RESULT
*       TRUE after copying, FALSE for NULL. No pointer is retained.
*
*/
IPTR Timecode__MUIM_Timecode_GetState(Class *cl, Object *obj,
    struct MUIP_Timecode_GetState *msg)
{
    struct Timecode_DATA *data = INST_DATA(cl, obj);
    if (!msg->State)
        return FALSE;
    *msg->State = data->state;
    return TRUE;
}

/****** Timecode.mcc/MUIM_Timecode_SetValue *******************************
*
*   NAME
*       MUIM_Timecode_SetValue -- Set the committed position.
*
*   SYNOPSIS
*       BOOL ok = DoMethod(obj, MUIM_Timecode_SetValue, (IPTR)&value, TRUE);
*
*   INPUTS
*       Value - Pointer to one readable, aligned QUAD in the object's unit.
*       Notify - TRUE for notifying updates, FALSE for silent updates.
*
*   RESULT
*       TRUE on success, FALSE for NULL, out-of-range value, or recursive
*       mutation. Bounds and all other configuration are preserved.
*       An accepted call discards pending edits. No pointer is retained.
*
*/
IPTR Timecode__MUIM_Timecode_SetValue(Class *cl, Object *obj,
    struct MUIP_Timecode_SetValue *msg)
{
    struct Timecode_DATA *data = INST_DATA(cl, obj);
    struct TimecodeState next = data->state;
    if (!msg->Value)
        return FALSE;
    next.Value = *msg->Value;
    return Timecode_Apply(cl, obj, data, &next, msg->Notify != 0);
}

/****** Timecode.mcc/MUIM_Timecode_GetValue *******************************
*
*   NAME
*       MUIM_Timecode_GetValue -- Copy the committed position.
*
*   SYNOPSIS
*       BOOL ok = DoMethod(obj, MUIM_Timecode_GetValue, (IPTR)&value);
*
*   INPUTS
*       Value - Pointer to one writable, aligned QUAD.
*
*   RESULT
*       TRUE after copying, FALSE for NULL. The stored unit is unchanged.
*
*/
IPTR Timecode__MUIM_Timecode_GetValue(Class *cl, Object *obj,
    struct MUIP_Timecode_GetValue *msg)
{
    struct Timecode_DATA *data = INST_DATA(cl, obj);
    if (!msg->Value)
        return FALSE;
    *msg->Value = data->state.Value;
    return TRUE;
}

/****** Timecode.mcc/MUIM_Timecode_Commit *********************************
*
*   NAME
*       MUIM_Timecode_Commit -- Validate and commit all edited fields.
*
*   SYNOPSIS
*       BOOL ok = DoMethod(obj, MUIM_Timecode_Commit);
*
*   RESULT
*       TRUE on valid input, including an unchanged value. FALSE for disabled
*       or read-only input, recursive mutation, or invalid text/range. Invalid
*       editable text is replaced by the previous committed position. No
*       notification is emitted on failure.
*
*/
IPTR Timecode__MUIM_Timecode_Commit(Class *cl, Object *obj,
    struct MUIP_Timecode_Commit *msg)
{
    struct Timecode_DATA *data = INST_DATA(cl, obj);
    const char *fields[TIMECODE_FIELDS] = { NULL, NULL, NULL, NULL };
    struct TimecodeState next = data->state;
    ULONG i;

    (void)msg;
    if (!Timecode_CanEdit(obj, data))
        return FALSE;
    for (i = 0; i < Timecode_FieldCount(data); i++)
        get(data->fields[i], MUIA_String_Contents, &fields[i]);
    if (!Timecode_Parse(fields, Timecode_Radix(&next, data->unit),
        data->format == MUIV_Timecode_Format_Raw, &next.Value) ||
        !Timecode_Apply(cl, obj, data, &next, TRUE))
    {
        Timecode_Refresh(data);
        return FALSE;
    }
    return TRUE;
}

/****** Timecode.mcc/MUIM_Timecode_Cancel *********************************
*
*   NAME
*       MUIM_Timecode_Cancel -- Discard all uncommitted edits.
*
*   SYNOPSIS
*       BOOL ok = DoMethod(obj, MUIM_Timecode_Cancel);
*
*   RESULT
*       TRUE after restoring the committed text. FALSE during notification.
*       The stored value and serial do not change; no notification is sent.
*
*/
IPTR Timecode__MUIM_Timecode_Cancel(Class *cl, Object *obj,
    struct MUIP_Timecode_Cancel *msg)
{
    struct Timecode_DATA *data = INST_DATA(cl, obj);
    (void)msg;
    if (data->notifying)
        return FALSE;
    Timecode_Refresh(data);
    return TRUE;
}

/* Register a higher-priority handler on the actual String field. Zune
 * delivers active-object handlers before parent handlers; the native String
 * handler remains responsible for ordinary typing and focus. */
IPTR TimecodeField__MUIM_Setup(Class *cl, Object *obj, struct MUIP_Setup *msg)
{
    struct TimecodeField_DATA *data = INST_DATA(cl, obj);
    if (!DoSuperMethodA(cl, obj, (Msg)msg))
        return FALSE;
    data->handler.ehn_Events = IDCMP_RAWKEY;
    data->handler.ehn_Priority = 1;
    data->handler.ehn_Flags = MUI_EHF_GUIMODE;
    data->handler.ehn_Object = obj;
    data->handler.ehn_Class = cl;
    DoMethod(_win(obj), MUIM_Window_AddEventHandler, (IPTR)&data->handler);
    data->registered = TRUE;
    return TRUE;
}

/* Unlink the exact node before the native String cleanup removes its node. */
IPTR TimecodeField__MUIM_Cleanup(Class *cl, Object *obj, struct MUIP_Cleanup *msg)
{
    struct TimecodeField_DATA *data = INST_DATA(cl, obj);
    if (data->registered)
    {
        DoMethod(_win(obj), MUIM_Window_RemEventHandler, (IPTR)&data->handler);
        data->registered = FALSE;
    }
    return DoSuperMethodA(cl, obj, (Msg)msg);
}

/* Reserve a proportional-font-safe field width while retaining the native
 * String frame and height. The first field can absorb extra horizontal space. */
IPTR TimecodeField__MUIM_AskMinMax(Class *cl, Object *obj,
    struct MUIP_AskMinMax *msg)
{
    struct TimecodeField_DATA *data = INST_DATA(cl, obj);
    IPTR result = DoSuperMethodA(cl, obj, (Msg)msg);

    if (result && data->columns > 0)
    {
        struct RastPort rp;
        LONG widest = 0, extra, i;
        const char digits[] = "0123456789-";

        InitRastPort(&rp);
        SetFont(&rp, _font(obj));
        for (i = 0; i < 11; i++)
        {
            LONG width = TextLength(&rp, (STRPTR)&digits[i], 1);
            if (width > widest)
                widest = width;
        }
        extra = (widest - _font(obj)->tf_XSize) * (LONG)data->columns;
        if (extra > 0)
        {
            LONG minimum = (LONG)msg->MinMaxInfo->MinWidth + extra;
            LONG preferred = (LONG)msg->MinMaxInfo->DefWidth + extra;
            LONG maximum = (LONG)msg->MinMaxInfo->MaxWidth + extra;
            msg->MinMaxInfo->MinWidth = minimum > MUI_MAXMAX ? MUI_MAXMAX : minimum;
            msg->MinMaxInfo->DefWidth = preferred > MUI_MAXMAX ? MUI_MAXMAX : preferred;
            msg->MinMaxInfo->MaxWidth = maximum > MUI_MAXMAX ? MUI_MAXMAX : maximum;
        }
    }
    if (result && data->index == 0)
        msg->MinMaxInfo->MaxWidth = MUI_MAXMAX;
    return result;
}

/* Translate the borrowed raw key using the native keymap, not a hard-coded
 * US keyboard position. Only single-byte colon/period results are used. */
static BOOL Timecode_IsSeparator(const struct IntuiMessage *msg, BOOL period)
{
    struct InputEvent event = { 0 };
    char code[4];
    LONG count;

    if (!msg->IAddress)
        return FALSE;
    event.ie_Class = IECLASS_RAWKEY;
    event.ie_Code = msg->Code;
    event.ie_Qualifier = msg->Qualifier;
    /* Window.mui supplies a borrowed ULONG dead-key payload. */
    event.ie_EventAddress = (APTR)(IPTR)*(ULONG *)msg->IAddress;
    count = MapRawKey(&event, code, sizeof(code), NULL);
    return count == 1 && (code[0] == ':' || (period && code[0] == '.'));
}

/* Handle only Timecode-specific input. A zero return lets the separate
 * native String handler perform ordinary editing. Wheel input is confined
 * to the field under the pointer. */
IPTR TimecodeField__MUIM_HandleEvent(Class *cl, Object *obj,
    struct MUIP_HandleEvent *msg)
{
    struct TimecodeField_DATA *field = INST_DATA(cl, obj);
    struct Timecode_DATA *data = field->ownerData;
    struct IntuiMessage *input = msg->imsg;
    IPTR active = 0, disabled = FALSE;
    BOOL wheel;

    if (!input || input->Class != IDCMP_RAWKEY || (input->Code & IECODE_UP_PREFIX))
        return 0;
    get(obj, MUIA_Disabled, &disabled);
    if (disabled)
        return 0;
    get(_win(obj), MUIA_Window_ActiveObject, &active);
    wheel = input->Code == RAWKEY_NM_WHEEL_UP || input->Code == RAWKEY_NM_WHEEL_DOWN;
    if (wheel)
    {
        if (input->MouseX < _left(obj) || input->MouseX > _right(obj) ||
            input->MouseY < _top(obj) || input->MouseY > _bottom(obj))
            return 0;
    }
    else if (active != (IPTR)obj)
        return 0;

    if (msg->muikey == MUIKEY_PRESS || input->Code == RAWKEY_RETURN ||
        input->Code == RAWKEY_KP_ENTER)
    {
        /* Do not fall through to String's LONG conversion, even in ReadOnly. */
        if (Timecode_CanEdit(field->owner, data))
            DoMethod(field->owner, MUIM_Timecode_Commit);
        return MUI_EventHandlerRC_Eat;
    }
    if (!Timecode_CanEdit(field->owner, data))
        return 0;
    if (wheel || msg->muikey == MUIKEY_UP || msg->muikey == MUIKEY_DOWN ||
        input->Code == RAWKEY_UP || input->Code == RAWKEY_DOWN)
    {
        BOOL increase = wheel ? input->Code == RAWKEY_NM_WHEEL_UP :
            (input->Code == RAWKEY_UP ||
                (input->Code != RAWKEY_DOWN && msg->muikey == MUIKEY_UP));
        QUAD value = Timecode_Step(&data->state, Timecode_Radix(&data->state, data->unit),
            data->format == MUIV_Timecode_Format_Raw, field->index, increase);
        DoMethod(field->owner, MUIM_Timecode_SetValue, (IPTR)&value, TRUE);
        return MUI_EventHandlerRC_Eat;
    }
    if (input->Code == RAWKEY_ESCAPE && msg->muikey != MUIKEY_WINDOW_CLOSE)
    {
        DoMethod(field->owner, MUIM_Timecode_Cancel);
        return MUI_EventHandlerRC_Eat;
    }
    if (data->format == MUIV_Timecode_Format_Segmented &&
        Timecode_IsSeparator(input, field->index == 2 &&
            data->unit == MUIV_Timecode_Unit_Milliseconds))
    {
        ULONG next = (field->index + 1) % TIMECODE_FIELDS;
        set(_win(obj), MUIA_Window_ActiveObject, (IPTR)data->fields[next]);
        return MUI_EventHandlerRC_Eat;
    }
    return 0;
}
