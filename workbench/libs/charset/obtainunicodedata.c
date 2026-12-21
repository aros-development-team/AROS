/*
    Copyright (C) 2026, The AROS Development Team. All rights reserved.
*/

#include <proto/exec.h>
#include <string.h>

#include "charset_intern.h"

/*****************************************************************************

    NAME */
#include <proto/charset.h>

        AROS_LH0(const struct UnicodeData *, ObtainUnicodeData,

/*  SYNOPSIS */

/*  LOCATION */
        struct CharsetBase_intern *, CharsetBase, 8, Charset)

/*  FUNCTION
        Get the character classes and simple case mappings of all of
        Unicode, from LOCALE:Charsets/Unicode.uctbl.

        The tables are read once and shared by every user. This may be
        called from a task as well as a process.

    RESULT
        The tables, read only, or NULL if they cannot be read. Pass them to
        ReleaseUnicodeData() when done with them.

    SEE ALSO
        ReleaseUnicodeData()

*****************************************************************************/
{
    AROS_LIBFUNC_INIT

    struct CharsetRequest req;
    BOOL loaded;

    ObtainSemaphore(&CharsetBase->cb_Lock);
    loaded = CharsetBase->cb_UnicodeMem != NULL;
    if(loaded)
        CharsetBase->cb_UnicodeUsers++;
    ReleaseSemaphore(&CharsetBase->cb_Lock);
    if(loaded)
        return &CharsetBase->cb_Unicode;

    memset(&req, 0, sizeof(req));
    req.cr_Type = CRQ_UNICODE;
    if(!Charset_Request(CharsetBase, &req))
        return NULL;
    return req.cr_Result;

    AROS_LIBFUNC_EXIT
}
