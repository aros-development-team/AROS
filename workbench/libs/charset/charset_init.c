/*
    Copyright (C) 2026, The AROS Development Team. All rights reserved.

    Desc: charset.library initialisation, expunge and low memory handler
*/

#include <aros/debug.h>
#include <aros/symbolsets.h>
#include <exec/memory.h>
#include <proto/exec.h>

#include LC_LIBDEFS_FILE
#include "charset_intern.h"

AROS_UFP3(int, Charset_LowMem,
          AROS_UFPA(struct MemHandlerData *, mhdata, A0),
          AROS_UFPA(struct CharsetBase_intern *, CharsetBase, A1),
          AROS_UFPA(struct ExecBase *, SysBase, A6));

static int Charset_Init(LIBBASETYPEPTR CharsetBase)
{
    InitSemaphore(&CharsetBase->cb_Lock);
    NEWLIST((struct List *)&CharsetBase->cb_Charsets);
    NEWLIST((struct List *)&CharsetBase->cb_Requests);

    CharsetBase->cb_MemHandler.is_Node.ln_Name = (char *)CHARSETNAME;
    CharsetBase->cb_MemHandler.is_Node.ln_Pri = 0;
    CharsetBase->cb_MemHandler.is_Data = CharsetBase;
    CharsetBase->cb_MemHandler.is_Code = (VOID (*)())Charset_LowMem;
    AddMemHandler(&CharsetBase->cb_MemHandler);

    return TRUE;
}

static int Charset_Expunge(LIBBASETYPEPTR CharsetBase)
{
    /* Under Forbid(). The loader runs this library's code until it ends,
       and it ends with Forbid() too (see charset_loader.c). */
    if(CharsetBase->cb_Loader)
        return FALSE;

    RemMemHandler(&CharsetBase->cb_MemHandler);
    /* Nobody has the library open, so nobody holds a table either */
    Charset_FreeUnused(CharsetBase, TRUE);
    return TRUE;
}

/* Free the tables nobody uses. Runs under Forbid(), possibly in the middle
   of an allocation, so it must not wait for the lock. */
AROS_UFH3(int, Charset_LowMem,
          AROS_UFHA(struct MemHandlerData *, mhdata, A0),
          AROS_UFHA(struct CharsetBase_intern *, CharsetBase, A1),
          AROS_UFHA(struct ExecBase *, SysBase, A6))
{
    AROS_USERFUNC_INIT

    struct CharsetEntry *ce;
    BOOL any = FALSE;

    if(!AttemptSemaphore(&CharsetBase->cb_Lock))
        return MEM_DID_NOTHING;
    ForeachNode(&CharsetBase->cb_Charsets, ce) {
        if(ce->ce_Users == 0)
            any = TRUE;
    }
    if(CharsetBase->cb_UnicodeMem && CharsetBase->cb_UnicodeUsers == 0)
        any = TRUE;
    if(any)
        Charset_FreeUnused(CharsetBase, FALSE);
    ReleaseSemaphore(&CharsetBase->cb_Lock);

    D(bug("[charset] low memory: %s\n", any ? "freed unused tables" : "nothing to free"));
    return any ? MEM_TRY_AGAIN : MEM_DID_NOTHING;

    AROS_USERFUNC_EXIT
}

ADD2INITLIB(Charset_Init, 0);
ADD2EXPUNGELIB(Charset_Expunge, 0);
