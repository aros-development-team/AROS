/*
    Copyright (C) 1995-2003, The AROS Development Team. All rights reserved.
*/

#ifndef VAR
#define VAR extern
#endif

/* Library bases. All other state is kept in struct ViewObject and struct ViewWindow. */

VAR struct IntuitionBase        *IntuitionBase;
VAR struct GfxBase              *GfxBase;

#ifdef __AROS__
VAR struct UtilityBase          *UtilityBase;
VAR struct LocaleBase           *LocaleBase;
#else
VAR struct Library              *UtilityBase;
VAR struct Library              *LocaleBase;
#endif

VAR struct Library              *KeymapBase;
VAR struct Library              *LayersBase;
VAR struct Library              *DataTypesBase;
VAR struct Library              *AslBase;
VAR struct Library              *GadToolsBase;
VAR struct Library              *DiskfontBase;
