/*
    Copyright (C) 2026, The AROS Development Team. All rights reserved.
*/

#define MUIMASTER_YES_INLINE_STDARG

#include <exec/memory.h>
#include <intuition/classes.h>
#include <utility/tagitem.h>
#include <proto/alib.h>
#include <proto/exec.h>
#include <proto/intuition.h>
#include <proto/muimaster.h>

#include "status.h"

/****** Status.mcc/MUIC_Status *******************************************
*
*   NAME
*       MUIC_Status
*
*   SUPERCLASS
*       Text.mui
*
*   DESCRIPTION
*       Display the latest application message on a single line. The
*       application supplies the message and decides when to replace or
*       clear it. Status has no timer, task, message port, or provider
*       dependency. It uses the inherited text storage and rendering.
*
*   NOTES
*       The default frame and background use the current Zune theme.
*       The object can expand horizontally, and its minimum width does
*       not depend on the message. Text is shortened at the right edge
*       using the Text.mui shortening behavior available at runtime.
*       The default contents are empty. Use MUIM_Status_SetMessage for
*       plain messages; direct inherited text or formatting attributes
*       retain their Text.mui semantics and can change these defaults.
*
*   SEE ALSO
*       MUIM_Status_SetMessage, MUIA_Text_Contents, MUIA_Text_Shorten
*
*/

IPTR Status__OM_NEW(struct IClass *cl, Object *obj, struct opSet *msg)
{
    return (IPTR)DoSuperNewTags(cl, obj, NULL,
        MUIA_Frame,         MUIV_Frame_Text,
        MUIA_Background,    MUII_TextBack,
        MUIA_Text_SetMin,   FALSE,
        MUIA_Text_SetMax,   FALSE,
        MUIA_Text_SetVMax,  TRUE,
        MUIA_Text_Shorten,  MUIV_Text_Shorten_ElideRight,
        TAG_MORE,           (IPTR)msg->ops_AttrList);
}

/* The marks distinguish message types without requiring color or a locale.
 * Use Text.mui's native style and pen controls, not provider-supplied escapes. */
static CONST_STRPTR Status_Prefix(ULONG type)
{
    switch (type)
    {
    case MUIV_Status_Information:
        return (CONST_STRPTR)MUIX_L MUIX_N MUIX_PT;
    case MUIV_Status_Success:
        return (CONST_STRPTR)MUIX_L MUIX_N MUIX_PT MUIX_B "+ " MUIX_N;
    case MUIV_Status_Warning:
        return (CONST_STRPTR)MUIX_L MUIX_N MUIX_PT MUIX_B "! " MUIX_N;
    case MUIV_Status_Error:
        return (CONST_STRPTR)MUIX_L MUIX_N MUIX_PT MUIX_B "!! " MUIX_N;
    default:
        return NULL;
    }
}

/* Limit the combined source string to a representable native signed length.
 * Do not interpret controls as markup or turn a message into multiple lines.
 * ISO-8859 graphic bytes 0xa0 through 0xff are copied unchanged. */
static STRPTR Status_Contents(CONST_STRPTR prefix, CONST_STRPTR text)
{
    ULONG plen = 0, len = 0, i;
    STRPTR contents;

    if (!text || !*text)
        prefix = text = (CONST_STRPTR)"";
    while (prefix[plen])
        plen++;
    while (text[len])
    {
        if (len == 0x7ffffffeUL - plen)
            return NULL;
        len++;
    }
    contents = AllocVec(plen + len + 1, MEMF_ANY);
    if (!contents)
        return NULL;

    for (i = 0; i < plen; i++)
        contents[i] = prefix[i];
    for (i = 0; i < len; i++)
    {
        UBYTE c = (UBYTE)text[i];

        contents[plen + i] = (c < 0x20 || (c >= 0x7f && c <= 0x9f))
            ? ' ' : c;
    }
    contents[plen + len] = '\0';
    return contents;
}

/* The superclass copies Contents but does not report allocation failure
 * through OM_SET. Compare its stored source string rather than trusting
 * the return from SetAttrsA. */
static BOOL Status_Matches(Object *obj, CONST_STRPTR contents)
{
    IPTR value = 0;
    CONST_STRPTR current;

    if (!GetAttr(MUIA_Text_Contents, obj, &value) || !value)
        return FALSE;
    current = (CONST_STRPTR)value;
    while (*current && *current == *contents)
    {
        current++;
        contents++;
    }
    return *current == *contents;
}

/****** Status.mcc/MUIM_Status_SetMessage ********************************
*
*   NAME
*       MUIM_Status_SetMessage
*
*   SYNOPSIS
*       BOOL ok = DoMethod(obj, MUIM_Status_SetMessage, type, text);
*
*   FUNCTION
*       Replace the displayed message with plain text of the specified
*       type. Information has no mark; Success, Warning, and Error use
*       the distinct native-text marks +, !, and !!. No color is required.
*       A null pointer or empty string clears the message for any valid
*       type. Control bytes are replaced by spaces; graphic bytes retain
*       their original encoding. No provider data is interpreted as Zune
*       formatting instructions.
*
*   INPUTS
*       Type - MUIV_Status_Information, MUIV_Status_Success,
*              MUIV_Status_Warning, or MUIV_Status_Error.
*       Text - Readable NUL-terminated native text, or NULL. The input
*              must remain valid during this call; it is not retained.
*
*   RESULT
*       TRUE if the formatted message is already stored or has been
*       stored. FALSE for an invalid type, an unrepresentable source
*       length, allocation failure, or replacement not observed.
*       Invalid input and allocation failure preserve the previous
*       message. No update is issued for identical formatted contents.
*
*   NOTES
*       Call in the task that owns the object. As with other Zune
*       setters, do not dispose the object during synchronous
*       notifications. A notification that replaces Contents can cause
*       this method to return FALSE because the requested message is no
*       longer stored. Get MUIA_Text_Contents to inspect the inherited
*       formatted source, not a copy of the original provider string.
*
*   SEE ALSO
*       MUIC_Status, MUIA_Text_Contents
*
*/
IPTR Status__MUIM_Status_SetMessage(struct IClass *cl, Object *obj,
    struct MUIP_Status_SetMessage *msg)
{
    CONST_STRPTR prefix = Status_Prefix(msg->Type);
    STRPTR contents;
    BOOL result;

    (void)cl;
    if (!prefix)
        return FALSE;
    contents = Status_Contents(prefix, msg->Text);
    if (!contents)
        return FALSE;

    result = Status_Matches(obj, contents);
    if (!result)
    {
        struct TagItem tags[] =
        {
            { MUIA_Text_Contents, (IPTR)contents },
            { TAG_DONE, 0 }
        };

        SetAttrsA(obj, tags);
        result = Status_Matches(obj, contents);
    }
    FreeVec(contents);
    return result;
}
