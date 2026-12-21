/*
    Copyright (C) 2026, The AROS Development Team. All rights reserved.

    Private: nl_langinfo() for a given locale object.
*/
#ifndef ___LANGINFO_H
#define ___LANGINFO_H

#include <langinfo.h>
#include <aros/types/locale_s.h>

const char *__posixc_langinfo(nl_item item, const struct __locale *loc);

#endif
