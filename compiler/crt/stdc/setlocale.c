/*
    Copyright (C) 2003-2026, The AROS Development Team. All rights reserved.

    C99 function setlocale().
*/

#include <locale.h>
#include <string.h>
#include <aros/types/locale_s.h>

#include "__stdc_intbase.h"
#include "__locale.h"

/*****************************************************************************

    NAME */
#include <locale.h>

        char *setlocale(

/*  SYNOPSIS */
        int category,
        const char *locale)

/*  FUNCTION
        Sets or queries the program's global locale, as a whole (LC_ALL) or
        one category at a time.

    INPUTS
        category - the category to set or query: LC_ALL, LC_COLLATE,
                   LC_CTYPE, LC_MONETARY, LC_NUMERIC, LC_TIME or LC_MESSAGES
        locale - the locale name, "" for the locale the environment selects,
                 or NULL to query the current setting without changing it

    RESULT
        The name of the category's locale after the call, or NULL if the
        request cannot be honoured (nothing is changed then). For LC_ALL
        with categories from different locales the name has the form
        "LC_CTYPE=...;LC_NUMERIC=...;..." and is accepted back by
        setlocale(LC_ALL, ...). The string must not be modified and may be
        overwritten by the next call.

    NOTES
        Every program starts in the "C" locale and stays there until it
        calls setlocale(); the system language never changes that.

        Accepted names:
          "C", "POSIX"  The C locale: ISO-8859-1 bytes, one byte per
                        character, and the POSIX character classes (only the
                        portable character set is classified).
          "C.UTF-8"     The C conventions with UTF-8 multibyte characters
                        and the full Unicode character classes. "C.utf8" and
                        other spellings of the codeset are accepted.
          "C.<codeset>" The C conventions in another codeset: ISO-8859-1,
                        or one charset.library has a table for in
                        LOCALE:Charsets (ISO-8859-2, KOI8-R, windows-1250,
                        Amiga-1251, ...), by name, alias or spelling.
          The native locale: the language and country chosen in the Locale
                        preferences, as language_TERRITORY.codeset, e.g.
                        "pl_PL.ISO-8859-2". The codeset is the one
                        locale.library gives for the language; the same
                        language and country can be named with another
                        codeset ("pl_PL.UTF-8", "pl.UTF-8").
          LC_MESSAGES also accepts any language[_territory][.codeset] name,
          since the C runtime itself has no message data.

        "" is the native environment: the native locale (else "C"). If
        the runtime has no codec for the native codeset, LC_CTYPE stays "C"
        and the other categories still follow the preferences. (posixc's
        setlocale(), which POSIX programs use, first looks at the
        environment variables LC_ALL, LC_<category> and LANG.)

        The global locale belongs to the program and is shared by all its
        threads; setlocale() is not thread-safe, so call it before other
        threads use the locale. A thread with its own locale (posixc's
        uselocale()) does not see the global one.

    EXAMPLE
        setlocale(LC_CTYPE, "C.UTF-8");   // mbrtowc() etc. now use UTF-8

    BUGS
        The native locale's data is read the first time it is used and kept
        until stdc.library is unloaded: a later change of language, country
        or codeset in the Locale preferences is seen, other changes (such as
        the decimal point) are not. strftime()'s %c,
        %x and %X use the C locale's formats.

    SEE ALSO
        localeconv(), newlocale(), uselocale(), nl_langinfo()

    INTERNALS

******************************************************************************/
{
    return __lc_setlocale((struct StdCIntBase *)__aros_getbase_StdCBase(), category, locale);
}
