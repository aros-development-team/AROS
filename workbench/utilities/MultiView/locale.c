/*
    Copyright (C) 1995-2003, The AROS Development Team. All rights reserved.
*/

#define CATCOMP_ARRAY
#include "strings.h"

#include "global.h"

#include "compilerspecific.h"
#include "debug.h"

/*********************************************************************************************/

static struct Catalog *catalog;

/*********************************************************************************************/

void InitLocale(STRPTR catname, ULONG version)
{
#ifdef __AROS__
    LocaleBase = (struct LocaleBase *)OpenLibrary("locale.library", 39);
#else
    LocaleBase = (struct Library    *)OpenLibrary("locale.library", 39);
#endif
    if (LocaleBase)
    {
        catalog = OpenCatalog(NULL, catname, OC_Version, version,
                                             TAG_DONE);
    }
}

/*********************************************************************************************/

void CleanupLocale(void)
{
    if (catalog) CloseCatalog(catalog);
    if (LocaleBase) CloseLibrary((struct Library *)LocaleBase);
}

/*********************************************************************************************/

CONST_STRPTR MSG(ULONG id)
{
    if (catalog)
    {
        return GetCatalogStr(catalog, id, CatCompArray[id].cca_Str);
    } else {
        return CatCompArray[id].cca_Str;
    }
}

/*********************************************************************************************/
