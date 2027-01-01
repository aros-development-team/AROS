/*
    Copyright (C) 2026, The AROS Development Team. All rights reserved.

    vfork() copies the descriptor table while another thread opens and closes
    files and directories. The child must not get a descriptor whose file is
    being closed: it would close it a second time.

    Every child writes a byte into a pipe. The parent reads it, then the end
    of the file, and collects the exit status.
*/

#include <dirent.h>
#include <fcntl.h>
#include <pthread.h>
#include <sched.h>
#include <stdio.h>
#include <sys/wait.h>
#include <unistd.h>

#include "test.h"

#define HELD     32     /* open files that make the copy take longer */
#define CHILDREN 3000

static int held[HELD], channel[2] = { -1, -1 };
static volatile int started, stop, errors, rounds;
static int running;
static pthread_t thread;

static void *churn(void *arg)
{
    started = 1;
    while (!stop)
    {
        DIR *dir;
        int fd = open("NIL:", O_WRONLY);

        if (fd < 0 || close(fd) != 0)
            errors++;
        /* gets the number that was just released */
        dir = opendir("RAM:");
        if (!dir || closedir(dir) != 0)
            errors++;
        rounds++;
    }
    return NULL;
}

void cleanup(void)
{
    int i;

    stop = 1;
    if (running)
        pthread_join(thread, NULL);
    running = 0;
    for (i = 0; i < 2; i++)
    {
        if (channel[i] != -1)
            close(channel[i]);
        channel[i] = -1;
    }
    for (i = 0; i < HELD; i++)
    {
        if (held[i] != -1)
            close(held[i]);
        held[i] = -1;
    }
}

int main(void)
{
    volatile int i;

    for (i = 0; i < HELD; i++)
        held[i] = -1;
    for (i = 0; i < HELD; i++)
    {
        held[i] = open("NIL:", O_WRONLY);
        TEST(held[i] != -1);
    }
    TEST(pthread_create(&thread, NULL, churn, NULL) == 0);
    running = 1;
    while (!started)
        sched_yield();

    for (i = 0; i < CHILDREN; i++)
    {
        pid_t child;
        int status = -1;
        char byte = 0;

        TEST(pipe(channel) == 0);
        child = vfork();
        if (child == 0)
            _exit(write(channel[1], "X", 1) == 1 ? 0 : 1);
        TEST(child > 0);
        TEST(close(channel[1]) == 0);
        channel[1] = -1;
        TEST(read(channel[0], &byte, 1) == 1 && byte == 'X');
        TEST(read(channel[0], &byte, 1) == 0);
        TEST(waitpid(child, &status, 0) == child && status == 0);
        TEST(close(channel[0]) == 0);
        channel[0] = -1;
    }

    cleanup();
    printf("%d children, %d rounds of the other thread, %d errors\n",
           CHILDREN, rounds, errors);
    TEST(rounds > 0 && errors == 0);
    return OK;
}
