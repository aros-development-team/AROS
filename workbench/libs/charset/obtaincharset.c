/*
    Copyright (C) 2026, The AROS Development Team. All rights reserved.
*/

#include <proto/exec.h>
#include <string.h>

#include "charset_intern.h"

/*****************************************************************************

    NAME */
#include <proto/charset.h>

        AROS_LH1(const struct CharsetInfo *, ObtainCharset,

/*  SYNOPSIS */
        AROS_LHA(CONST_STRPTR, name, A0),

/*  LOCATION */
        struct CharsetBase_intern *, CharsetBase, 5, Charset)

/*  FUNCTION
        Get the tables of a character set from LOCALE:Charsets.

        The name is the set's canonical (IANA) name or one of its aliases,
        compared case insensitively and ignoring '-', '_', '.' and ' ' (so
        "iso88592" finds "ISO-8859-2").

        The tables are read once and shared by every user; the first
        lookup of a set reads it from disk. This may be called from a
        task as well as a process.

    INPUTS
        name - the character set's name

    RESULT
        The character set, read only, or NULL if it is unknown or cannot be
        read. Pass it to ReleaseCharset() when done with it.

    NOTES
        ISO-8859-1 and UTF-8 are not provided: the first is the identity
        mapping, the second an algorithm.

    SEE ALSO
        ObtainCharsetMIB(), ReleaseCharset()

*****************************************************************************/
{
    AROS_LIBFUNC_INIT

    struct CharsetEntry *ce;
    struct CharsetRequest req;

    if(!name || !*name)
        return NULL;

    ObtainSemaphore(&CharsetBase->cb_Lock);
    if((ce = Charset_FindLoaded(CharsetBase, name, 0)))
        ce->ce_Users++;
    ReleaseSemaphore(&CharsetBase->cb_Lock);
    if(ce)
        return &ce->ce_Info;

    memset(&req, 0, sizeof(req));
    req.cr_Type = CRQ_NAME;
    req.cr_Name = name;
    if(!Charset_Request(CharsetBase, &req))
        return NULL;
    return req.cr_Result;

    AROS_LIBFUNC_EXIT
}
