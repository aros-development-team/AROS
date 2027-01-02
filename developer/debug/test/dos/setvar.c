/* Copyright (C) 2027, The AROS Development Team. All rights reserved. */

/* Check where SetVar() stores a value for each combination of flags.
   The same program passes on AmigaOS 3.1. */

#include <stdio.h>
#include <string.h>
#include <dos/var.h>
#include <proto/dos.h>

#define NAME "AROS_SetVar_Test"

/* ENV: and ENVARC: start with the value "old", and there is no local variable.
   Then SetVar() writes "new". This is what each place should contain after that. */
static const struct
{
    CONST_STRPTR name;
    ULONG flags;
    CONST_STRPTR local, env, envarc;
} tests[] =
{
    /*                                                               local  ENV:   ENVARC: */
    {"LV_VAR",                       LV_VAR,                         "new", "old", "old"},
    {"LV_ALIAS",                     LV_ALIAS,                       "new", "old", "old"},
    {"GVF_LOCAL_ONLY",               GVF_LOCAL_ONLY,                 "new", "old", "old"},
    {"GVF_SAVE_VAR",                 GVF_SAVE_VAR,                   "new", "old", "old"},
    {"GVF_GLOBAL_ONLY",              GVF_GLOBAL_ONLY,                "",    "new", "old"},
    {"GVF_GLOBAL_ONLY|GVF_SAVE_VAR", GVF_GLOBAL_ONLY | GVF_SAVE_VAR, "",    "new", "new"},
};

static int check(CONST_STRPTR flags, CONST_STRPTR place, CONST_STRPTR expected, CONST_STRPTR found)
{
    if (strcmp(found, expected) == 0)
        return 0;

    printf("%s: %s is \"%s\", should be \"%s\"\n", flags, place, found, expected);
    return 1;
}

static int check_file(CONST_STRPTR flags, CONST_STRPTR path, CONST_STRPTR expected)
{
    char found[8] = "";
    BPTR file = Open(path, MODE_OLDFILE);

    if (file)
    {
        Read(file, found, sizeof(found) - 1);
        Close(file);
    }
    return check(flags, path, expected, found);
}

static int check_local(CONST_STRPTR flags, UBYTE type, CONST_STRPTR expected)
{
    char found[8] = "";

    GetVar(NAME, found, sizeof(found), type | GVF_LOCAL_ONLY);
    return check(flags, "local variable", expected, found);
}

int main(void)
{
    char value[8];
    int i, errors = 0;

    if (GetVar(NAME, value, sizeof(value), 0) != -1)
    {
        printf("The variable %s is already in use\n", NAME);
        return RETURN_FAIL;
    }

    for (i = 0; i < sizeof(tests) / sizeof(tests[0]); i++)
    {
        CONST_STRPTR name = tests[i].name;
        UBYTE type = tests[i].flags & 0xff;     /* LV_VAR or LV_ALIAS */

        SetVar(NAME, "old", -1, GVF_GLOBAL_ONLY | GVF_SAVE_VAR);
        SetVar(NAME, "new", -1, tests[i].flags);

        errors += check_local(name, type, tests[i].local);
        errors += check_file(name, "ENV:" NAME, tests[i].env);
        errors += check_file(name, "ENVARC:" NAME, tests[i].envarc);

        DeleteVar(NAME, type | GVF_LOCAL_ONLY);
        DeleteFile("ENV:" NAME);
        DeleteFile("ENVARC:" NAME);
    }

    return errors ? RETURN_ERROR : RETURN_OK;
}
