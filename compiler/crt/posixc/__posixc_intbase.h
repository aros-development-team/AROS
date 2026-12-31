/*
    Copyright (C) 2012-2026, The AROS Development Team. All rights reserved.

    This file defines the private part of PosixCBase.
    This should only be used internally in posixc.library code so
    changes can be made to this structure without breaking backwards
    compatibility.
*/
#ifndef __POSIXC_INTBASE_H
#define __POSIXC_INTBASE_H

#include <libraries/posixc.h>
#include <exec/lists.h>
#include <exec/semaphores.h>
#include <dos/dos.h>
#include <devices/timer.h>

#include <limits.h>
#include <stdint.h>
#include <stdio.h>
#include <locale.h>
#include <wchar.h>
#include <sys/stat.h>
#include <aros/types/sigset_t.h>
#include <pwd.h>

/* Some private structs */
struct __random_state;
struct __env_item;
struct _fdesc;
struct vfork_data;
struct __flock_registry;

struct PosixCIntBase {
    struct PosixCBase PosixCBase;

    /* optional libs */
    struct Library           *PosixCUserGroupBase;
    struct Library           *PosixCFDBase;
    struct Library           *PosixCEntropyBase;    /* entropy.resource, for getentropy() */
    struct Library           *PosixCDOS64Base;      /* dos64.library, for 64-bit file I/O */

    /* common */
    APTR internalpool;
    int32_t flags;

    struct Device *timerBase;
    struct timerequest timerReq;
    struct MsgPort timerPort;

    /* random.c */
    struct __random_state *rs;

    /* getpwuid.c */
    struct passwd pwd;

    /* getpass.c */
    char passbuffer[PASS_MAX];

    /* sigprocmask.c */
    sigset_t   sigmask;

    /* __exec.c */
    BPTR exec_seglist;
    char *exec_args;
    char *exec_taskname;
    APTR exec_pool;
    char **exec_tmparray;
    BPTR exec_oldin, exec_oldout, exec_olderr;
    struct StdCBase *exec_oldstdcbase;

    /* __fdesc.c */
    /* A pthread worker Task gets its own posixc.library base but shares the
       POSIX descriptor table of the Process that created it.  fd_owner points
       at the base that actually owns the fd_array/fd_slots/internalpool used
       for descriptor lookups; it is self for an ordinary Process/CLI child.
       Resolved through __fd_owner() / FD_ARRAY() / FD_SLOTS() / FD_POOL(). */
    struct PosixCIntBase *fd_owner;
    /* While a Task that called vfork() runs as the child (see __vfork.c),
       that Task alone uses the child's descriptor table, fd_pretend_owner.
       The other Tasks of the program share this base and keep using
       fd_owner: a thread that reads meanwhile must not find its descriptor
       missing from the child's table. */
    struct Task *fd_pretend_task;
    struct PosixCIntBase *fd_pretend_owner;
    int fd_slots;
    struct _fdesc **fd_array;
    /* Serialises fd_array/fd_slots access. The descriptor table is shared
       between the owner Process and its pthread workers (fd_owner), which
       run as independent Tasks; without this, one Task growing the table
       (realloc+free in __getfdslot) races a concurrent lookup in another
       and dereferences freed/half-swapped memory. Initialised and held in
       the owner base only; borrowers reach it through __fd_owner(). */
    struct SignalSemaphore fd_sem;

    /* __upath.c */
    char *upathbuf;  /* Buffer that holds intermediate converted paths */
    int doupath;   /* BOOL - does the conversion need to be done?  */
    int parent_does_upath; /* BOOL - parent does upath conversion */

    /* __vfork.c */
    struct vfork_data *vfork_data;

    /* chdir.c/fchdir.c */
    int cd_changed;
    BPTR cd_lock;

    /* flock.c: registry shared by all bases of this library */
    struct __flock_registry *flock_registry;

    /* umask */
    mode_t umask;

    /* __stdio.c */
    struct MinList stdio_files;

    /* setuid.c/getuid.c */
    uid_t uid; /* Real user id of process */
    uid_t euid; /* Effective user id of process */
    /* set(e)gid.c/get(e)gid.c */
    gid_t gid; /* Real group id of process */
    gid_t egid; /* Effective group id of process */

    /* __upath.c, at the end to keep the offsets above: a program linked
       against the global PosixCBase shares it with its pthreads; those Tasks
       convert into their own buffers (upath_others), upathbuf stays with the
       Task that opened the base. */
    struct Task *upath_task;
    struct MinList upath_others;
    struct SignalSemaphore upath_sem;

    /* __threadhook.c: stdc/stdcio bases opened by posixc itself */
    struct StdCBase *own_stdcbase;
    struct StdCIOBase *own_stdciobase;

    /* localeconv_l.c: the struct lconv localeconv_l() returns */
    struct lconv lconv_l;

    /* mbsnrtowcs.c, wcsnrtombs.c: the internal conversion states, used when
       they are given a NULL mbstate_t pointer */
    mbstate_t mbs_mbsnrtowcs;
    mbstate_t mbs_wcsnrtombs;

    size_t upath_size;
};

/* flags; values of flags are power of two so they can be ORed together */

/* When a program is started with the exec functions and from vfork,
   this is indicated in the flags of the library.
   This way the child can use the parent posixc.library during its
   initialization phase */
#define EXEC_PARENT 0x00000001
#define VFORK_PARENT 0x00000002

/* This flag is set by vfork() to correctly report child process ID during
   execution of child code, even though that it's actually executed by parent
   process until execve() is called. */
#define PRETEND_CHILD 0x00000004

/* Set by __exit_fd() while it closes the descriptors of a base that is
   going away. */
#define EXIT_FD 0x00000008

/* __threadhook.c: picks the malloc pool of the stdc bases this task opens */
void __posixc_inherit_mempool(struct StdCBase *StdCBase, int inherit);
struct PosixCIntBase *__posixc_thread_base(void);
int __posixc_thread_opening(void);

/* __upath.c: frees the path buffers of other Tasks (upath_others) */
void __upath_free_others(struct PosixCIntBase *PosixCBase);

#endif //__POSIXC_INTBASE_H
