/*
    Copyright (C) 2026, The AROS Development Team. All rights reserved.

    Gallium interface version test.

    A GL library and a gallium hidd exchange structures whose layout depends
    on the Mesa version, so a hidd must refuse a client that was built for
    another interface version. The test asks gallium.library for a pipe with
    every older version, with the next one and without a version, and expects
    none; then with the current version, and expects a driver that reports the
    same version. No pipe screen is created and nothing is drawn.

    Version 5 is the one to watch: it was used by Mesa up to 26.2, whose
    structures differ from those of Mesa 26.3.

    Prints one line per check and ends with PASS or FAIL; the return code is
    RETURN_OK or RETURN_FAIL. Needs a public screen and no input.
*/

#include <exec/types.h>
#include <dos/dos.h>
#include <hidd/gallium.h>
#include <gallium/gallium.h>
#include <utility/tagitem.h>
#include <proto/exec.h>
#include <proto/gallium.h>
#include <proto/oop.h>

#include <stdio.h>

CONST_STRPTR version = "$VER: galliumversion 1.0 (29.12.2026) AROS";

struct Library *GalliumBase;
struct Library *OOPBase;
OOP_AttrBase HiddGalliumAttrBase;

static int failed;

static void check(BOOL ok, const char *what, int number)
{
    if (!ok)
        failed++;
    printf("%s %s %d\n", ok ? "ok  " : "FAIL", what, number);
}

static PipeHandle_t create(IPTR number)
{
    struct TagItem tags[] =
    {
        { CPS_GalliumInterfaceVersion,  number  },
        { TAG_DONE,                     0       }
    };

    return CreatePipe(tags);
}

int main(void)
{
    struct TagItem none[] = { { TAG_DONE, 0 } };
    PipeHandle_t pipe;
    IPTR reported = 0;
    int i;

    GalliumBase = OpenLibrary("gallium.library", 0);
    OOPBase = OpenLibrary("oop.library", 0);
    if (GalliumBase && OOPBase)
        HiddGalliumAttrBase = OOP_ObtainAttrBase(IID_Hidd_Gallium);

    if (!HiddGalliumAttrBase)
    {
        printf("FAIL no gallium.library or gallium.hidd\n");
        failed++;
    }
    else
    {
        for (i = 0; i <= GALLIUM_INTERFACE_VERSION + 1; i++)
        {
            if (i == GALLIUM_INTERFACE_VERSION)
                continue;
            pipe = create(i);
            check(pipe == NULL, "refused: version", i);
            if (pipe)
                DestroyPipe(pipe);
        }

        pipe = CreatePipe(none);
        check(pipe == NULL, "refused: no version, current is", GALLIUM_INTERFACE_VERSION);
        if (pipe)
            DestroyPipe(pipe);

        pipe = create(GALLIUM_INTERFACE_VERSION);
        check(pipe != NULL, "accepted: version", GALLIUM_INTERFACE_VERSION);
        if (pipe)
        {
            OOP_GetAttr((OOP_Object *)pipe, aHidd_Gallium_InterfaceVersion, &reported);
            check(reported == GALLIUM_INTERFACE_VERSION, "driver reports version", (int)reported);
            DestroyPipe(pipe);
        }
        OOP_ReleaseAttrBase(IID_Hidd_Gallium);
    }

    if (OOPBase)
        CloseLibrary(OOPBase);
    if (GalliumBase)
        CloseLibrary(GalliumBase);

    printf("%s\n", failed ? "FAIL" : "PASS");
    return failed ? RETURN_FAIL : RETURN_OK;
}
