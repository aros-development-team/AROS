/*
    Copyright (C) 2025-2026, The AROS Development Team. All rights reserved.
    $Id$

    Desc: Stub ctype functions for inclusion in the linklib only.
		    used when inlines cannot be.

    Lang: english
*/

#define STDC_NOINLINE_CTYPE
#include <ctype.h>

int isupper(int c)
{
    return _istype(c, _ctype_upper);
}

int islower(int c)
{
    return _istype(c, _ctype_lower);
}

int isalpha(int c)
{
    return _istype(c, _ctype_alpha);
}

int isdigit(int c)
{
    return _istype(c, _ctype_digit);
}

int isxdigit(int c)
{
    return _istype(c, _ctype_xdigit);
}

int isspace(int c)
{
    return _istype(c, _ctype_space);
}

int isprint(int c)
{
    return _istype(c, _ctype_print);
}

int isgraph(int c)
{
    return _istype(c, _ctype_graph);
}

int isblank(int c)
{
    return _istype(c, _ctype_blank);
}

int iscntrl(int c)
{
    return _istype(c, _ctype_cntrl);
}

int ispunct(int c)
{
    return _istype(c, _ctype_punct);
}

int isalnum(int c)
{
    return _istype(c, _ctype_alnum);
}

int toupper(int c)
{
    if((unsigned)c <= 255)
        return __ctype_toupper_of(c);
    return c;  /* EOF or out-of-range: pass through unchanged */
}

int tolower(int c)
{
    if((unsigned)c <= 255)
        return __ctype_tolower_of(c);
    return c;
}

/* POSIX.1-2008/XSI extensions that are provided in stdc.library */
int isascii(int c)
{
    return (c & ~0x7F) == 0;
}

int toascii(int c)
{
    return (c & 0x7F);
}
