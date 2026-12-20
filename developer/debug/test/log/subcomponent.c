/*
    Copyright (C) 2026, The AROS Development Team. All rights reserved.
*/

#include <proto/exec.h>
#include <proto/dos.h>
#include <proto/log.h>
#include <exec/memory.h>
#include <resources/log.h>
#include <stdio.h>
#include <string.h>

#include "logtest.h"

#define CYCLES 16

struct Library *LogResBase = NULL;

static BOOL cycle(APTR handle, char *sub)
{
    APTR entry;
    int i;

    entry = logAddEntry(LOGF_Flag_Type_Information, handle, sub, __func__, 0, "test");
    if (!entry)
        return FALSE;

    /* Only a published entry can be removed. */
    for (i = 0; i < 50; i++)
    {
        APTR cursor = LOGEntry_First;

        logLockEntries(LLF_WRITE);
        while (logNextEntry(&cursor) != (APTR)LOGEntry_Last)
        {
            if (cursor == entry)
            {
                char *copy = NULL;
                struct TagItem tags[] = {
                    { LOGMA_SubComponent, (IPTR)&copy },
                    { TAG_DONE, 0 }
                };
                BOOL ok = logGetEntryAttrs(entry, tags) == 1 &&
                          (sub ? copy && copy != sub && !strcmp(copy, sub) : !copy);

                logRemEntry(entry);
                logUnlockEntries(LLF_WRITE);
                return ok;
            }
        }
        logUnlockEntries(LLF_WRITE);
        Delay(1);
    }
    return FALSE;
}

int main(int argc, char **argv)
{
    struct LogProviderNode provider = { 0 };
    static char sub[4096];
    APTR handle[2];
    IPTR before;
    long loss;
    int i, rc = RETURN_FAIL;

    if (argc != 2 || strcmp(argv[1], "isolated"))
    {
        puts("Use subcomponent isolated only on a quiet system without Logger or other listeners.");
        return RETURN_FAIL;
    }
    LogResBase = OpenResource("log.resource");
    if (!LogResBase)
        return RETURN_FAIL;
    /* Alternate pools so allocation cannot race the previous removal. */
    provider.lpn_Node.ln_Name = LOGTEST_COMPONENT " A";
    handle[0] = logInitialise(&provider);
    if (!handle[0])
        return RETURN_FAIL;
    provider.lpn_Node.ln_Name = LOGTEST_COMPONENT " B";
    handle[1] = logInitialise(&provider);
    if (!handle[1] || !cycle(handle[0], NULL) || !cycle(handle[1], NULL))
        goto out;

    memset(sub, 'x', sizeof(sub) - 1);
    before = AvailMem(MEMF_ANY);
    for (i = 0; i < CYCLES; i++)
        if (!cycle(handle[i & 1], sub))
            goto out;

    /* Publishing one more entry drains the preceding removals on the same port. */
    if (!cycle(handle[i & 1], NULL))
        goto out;
    loss = (long)(before - AvailMem(MEMF_ANY));
    printf("Bytes lost over %d removals: %ld\n", CYCLES, loss);
    rc = loss >= (long)(CYCLES * sizeof(sub) / 2) ? RETURN_ERROR : RETURN_OK;
out:
    if (handle[1])
        logFinalise(handle[1]);
    logFinalise(handle[0]);
    return rc;
}
