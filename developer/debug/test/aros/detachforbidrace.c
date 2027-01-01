/*
    Copyright (C) 2027, The AROS Development Team. All rights reserved.

    Helper for the "detachforbid" test: the detached process ends as soon as
    it can, on another CPU if there is one, while the original program takes
    its time to return. The detached process frees the code of both when it
    ends, so it must not end before the original program has returned.

    Return codes of the original program: 0 its code was there until the end,
    10 it got the return code of the detached process, 20 its code had been
    freed.
*/

#include <aros/detach.h>
#include <aros/startup.h>
#include <aros/symbolsets.h>
#include <proto/dos.h>
#include <proto/exec.h>
#include <proto/kernel.h>
#include <proto/task.h>
#include <dos/dosextens.h>
#include <utility/tagitem.h>

extern LONG __detached_return_value;

/* Runs around the detaching (-100), so only in the original program. */
static void slow_return(struct ExecBase *SysBase)
{
    BPTR seg = Cli()->cli_Module;
    IPTR handle = 0;
    struct TagItem tags[] =
    {
        { GSLI_ElfHandle, (IPTR)&handle },
        { GSLI_68KHUNK,   (IPTR)&handle },
        { TAG_DONE,       0          }
    };
    int i, loaded = 1;

    __startup_entries_next();

    for (i = 0; i < 2000 && loaded; i++)
    {
        volatile int spin;

        for (spin = 0; spin < 20000; spin++)
            ;
        /* dos.library knows the segment until it is unloaded. */
        loaded = GetSegListInfo(seg, tags) != 0;
    }

    /* The return code comes from one of these, see detach.c. */
    if (!loaded)
        __startup_error = __detached_return_value = RETURN_FAIL;
}

ADD2SET(slow_return, PROGRAM_ENTRIES, -110);

int main(void)
{
    APTR KernelBase = OpenResource((CONST_STRPTR)"kernel.resource");
    APTR TaskResBase = OpenResource((CONST_STRPTR)"task.resource");

    if (KernelBase && TaskResBase && KrnGetCPUCount() > 1)
    {
        void *mask = KrnAllocCPUMask();

        if (mask)
        {
            KrnGetCPUMask(1, mask);
            /* The move happens with the next switch. */
            if (SetTaskAffinity(NULL, mask))
                while (KrnGetCPUNumber() != 1)
                    Delay(1);
            KrnFreeCPUMask(mask);
        }
    }

    Detach();

    /* Only for the detached process, the original one has returned 0. */
    return RETURN_ERROR;
}
