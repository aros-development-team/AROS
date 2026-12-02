/*
    Copyright (C) 2026, The AROS Development Team. All rights reserved.
*/

#include <proto/exec.h>
#include <string.h>

#include "charset_intern.h"

/*****************************************************************************

    NAME */
#include <proto/charset.h>

        AROS_LH4(ULONG, LanguageCharset,

/*  SYNOPSIS */
        AROS_LHA(CONST_STRPTR, language, A0),
        AROS_LHA(ULONG *,      mibenum,  A1),
        AROS_LHA(STRPTR,       name,     A2),
        AROS_LHA(ULONG,        namesize, D0),

/*  LOCATION */
        struct CharsetBase_intern *, CharsetBase, 10, Charset)

/*  FUNCTION
        Find the character set of a language in ENV:Sys/charsets.prefs
        (see <prefs/charsets.h>): the language's own entry, else the
        file's default entry.

        This is the codeset of the strings the language's driver provides
        and of its catalogs. The file is read on every call, so changes to
        it take effect at once. This may be called from a task as well as
        a process.

    INPUTS
        language - the language driver's name, as in LOCALE:Languages
                   ("polski" or "polski.language"), compared case
                   insensitively; NULL for the default entry only
        mibenum  - receives the entry's IANA MIBenum (0 if it has none)
        name     - receives the entry's codeset name ("" if it has none),
                   or NULL
        namesize - size of the name buffer

    RESULT
        LCS_LANGUAGE for the language's own entry, LCS_DEFAULT for the
        default entry, LCS_NONE if neither exists (*mibenum and name are
        then unchanged).

    NOTES
        locale.library sets loc_CodeSet from this.

*****************************************************************************/
{
    AROS_LIBFUNC_INIT

    struct CharsetRequest req;
    char buf[CHARSET_PREFS_NAMELEN];

    if(!mibenum)
        return LCS_NONE;

    memset(&req, 0, sizeof(req));
    req.cr_Type = CRQ_LANGUAGE;
    req.cr_Name = language;
    req.cr_Buffer = buf;
    req.cr_BufSize = sizeof(buf);
    if(!Charset_Request(CharsetBase, &req) || req.cr_Return == LCS_NONE)
        return LCS_NONE;

    *mibenum = req.cr_MIBenum;
    if(name && namesize) {
        strncpy(name, buf, namesize - 1);
        name[namesize - 1] = '\0';
    }
    return req.cr_Return;

    AROS_LIBFUNC_EXIT
}
