/*
    Copyright (C) 2026, The AROS Development Team. All rights reserved.

    CloseLocale() has to close the language of the locale it frees.
    Run it from its own directory, it needs openlocale.prefs.
*/

#include <exec/execbase.h>
#include <proto/exec.h>
#include <proto/locale.h>

#include <stdio.h>

#include "../crt/test.h"

struct LocaleBase *LocaleBase = NULL;

void cleanup()
{
    if (LocaleBase) CloseLibrary((struct Library *)LocaleBase);
}

/* How many times the language is open, 0 if it is not in memory */
static int languageOpen(CONST_STRPTR name)
{
    struct Library *lib;
    int count = 0;

    Forbid();
    lib = (struct Library *)FindName(&SysBase->LibList, name);
    if (lib)
        count = lib->lib_OpenCnt;
    Permit();

    return count;
}

int main(void)
{
    LocaleBase = (struct LocaleBase *)OpenLibrary("locale.library", 0);

    if (LocaleBase)
    {
        int before = languageOpen("polish.language");
        int i;

        for (i = 0; i < 20; i++)
        {
            struct Locale *locale = OpenLocale("openlocale.prefs");

            TEST(locale != NULL);

            if (i == 0)
            {
                /* Expected: the locale holds its language */
                TEST(languageOpen("polish.language") == before + 1);
            }

            CloseLocale(locale);
        }

        /* Expected: all of them are closed */
        TEST(languageOpen("polish.language") == before);
    }

    cleanup();

    return 0;
}
