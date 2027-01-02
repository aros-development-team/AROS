/* Copyright (C) 2026, The AROS Development Team. All rights reserved. */
#ifndef LISTAR_PRIVATE_H
#define LISTAR_PRIVATE_H
#include <libraries/mui.h>
struct ListARImage
{
    struct ListARImage *next;
    Object *image;
    Object *adapter;
    ULONG index;
    IPTR handle;
};
struct ListAR_DATA
{
    struct ListARImage *images;
    struct MUI_CustomClass *adapterClass;
    BOOL active;
    BOOL busy;
};
#endif
