/*
    Copyright (C) 2026, The AROS Development Team. All rights reserved.

    A library that uses posixc.library keeps the base it opened, and with it
    the Output() of the program that loaded the library, until it is expunged.
    Check that the expunge leaves that handle alone: in real use it has been
    closed long before. Here it is still open, with a buffered character that
    has to stay in its buffer.
*/

#include <proto/exec.h>
#include <proto/dos.h>
#include <dos/dosextens.h>
#include <exec/execbase.h>

#define LIBNAME "randomhold.library"
#define TMPNAME "T:expunge_output.tmp"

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
    struct Library *lib;
    const volatile struct FileHandle *handle;
    BPTR fh, old;
    LONG before, after;
    BOOL gone, ok;

    if (!expunge())
    {
        PutStr((CONST_STRPTR)"EXPUNGE OUTPUT FAIL: setup " LIBNAME " is in use\n");
        return RETURN_FAIL;
    }
    fh = Open((CONST_STRPTR)TMPNAME, MODE_NEWFILE);
    if (!fh)
    {
        PutStr((CONST_STRPTR)"EXPUNGE OUTPUT FAIL: setup cannot create " TMPNAME "\n");
        return RETURN_FAIL;
    }

    old = SelectOutput(fh);
    lib = OpenLibrary((CONST_STRPTR)"PROGDIR:Libs/" LIBNAME, 0);
    SelectOutput(old);
    if (!lib)
    {
        PutStr((CONST_STRPTR)"EXPUNGE OUTPUT FAIL: setup cannot open " LIBNAME "\n");
        Close(fh);
        DeleteFile((CONST_STRPTR)TMPNAME);
        return RETURN_FAIL;
    }
    CloseLibrary(lib);

    handle = BADDR(fh);
    FPutC(fh, 'x');
    before = handle->fh_Pos;
    gone = expunge();
    after = handle->fh_Pos;

    Close(fh);
    DeleteFile((CONST_STRPTR)TMPNAME);

    ok = gone && before == 1 && after == before;
    Printf((CONST_STRPTR)"EXPUNGE OUTPUT %s: expunged=%s buffered before=%ld after=%ld\n",
           ok ? "PASS" : "FAIL", gone ? "yes" : "no", before, after);

    return ok ? RETURN_OK : RETURN_FAIL;
}
