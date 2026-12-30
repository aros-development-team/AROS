/*
    Copyright (C) 2026, The AROS Development Team. All rights reserved.
*/

/*
    fd.library numbers are shared by all processes and subsystems. A process
    that asks for a number which another subsystem holds (a socket of another
    process) gets it for its own descriptor table only. While the file is
    being opened, that number can be released and reserved by another posixc
    process. The new descriptor has to work, and closing it must leave the
    reservation of the other process alone.

    freopen() names the number it opens. A handler of this test's own changes
    the owner of the number while it has the open request, so the order of the
    calls does not depend on timing.
*/

#include <dos/dosextens.h>
#include <libraries/fd.h>
#include <proto/dos.h>
#include <proto/exec.h>
#include <proto/fd.h>
#include <fcntl.h>
#include <pthread.h>
#include <semaphore.h>
#include <stdio.h>
#include <unistd.h>
#include "test.h"

#define DEVICE  "FDOWNERTEST"
/* An owner without hooks, so that no call can end up in another subsystem */
#define OTHER   ((fd_owner_t)(FD_OWNER_MAX - 1))

struct Library *FDBase;
static struct DosList *entry;
static struct MsgPort *handler_port;
static pthread_t handler;
static sem_t ready;
static int have_handler, have_sem;
static LONG number = -1;
static fd_owner_t owner = FD_OWNER_NONE;    /* our reservation of number */
static int change;                          /* change it in the handler? */
static int opened, closed;

static void *handler_thread(void *arg)
{
    struct MsgPort *port = CreateMsgPort();
    int running = port != NULL;

    handler_port = port;
    sem_post(&ready);

    while (running)
    {
        struct Message *msg;

        WaitPort(port);
        while ((msg = GetMsg(port)) != NULL)
        {
            struct DosPacket *dp = (struct DosPacket *)msg->mn_Node.ln_Name;
            SIPTR res1 = DOSFALSE, res2 = 0;

            switch (dp->dp_Type)
            {
            case ACTION_FINDINPUT:
                if (change && FD_Free(number, OTHER) == 0)
                {
                    owner = FD_OWNER_NONE;
                    if (FD_Reserve(number, FD_OWNER_POSIXC, NULL) == 0)
                        owner = FD_OWNER_POSIXC;
                }
                opened++;
                res1 = DOSTRUE;
                break;
            case ACTION_END:
                closed++;
                res1 = DOSTRUE;
                break;
            case ACTION_IS_FILESYSTEM:
                break;
            case ACTION_DIE:
                running = 0;
                res1 = DOSTRUE;
                break;
            default:
                res2 = ERROR_ACTION_NOT_KNOWN;
                break;
            }
            ReplyPkt(dp, res1, res2);
        }
    }
    if (port)
        DeleteMsgPort(port);
    return NULL;
}

void cleanup(void)
{
    if (entry)
    {
        LockDosList(LDF_DEVICES | LDF_WRITE);
        RemDosEntry(entry);
        UnLockDosList(LDF_DEVICES | LDF_WRITE);
        FreeDosEntry(entry);
        entry = NULL;
    }
    if (have_handler)
    {
        if (handler_port)
            DoPkt(handler_port, ACTION_DIE, 0, 0, 0, 0, 0);
        pthread_join(handler, NULL);
        have_handler = 0;
    }
    if (have_sem)
    {
        sem_destroy(&ready);
        have_sem = 0;
    }
    if (FDBase)
    {
        if (owner != FD_OWNER_NONE)
            FD_Free(number, owner);
        owner = FD_OWNER_NONE;
        CloseLibrary(FDBase);
        FDBase = NULL;
    }
}

int main(void)
{
    FILE *stream;
    int fd, nil, i;

    FDBase = OpenLibrary((CONST_STRPTR)"fd.library", 51);
    TEST(FDBase != NULL);
    TEST(sem_init(&ready, 0, 0) == 0);
    have_sem = 1;
    TEST(pthread_create(&handler, NULL, handler_thread, NULL) == 0);
    have_handler = 1;
    sem_wait(&ready);
    TEST(handler_port != NULL);

    entry = MakeDosEntry((CONST_STRPTR)DEVICE, DLT_DEVICE);
    TEST(entry != NULL);
    entry->dol_Task = handler_port;
    if (!AddDosEntry(entry))
    {
        FreeDosEntry(entry);
        entry = NULL;
    }
    TEST(entry != NULL);

    /* A number that is free in the whole system, held by the other subsystem */
    TEST(FD_Alloc(3, OTHER, NULL, &number) == 0);
    owner = OTHER;

    /* First the other subsystem keeps the number, then it passes to another
       posixc process during the freopen() */
    for (i = 0; i < 2; i++)
    {
        change = i;
        nil = open("NIL:", O_RDONLY);
        TEST(nil != -1);
        fd = dup2(nil, number);
        close(nil);
        TEST(fd == number);
        stream = fdopen(fd, "r");
        TEST(stream != NULL);
        stream = freopen(DEVICE ":file", "r", stream);
        TEST(stream != NULL);
        TEST(fileno(stream) == number);
        TEST(owner == (change ? FD_OWNER_POSIXC : OTHER));
        TEST(fclose(stream) == 0);
        TEST(opened == i + 1 && closed == i + 1);
        TEST(FD_GetOwner(number) == owner);
    }
    TEST(FD_Free(number, owner) == 0);
    owner = FD_OWNER_NONE;

    cleanup();
    return OK;
}
