/* Copyright (C) 2026, The AROS Development Team. All rights reserved. */
#ifndef LOGVIEW_PRIVATE_H
#define LOGVIEW_PRIVATE_H
#include "logview.h"
#include <dos/datetime.h>
struct LogRow
{
    struct LogRow *next;
    struct LogViewEntry entry;
    ULONG bytes;
    BOOL pending, shown;
    char time[LEN_DATSTRING];
    char level[16];
};
struct LogView_DATA
{
    Object *list;
    struct Hook display;
    struct LogRow *head, *tail;
    ULONG count, bytes, dropped, visible, changed;
    ULONG maxEntries, maxBytes, mode, format;
    BOOL follow, paused, wrap, valid, busy;
    struct Hook *filter;
    STRPTR search;
};
#endif
