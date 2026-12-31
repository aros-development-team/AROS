/*
    Copyright (C) 2026, John KNIPPER <code@jkn.me>.
    Distributed under the AROS Public License 1.1.

    POSIX.1-2008 function strsignal().
*/

#include <stddef.h>

#define RT(n) "Real-time signal " #n

/* Indexed by signal number; the numbers are those of <signal.h>, including
   SIGWINCH, SIGIO and the real-time signals, which it reserves in comments. */
static const char * const _sigstrings[] =
{
    /*  0           */  NULL,
    /*  1 SIGHUP    */  "Hangup",
    /*  2 SIGINT    */  "Interrupt",
    /*  3 SIGQUIT   */  "Quit",
    /*  4 SIGILL    */  "Illegal instruction",
    /*  5 SIGTRAP   */  "Trace/breakpoint trap",
    /*  6 SIGABRT   */  "Aborted",
    /*  7           */  NULL,
    /*  8 SIGFPE    */  "Floating point exception",
    /*  9 SIGKILL   */  "Killed",
    /* 10 SIGBUS    */  "Bus error",
    /* 11 SIGSEGV   */  "Segmentation fault",
    /* 12 SIGSYS    */  "Bad system call",
    /* 13 SIGPIPE   */  "Broken pipe",
    /* 14 SIGALRM   */  "Alarm clock",
    /* 15 SIGTERM   */  "Terminated",
    /* 16 SIGURG    */  "Urgent I/O condition",
    /* 17 SIGSTOP   */  "Stopped (signal)",
    /* 18 SIGTSTP   */  "Stopped",
    /* 19 SIGCONT   */  "Continued",
    /* 20 SIGCHLD   */  "Child exited",
    /* 21 SIGTTIN   */  "Stopped (tty input)",
    /* 22 SIGTTOU   */  "Stopped (tty output)",
    /* 23 SIGXCPU   */  "CPU time limit exceeded",
    /* 24 SIGXFSZ   */  "File size limit exceeded",
    /* 25 SIGVTALRM */  "Virtual timer expired",
    /* 26 SIGPROF   */  "Profiling timer expired",
    /* 27 SIGWINCH  */  "Window changed",
    /* 28 SIGUSR1   */  "User defined signal 1",
    /* 29 SIGUSR2   */  "User defined signal 2",
    /* 30 SIGIO     */  "I/O possible",
    /* 31           */  NULL,
    /* 32           */  NULL,
    /* 33 SIGRTMIN  */  RT(0),  RT(1),  RT(2),  RT(3),  RT(4),  RT(5),
                        RT(6),  RT(7),  RT(8),  RT(9),  RT(10), RT(11),
                        RT(12), RT(13), RT(14), RT(15), RT(16), RT(17),
                        RT(18), RT(19), RT(20), RT(21), RT(22), RT(23),
                        RT(24), RT(25), RT(26), RT(27), RT(28), RT(29),
                        RT(30),
    /* 64 SIGRTMAX  */  RT(31)
};

/*****************************************************************************

    NAME */
#include <string.h>

        char * strsignal (

/*  SYNOPSIS */
        int signum)

/*  FUNCTION
        Returns a readable string for a signal number.

    INPUTS
        signum - A signal number from signal.h

    RESULT
        A string describing the signal. A number that names no signal gives
        "Unknown signal". The string is constant and shared: the caller
        does not change or free it, and calls from several threads are safe.

    NOTES
        The table covers the signals of the POSIX C library as well as the
        C99 ones, as their numbers do not overlap.

    EXAMPLE

    BUGS

    SEE ALSO
        strerror()

    INTERNALS

******************************************************************************/
{
    const char *s = NULL;

    if (signum > 0 &&
        signum < (int)(sizeof(_sigstrings) / sizeof(_sigstrings[0])))
        s = _sigstrings[signum];
    if (s == NULL)
        s = "Unknown signal";

    return (char *)s;
} /* strsignal */
