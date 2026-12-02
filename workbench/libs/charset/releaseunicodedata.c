/*
    Copyright (C) 2026, The AROS Development Team. All rights reserved.
*/

#include <aros/debug.h>
#include <proto/exec.h>

#include "charset_intern.h"

/*****************************************************************************

    NAME */
#include <proto/charset.h>

        AROS_LH1(void, ReleaseUnicodeData,

/*  SYNOPSIS */
        AROS_LHA(const struct UnicodeData *, data, A0),

/*  LOCATION */
        struct CharsetBase_intern *, CharsetBase, 9, Charset)

/*  FUNCTION
        Give back the tables from ObtainUnicodeData(). They must not be
        used afterwards.

    INPUTS
        data - the tables, or NULL

    SEE ALSO
        ObtainUnicodeData()

*****************************************************************************/
{
    AROS_LIBFUNC_INIT

    if(!data)
        return;
    ObtainSemaphore(&CharsetBase->cb_Lock);
    if(CharsetBase->cb_UnicodeUsers)
        CharsetBase->cb_UnicodeUsers--;
    else
        D(bug("[charset] ReleaseUnicodeData(): not obtained\n"));
    ReleaseSemaphore(&CharsetBase->cb_Lock);

    AROS_LIBFUNC_EXIT
}
