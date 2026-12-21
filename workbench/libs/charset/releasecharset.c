/*
    Copyright (C) 2026, The AROS Development Team. All rights reserved.
*/

#include <aros/debug.h>
#include <proto/exec.h>

#include "charset_intern.h"

/*****************************************************************************

    NAME */
#include <proto/charset.h>

        AROS_LH1(void, ReleaseCharset,

/*  SYNOPSIS */
        AROS_LHA(const struct CharsetInfo *, charset, A0),

/*  LOCATION */
        struct CharsetBase_intern *, CharsetBase, 7, Charset)

/*  FUNCTION
        Give back a character set from ObtainCharset() or
        ObtainCharsetMIB(). Its tables must not be used afterwards.

        A set nobody uses stays loaded until memory runs low or the library
        is expunged.

    INPUTS
        charset - the character set, or NULL

    SEE ALSO
        ObtainCharset(), ObtainCharsetMIB()

*****************************************************************************/
{
    AROS_LIBFUNC_INIT

    struct CharsetEntry *ce;

    if(!charset)
        return;
    ce = CHARSET_ENTRY(charset);
    ObtainSemaphore(&CharsetBase->cb_Lock);
    if(ce->ce_Users)
        ce->ce_Users--;
    else
        D(bug("[charset] ReleaseCharset(%s): not obtained\n", charset->ci_Name));
    ReleaseSemaphore(&CharsetBase->cb_Lock);

    AROS_LIBFUNC_EXIT
}
