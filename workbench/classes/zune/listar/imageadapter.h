/* Copyright (C) 2026, The AROS Development Team. All rights reserved. */
#ifndef LISTAR_IMAGEADAPTER_H
#define LISTAR_IMAGEADAPTER_H

#include <libraries/mui.h>

struct MUI_CustomClass *ListAR_CreateImageAdapterClass(struct Library *owner);
Object *ListAR_NewImageAdapter(struct MUI_CustomClass *adapter, Object *image);
BOOL ListAR_ImageAdapterReady(struct MUI_CustomClass *adapter, Object *obj);

#endif
