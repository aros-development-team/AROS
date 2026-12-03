/*
    Copyright (C) 2026, The AROS Development Team. All rights reserved.

    Ends the program while three threads wait on one condition variable with
    one mutex. The pthread exit code cancels the threads; each must give the
    mutex back so that the next one can end too. The program has to return
    to the Shell at once; before the fix it never returned.
*/

#include <pthread.h>
#include <stdio.h>
#include <unistd.h>

#define WAITERS 3

static pthread_mutex_t lock = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t wake = PTHREAD_COND_INITIALIZER;
static int waiting;
static int released;

static void *waiter(void *arg)
{
    (void)arg;

    pthread_mutex_lock(&lock);
    waiting++;
    // released is never set: the thread waits until the program ends
    while (!released)
        pthread_cond_wait(&wake, &lock);
    pthread_mutex_unlock(&lock);

    return NULL;
}

int main(void)
{
    pthread_t threads[WAITERS];
    int i, ready = 0;

    for (i = 0; i < WAITERS; i++)
    {
        if (pthread_create(&threads[i], NULL, waiter, NULL) != 0)
        {
            printf("FAIL: pthread_create %d\n", i);
            return 1;
        }
    }

    // wait until every thread is inside pthread_cond_wait(); it holds the
    // mutex from its increment to the wait, so the count is exact
    for (i = 0; i < 500 && ready < WAITERS; i++)
    {
        usleep(10000);
        pthread_mutex_lock(&lock);
        ready = waiting;
        pthread_mutex_unlock(&lock);
    }
    if (ready < WAITERS)
    {
        printf("FAIL: only %d of %d threads reached the wait\n", ready,
            WAITERS);
        return 1;
    }

    printf("%d threads wait on one condition; returning\n", WAITERS);
    return 0;
}
