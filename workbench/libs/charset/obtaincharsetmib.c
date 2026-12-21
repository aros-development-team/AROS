/*
    Copyright (C) 2026, The AROS Development Team. All rights reserved.
*/

#include <proto/exec.h>
#include <string.h>

#include "charset_intern.h"

/*****************************************************************************

    NAME */
#include <proto/charset.h>

        AROS_LH1(const struct CharsetInfo *, ObtainCharsetMIB,

/*  SYNOPSIS */
        AROS_LHA(ULONG, mibenum, D0),

/*  LOCATION */
        struct CharsetBase_intern *, CharsetBase, 6, Charset)

/*  FUNCTION
        Get the tables of a character set by its IANA MIBenum (as catalogs
        and locale.library's loc_CodeSet name it). See ObtainCharset().

    INPUTS
        mibenum - the character set's MIBenum

    RESULT
        The character set, read only, or NULL if it is unknown or cannot be
        read. Pass it to ReleaseCharset() when done with it.

    SEE ALSO
        ObtainCharset(), ReleaseCharset()

*****************************************************************************/
{
    AROS_LIBFUNC_INIT

    struct CharsetEntry *ce;
    struct CharsetRequest req;

    if(!mibenum)
        return NULL;

    ObtainSemaphore(&CharsetBase->cb_Lock);
    if((ce = Charset_FindLoaded(CharsetBase, NULL, mibenum)))
        ce->ce_Users++;
    ReleaseSemaphore(&CharsetBase->cb_Lock);
    if(ce)
        return &ce->ce_Info;

    memset(&req, 0, sizeof(req));
    req.cr_Type = CRQ_MIB;
    req.cr_MIBenum = mibenum;
    if(!Charset_Request(CharsetBase, &req))
        return NULL;
    return req.cr_Result;

    AROS_LIBFUNC_EXIT
}
