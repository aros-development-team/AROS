/*
    Copyright (C) 2026, The AROS Development Team. All rights reserved.

    Desc: tracetest - emit ARDA trace events
*/

/******************************************************************************

    NAME

        tracetest

    SYNOPSIS

        COUNT/N, NAME/K, TEXT/K, VALUE/N

    LOCATION

        SYS:Developer/Debug/Tests/arda

    FUNCTION

        Add events to ARDA's system-wide trace ring through libardatrace,
        then print how many entries the ring holds. Used to test the ring
        and the agent's LOG commands; the events appear in LOG READ with
        source "app".

    INPUTS

        COUNT  --  number of events to add. Default 5.
        NAME   --  event name. Default "tracetest".
        TEXT   --  event text; each event gets " #<i>" appended, i counting
                   from 0. Default "hello from tracetest".
        VALUE  --  value of the first event; each following one is one
                   higher. Default 0.

    RESULT

        RETURN_OK, or RETURN_FAIL when the trace ring is not available.

    NOTES

        The agent does not have to run: the ring keeps the events until
        they are read.

    EXAMPLE

        tracetest COUNT=3 NAME=demo VALUE=100

        adds the events demo/100 "hello from tracetest #0" to
        demo/102 "hello from tracetest #2".

    BUGS

    SEE ALSO

        ARDA, <arda/ardatrace.h>

    INTERNALS

******************************************************************************/

#include <proto/exec.h>
#include <proto/dos.h>

#include <stdio.h>

#include "ardatrace.h"

const char version[] = "$VER: tracetest 1.0 (25.10.2026)";

int main(void)
{
    IPTR args[4] = { 0, 0, 0, 0 };
    struct RDArgs *rda = ReadArgs("COUNT/N,NAME/K,TEXT/K,VALUE/N", args, NULL);
    LONG count = 5, base = 0, i;
    const char *name = "tracetest", *text = "hello from tracetest";
    struct ArdaTraceRing *ring;

    if (!rda)
    {
        PrintFault(IoErr(), "tracetest");
        return RETURN_ERROR;
    }
    if (args[0]) count = *(LONG *)args[0];
    if (args[1]) name  = (const char *)args[1];
    if (args[2]) text  = (const char *)args[2];
    if (args[3]) base  = *(LONG *)args[3];

    ring = ArdaTraceOpen();
    if (!ring)
    {
        printf("tracetest: cannot open the trace ring\n");
        FreeArgs(rda);
        return RETURN_FAIL;
    }

    for (i = 0; i < count; i++)
        ArdaTraceEventF(name, base + i, "%s #%ld", text, (long)i);

    printf("tracetest: emitted %ld events as \"%s\"; ring count=%lu next_seq=%lu overwritten=%lu\n",
           (long)count, name, (unsigned long)ring->count, (unsigned long)ring->nextseq,
           (unsigned long)ring->overwritten);

    ArdaTraceClose();
    FreeArgs(rda);
    return RETURN_OK;
}
