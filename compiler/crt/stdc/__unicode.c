/*
    Copyright (C) 2026, The AROS Development Team. All rights reserved.

    The Unicode classification and case mapping tables: the ASCII part,
    which is all the C/POSIX locale classifies, is built in; the full
    tables come from charset.library (see __uni_load() in __encoding.c).
*/

#define STDC_NOINLINE_WCTYPE
#include <wctype.h>

#include "__stdc_intbase.h"
#include "__locale.h"

#define P_      (_WCTYPE_PRINT | _WCTYPE_GRAPH | _WCTYPE_PUNCT)

/* The classes of ASCII, by the same rules genctbl applies to all of
   Unicode */
static const struct __uni_range __uni_ascii_class[] = {
    { 0x00, 0x08, _WCTYPE_CNTRL },
    { 0x09, 0x09, _WCTYPE_CNTRL | _WCTYPE_SPACE | _WCTYPE_BLANK },
    { 0x0A, 0x0D, _WCTYPE_CNTRL | _WCTYPE_SPACE },
    { 0x0E, 0x1F, _WCTYPE_CNTRL },
    { 0x20, 0x20, _WCTYPE_PRINT | _WCTYPE_SPACE | _WCTYPE_BLANK },
    { 0x21, 0x2F, P_ },
    { 0x30, 0x39, _WCTYPE_PRINT | _WCTYPE_GRAPH | _WCTYPE_DIGIT | _WCTYPE_XDIGIT },
    { 0x3A, 0x40, P_ },
    { 0x41, 0x46, _WCTYPE_PRINT | _WCTYPE_GRAPH | _WCTYPE_ALPHA | _WCTYPE_UPPER | _WCTYPE_XDIGIT },
    { 0x47, 0x5A, _WCTYPE_PRINT | _WCTYPE_GRAPH | _WCTYPE_ALPHA | _WCTYPE_UPPER },
    { 0x5B, 0x60, P_ },
    { 0x61, 0x66, _WCTYPE_PRINT | _WCTYPE_GRAPH | _WCTYPE_ALPHA | _WCTYPE_LOWER | _WCTYPE_XDIGIT },
    { 0x67, 0x7A, _WCTYPE_PRINT | _WCTYPE_GRAPH | _WCTYPE_ALPHA | _WCTYPE_LOWER },
    { 0x7B, 0x7E, P_ },
    { 0x7F, 0x7F, _WCTYPE_CNTRL },
};

static const struct __uni_casemap __uni_ascii_toupper[] = { { 'a', 'A' - 'a', 26, 1, 0 } };
static const struct __uni_casemap __uni_ascii_tolower[] = { { 'A', 'a' - 'A', 26, 1, 0 } };

const struct __unidata __uni_ascii = {
    __uni_ascii_class, sizeof(__uni_ascii_class) / sizeof(__uni_ascii_class[0]),
    __uni_ascii_toupper, 1,
    __uni_ascii_tolower, 1
};
