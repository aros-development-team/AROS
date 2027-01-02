/*
    Copyright (C) 2027, The AROS Development Team. All rights reserved.

    The processor load that processor.resource reports has to follow what the
    system does. Run it on an idle system, it takes about 8 seconds.
*/

#include <dos/dos.h>
#include <resources/processor.h>
#include <proto/dos.h>
#include <proto/exec.h>
#include <proto/processor.h>

#include <stdio.h>

#include "../crt/test.h"

APTR ProcessorBase = NULL;

void cleanup()
{
}

static ULONG percent(void)
{
    ULONG load = 0;
    struct TagItem tags[] =
    {
        { GCIT_SelectedProcessor,   0           },
        { GCIT_ProcessorLoad,       (IPTR)&load },
        { TAG_DONE,                 0           }
    };

    GetCPUInfo(tags);
    return (ULONG)(((UQUAD)load * 100) >> 32);
}

int main(void)
{
    struct DateStamp start, now;
    ULONG busy, idle;

    ProcessorBase = OpenResource(PROCESSORNAME);
    TEST(ProcessorBase != NULL);

    DateStamp(&start);
    do
        DateStamp(&now);
    while ((now.ds_Days - start.ds_Days) * 24 * 60 * 60 * TICKS_PER_SECOND +
           (now.ds_Minute - start.ds_Minute) * 60 * TICKS_PER_SECOND +
           now.ds_Tick - start.ds_Tick < 4 * TICKS_PER_SECOND);
    busy = percent();

    Delay(4 * TICKS_PER_SECOND);
    idle = percent();

    printf("busy: %u%%, idle: %u%%\n", (unsigned)busy, (unsigned)idle);
    TEST(busy >= 50);
    TEST(idle < 50);

    return OK;
}
