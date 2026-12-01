/*
    Copyright (C) 2026, The AROS Development Team. All rights reserved.

    Desc: The <ctype.h> functions for the linklib, used when the inlines
          cannot be (a function pointer, C++, -fno-inline ...). posixc's
          versions follow the calling thread's locale (uselocale()); the
          program links them in place of stdc's, which only know the
          global locale, so this file defines exactly the functions
          stdc's ctype.c does.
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
    return (unsigned)c <= 255 ? __ctype_toupper_of(c) : c;
}

int tolower(int c)
{
    return (unsigned)c <= 255 ? __ctype_tolower_of(c) : c;
}

int isascii(int c)
{
    return (c & ~0x7F) == 0;
}

int toascii(int c)
{
    return (c & 0x7F);
}
