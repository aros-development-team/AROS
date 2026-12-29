/* Copyright (C) 2026, The AROS Development Team. All rights reserved. */
#ifndef ZUNE_LISTAR_H
#define ZUNE_LISTAR_H
#include <libraries/mui.h>
#define MUIC_ListAR "ListAR.mcc"
#define ListARObject MUI_NewObject(MUIC_ListAR
#define MUIB_ListAR (MUIB_AROS | 0x00001500UL)
#define MUIM_ListAR_RegisterImage (MUIB_ListAR | 0x00000000UL)
#define MUIM_ListAR_GetImage      (MUIB_ListAR | 0x00000001UL)
struct MUIP_ListAR_RegisterImage
{
    STACKED ULONG MethodID;
    STACKED Object *image;
    STACKED ULONG index;
};
struct MUIP_ListAR_GetImage
{
    STACKED ULONG MethodID;
    STACKED ULONG index;
};
#endif
