/*
    Copyright (C) 2026, The AROS Development Team. All rights reserved.

    Check that the retained posixc base drops both program bindings at
    exit and can be expunged after the program's memory has been reused.
*/

#include <proto/exec.h>
#include <proto/dos.h>
#include <exec/execbase.h>
#include <exec/memory.h>

#include "randomhold.h"

#define LIBNAME "randomhold.library"
#define BLOCKS  4096

static APTR blocks[BLOCKS];

/* Removes the library if it is loaded and nobody has it open.
   Returns TRUE if it is not loaded afterwards. */
static BOOL expunge(void)
{
    struct Library *lib;

    Forbid();
    lib = (struct Library *)FindName(&SysBase->LibList, (CONST_STRPTR)LIBNAME);
    if (lib && lib->lib_OpenCnt == 0)
        RemLibrary(lib);
    lib = (struct Library *)FindName(&SysBase->LibList, (CONST_STRPTR)LIBNAME);
    Permit();

    return lib == NULL;
}

int main(void)
{
    BPTR seg;
    LONG rc;
    BOOL loaded, gone, restored = FALSE;
    int i, count = 0;

    seg = LoadSeg((CONST_STRPTR)"PROGDIR:random_state_release_child");
    if (!seg)
    {
        Printf((CONST_STRPTR)"RANDOM STATE RELEASE FAIL: setup child=missing\n");
        return RETURN_FAIL;
    }
    if (!expunge())
    {
        Printf((CONST_STRPTR)"RANDOM STATE RELEASE FAIL: setup " LIBNAME " is in use\n");
        UnLoadSeg(seg);
        return RETURN_FAIL;
    }

    rc = RunCommand(seg, 65536, (STRPTR)"\n", 1);
    UnLoadSeg(seg);

    Forbid();
    struct RandomholdBase *base = (struct RandomholdBase *)
        FindName(&SysBase->LibList, (CONST_STRPTR)LIBNAME);
    loaded = base != NULL;
    if (loaded)
        restored = base->posixc->StdCBase && base->posixc->StdCIOBase
            && base->posixc->StdCBase != base->stdc
            && base->posixc->StdCIOBase != base->stdcio;
    Permit();

    /* Reuse the memory the child's C library bases and pool were in. */
    for (i = 0; i < BLOCKS; i++)
    {
        blocks[i] = AllocVec(32 + (i % 128) * 32, MEMF_ANY | MEMF_CLEAR);
        if (!blocks[i])
            break;
        count++;
    }

    /* Run another program on this task and grow the retained path buffer. */
    seg = LoadSeg((CONST_STRPTR)"PROGDIR:random_state_release_child");
    if (seg)
    {
        if (RunCommand(seg, 65536, (STRPTR)"again\n", 6) != 0)
            rc = RETURN_FAIL;
        UnLoadSeg(seg);
    }
    else
        rc = RETURN_FAIL;

    gone = expunge();

    for (i = 0; i < count; i++)
        FreeVec(blocks[i]);

    Printf((CONST_STRPTR)"RANDOM STATE RELEASE %s: child_rc=%ld loaded=%s restored=%s expunged=%s\n",
           (rc == 0 && restored && gone) ? "PASS" : "FAIL", rc,
           loaded ? "yes" : "no", restored ? "yes" : "no", gone ? "yes" : "no");

    return (rc == 0 && restored && gone) ? RETURN_OK : RETURN_FAIL;
}
