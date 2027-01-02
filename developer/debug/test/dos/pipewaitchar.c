/*
    Copyright (C) 2026, The AROS Development Team. All rights reserved.

    WaitForChar() on the read end of a pipe tells whether Read() would return
    at once. It waits for data or for the end of the pipe, no longer than the
    timeout, and looks only at the pipe it is called for.

    Returns 0 when all checks pass, 5 when one fails, and 20 when the test
    could not be set up. It leaves nothing behind.
*/

#include <dos/dos.h>
#include <dos/dostags.h>
#include <exec/memory.h>
#include <exec/tasks.h>
#include <proto/dos.h>
#include <proto/exec.h>

#include <stdio.h>

#define TICK_MS (1000 / TICKS_PER_SECOND)

static int failed;

/* What the helper process does, and to which file handle */
static BPTR helper_fh;
static LONG helper_ticks;
static LONG helper_write;
static LONG helper_timeout;
static LONG helper_result;
static LONG helper_ms;
static struct Task *parent;
static BYTE donesig;

static LONG now_ms(void)
{
    struct DateStamp ds;

    DateStamp(&ds);
    return ds.ds_Minute * 60000 + ds.ds_Tick * TICK_MS;
}

static LONG since(LONG start)
{
    LONG ms = now_ms() - start;

    return ms < 0 ? ms + 24 * 60 * 60000 : ms;  /* midnight */
}

static void check(int ok, const char *what)
{
    printf("%s: %s\n", ok ? "ok" : "FAILED", what);
    if (!ok)
        failed = 1;
}

/* Wait, and check the answer and how long it took */
static void expect(BPTR fh, LONG timeout, BOOL ready, LONG min_ms, LONG max_ms,
    const char *what)
{
    LONG start = now_ms(), result, ms;

    result = WaitForChar(fh, timeout);
    ms = since(start);
    printf("result %ld after %ld ms (timeout %ld ms)\n", (long)result,
        (long)ms, (long)timeout / 1000);
    check((result != 0) == (ready != 0) && ms >= min_ms && ms <= max_ms, what);
}

/* Write a byte or close the pipe after a while */
static void later(void)
{
    Delay(helper_ticks);
    if (helper_write)
        Write(helper_fh, "x", 1);
    else
        Close(helper_fh);

    Forbid();
    Signal(parent, 1UL << donesig);
}

/* Wait on another pipe at the same time */
static void waiter(void)
{
    LONG start = now_ms();

    helper_result = WaitForChar(helper_fh, helper_timeout);
    helper_ms = since(start);

    Forbid();
    Signal(parent, 1UL << donesig);
}

static BOOL start(void (*entry)(void), BPTR fh)
{
    helper_fh = fh;
    return CreateNewProcTags(NP_Entry, (IPTR)entry, NP_Name,
        (IPTR)"pipewaitchar helper", NP_Input, BNULL, NP_Output, BNULL,
        NP_CloseInput, FALSE, NP_CloseOutput, FALSE, TAG_DONE) != NULL;
}

static BOOL open_pipe(const char *name, BPTR *reader, BPTR *writer)
{
    char path[64];

    snprintf(path, sizeof(path), "PIPE:pipewaitchar-%s-%p", name, (void *)parent);
    *reader = BNULL;
    *writer = Open(path, MODE_NEWFILE);
    if (*writer)
        *reader = Open(path, MODE_OLDFILE);
    if (*reader)
        return TRUE;

    if (*writer)
        Close(*writer);
    *writer = BNULL;
    return FALSE;
}

int main(void)
{
    BPTR ar = BNULL, aw = BNULL, br = BNULL, bw = BNULL;
    char buf[8];
    int setup = 0;

    parent = FindTask(NULL);
    donesig = AllocSignal(-1);
    if (donesig == -1)
        return 20;

    if (!open_pipe("a", &ar, &aw) || !open_pipe("b", &br, &bw))
        goto out;

    expect(ar, 0, FALSE, 0, 200, "an empty pipe is not ready");
    expect(ar, 400000, FALSE, 340, 2000, "an empty pipe waits for the timeout");

    check(Write(aw, "abc", 3) == 3, "write to the first pipe");
    expect(ar, 0, TRUE, 0, 200, "a pipe with data is ready");
    expect(ar, 3000000, TRUE, 0, 1000, "a pipe with data does not wait");
    expect(br, 0, FALSE, 0, 200, "the second pipe is still empty");
    expect(aw, 0, FALSE, 0, 200, "the write end is not ready for reading");
    check(Read(ar, buf, sizeof(buf)) == 3, "read what is there");
    expect(ar, 0, FALSE, 0, 200, "the pipe is empty again");

    /* Data that comes during the wait ends it */
    helper_ticks = 25;
    helper_write = TRUE;
    if (!start(later, aw))
        goto out;
    expect(ar, 5000000, TRUE, 300, 3000, "data ends the wait");
    Wait(1UL << donesig);
    check(Read(ar, buf, sizeof(buf)) == 1, "read the byte that came");

    /* Two waits at once, the shorter one started last */
    helper_timeout = 1200000;
    if (!start(waiter, br))
        goto out;
    Delay(5);
    expect(ar, 400000, FALSE, 340, 1000, "the shorter wait ends first");
    Wait(1UL << donesig);
    printf("result %ld after %ld ms (timeout %ld ms)\n", (long)helper_result,
        (long)helper_ms, (long)helper_timeout / 1000);
    check(helper_result == 0 && helper_ms >= 1100 && helper_ms <= 3000,
        "the longer wait lasts for its own timeout");

    /* Two waits at once, data for one of them */
    helper_timeout = 5000000;
    if (!start(waiter, br))
        goto out;
    Delay(5);
    check(Write(bw, "y", 1) == 1, "write to the second pipe");
    expect(ar, 400000, FALSE, 340, 2000, "data of another pipe does not end the wait");
    Wait(1UL << donesig);
    check(helper_result != 0 && helper_ms <= 2000, "it ends the wait on its own pipe");

    /* Closing the write end is the end of the pipe */
    expect(br, 0, TRUE, 0, 200, "data left in the pipe");
    Close(bw);
    bw = BNULL;
    expect(br, 0, TRUE, 0, 200, "data left after the write end was closed");
    check(Read(br, buf, sizeof(buf)) == 1, "read the data that was left");
    expect(br, 3000000, TRUE, 0, 1000, "the end of the pipe is ready");
    check(Read(br, buf, sizeof(buf)) == 0, "read returns 0 at the end");

    helper_write = FALSE;
    if (!start(later, aw))
        goto out;
    aw = BNULL;
    expect(ar, 5000000, TRUE, 300, 3000, "closing the write end ends the wait");
    Wait(1UL << donesig);
    check(Read(ar, buf, sizeof(buf)) == 0, "read returns 0 after that");

    setup = 1;

out:
    if (ar)
        Close(ar);
    if (aw)
        Close(aw);
    if (br)
        Close(br);
    if (bw)
        Close(bw);
    FreeSignal(donesig);

    if (!setup)
    {
        printf("The test could not be set up: IoErr %ld\n", (long)IoErr());
        return 20;
    }

    printf("%s\n", failed ? "FAILED" : "PASSED");
    return failed ? 5 : 0;
}
