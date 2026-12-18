/*
    Copyright (C) 2026, The AROS Development Team. All rights reserved.

    pthread_mutex_timedlock() on a free mutex must return 0 at once, even
    for a deadline that has passed, and one pthread_mutex_unlock() must
    then release the mutex for another thread.
*/

#include <dos/dos.h>

#include <errno.h>
#include <pthread.h>
#include <stdio.h>
#include <time.h>

static int failed;

static void check(int ok, const char *what)
{
    printf("%s: %s\n", ok ? "ok" : "FAILED", what);
    if (!ok)
        failed = 1;
}

/* Returns 0 if the mutex was free for this thread. */
static void *trylocker(void *arg)
{
    pthread_mutex_t *mutex = arg;
    int result = pthread_mutex_trylock(mutex);

    if (result == 0)
        pthread_mutex_unlock(mutex);
    return (void *)(IPTR)result;
}

static void timedlock(const struct timespec *deadline, const char *what)
{
    pthread_mutex_t mutex;
    pthread_t thread;
    void *result = (void *)-1;
    char text[80];

    pthread_mutex_init(&mutex, NULL);

    snprintf(text, sizeof(text), "timedlock on a free mutex, %s", what);
    check(pthread_mutex_timedlock(&mutex, deadline) == 0, text);
    check(pthread_mutex_unlock(&mutex) == 0, "unlock");

    if (pthread_create(&thread, NULL, trylocker, &mutex) == 0)
        pthread_join(thread, &result);
    check(result == NULL, "another thread can lock it after one unlock");

    pthread_mutex_destroy(&mutex);
}

int main(void)
{
    struct timespec deadline;

    clock_gettime(CLOCK_REALTIME, &deadline);
    deadline.tv_sec += 5;
    timedlock(&deadline, "deadline ahead");

    deadline.tv_sec = 0;
    deadline.tv_nsec = 0;
    timedlock(&deadline, "deadline passed");

    printf("%s\n", failed ? "pthreadtimedlocktest: FAILED" : "pthreadtimedlocktest: passed");
    return failed ? RETURN_FAIL : RETURN_OK;
}
