/*
    Copyright (C) 1995-2026, The AROS Development Team. All rights reserved.

    Function to format a string like printf().
*/

#include <stdio.h>
#include <stdlib.h>
#include <stdarg.h>
#include <string.h>
#ifndef AROS_NO_LIMITS_H
#       include <limits.h>
#else
#       define ULONG_MAX   4294967295UL
#endif
#include <math.h>
#include <float.h>

#include <ctype.h>
#include <wchar.h>

#ifndef STDC_STATIC
#define FULL_SPECIFIERS
#endif


/* support macros for FMTPRINTF */
#define FMTPRINTF_TYPE          char
#define FMTPRINTF_UTYPE         unsigned char
#define FMTPRINTF_WIDE          0       /* narrow (char) output */
#ifdef FULL_SPECIFIERS
#define FMTPRINTF_MB                    /* %ls/%S/%lc/%C need wctomb()/mbtowc() */
#endif
#define FMTPRINTF_STR(str)      str
#define FMTPRINTF_STRLEN(str)   strlen(str)
#ifndef STDC_STATIC
/* The decimal point of the current LC_NUMERIC */
#include "__stdc_intbase.h"
#include "__locale.h"
#define FMTPRINTF_DECIMALPOINT  __stdc_decimalpoint()
#else
extern const unsigned char *const __stdc_char_decimalpoint;
#define FMTPRINTF_DECIMALPOINT  __stdc_char_decimalpoint
#endif
#define FMTPRINTF_ISDIGIT(c)    isdigit(c)
#define FMTPRINTF_TOLOWER(c)    tolower(c)
#define FMTPRINTF_OUT(c,ctx)  do                            \
                { if((*outc)((unsigned char)(c),data)==EOF) \
                    return EOF;                             \
                  outcount++;                               \
                }while(0)

#include "fmtprintf_pre.c"

/*****************************************************************************

    NAME */

        int __vcformat (

/*  SYNOPSIS */
        void       * data,
        int       (* outc)(int, void *),
        const char * format,
        va_list      args)

/*  FUNCTION
        Format a list of arguments and call a function for each char
        to print.

    INPUTS
        data - This is passed to the user callback outc as its second argument.
        outc - Call this function for every character that should be
                emitted. The function should return EOF on error and
                > 0 otherwise.
        format - A printf() format string.
        args - A list of arguments for the format string.

    RESULT
        The number of characters written, or EOF if outc() returned EOF.

    NOTES

    EXAMPLE

    BUGS

    SEE ALSO

    INTERNALS

******************************************************************************/
{
#include "fmtprintf.c"
    return outcount;
}
