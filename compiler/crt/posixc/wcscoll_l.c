/*
    Copyright (C) 2025-2026, The AROS Development Team. All rights reserved.

    POSIX.1-2008 function wcscoll_l.
*/

#include <locale.h>

#include "__locale.h"

/*****************************************************************************

    NAME */
#include <wchar.h>

  int wcscoll_l(

/*  SYNOPSIS */
      const wchar_t *ws1,
      const wchar_t *ws2,
      locale_t locale)
 
/*  FUNCTION


    INPUTS

    RESULT

    NOTES

    EXAMPLE

    BUGS

    SEE ALSO

    INTERNALS

******************************************************************************/
{
    static int warned;

    __lc_collate_notice((locale == LC_GLOBAL_LOCALE || !locale) ? __stdc_globallocale() : locale,
                        &warned, "wcscoll_l");
    return wcscoll(ws1, ws2);
}
