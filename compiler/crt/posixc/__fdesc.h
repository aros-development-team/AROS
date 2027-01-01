#ifndef ___FDESC_H
#define ___FDESC_H

/*
    Copyright (C) 1995-2026, The AROS Development Team. All rights reserved.
    $Id$

    Desc: file descriptors handling internals - header file
    Lang: english
*/

#include <dos/dos.h>
#include <exec/semaphores.h>
#include <exec/lists.h>

struct __flock_file;

/* file control block - one per file handle */
typedef struct _fcb
{
    BPTR handle;// if privflags has flag _FCB_ISDIR: BCPL pointer to struct FileLock
                // otherwise: BCPL pointer to struct FileHandle
    int  flags;
    unsigned int opencount;
    unsigned int privflags;
    /* Serialises DOS operations on the shared handle. A single fcb (one DOS
       FileHandle) is shared between descriptors that are dup'd, inherited
       across vfork()/exec*(), or reached from pthread workers through the
       creator's descriptor table. DOS FileHandles carry buffer/position
       state and are not safe for concurrent use, so read/write serialise
       on this. Initialised at fcb creation. */
    struct SignalSemaphore io_lock;
    /* flock(): an advisory lock belongs to the open file description, so it
       is kept here and released when the last descriptor is closed. Guarded
       by the flock registry lock (flock.c), not by io_lock. */
    struct MinNode flock_node;          /* in the file's list of holders */
    struct __flock_file *flock_file;    /* NULL when no lock is held */
    struct Task *flock_task;            /* Task that obtained the lock */
    int flock_mode;                     /* LOCK_SH or LOCK_EX */
    /* Position set by lseek() beyond the end of the file, 0 when none (a
       position past EOF is never 0). POSIX lseek() does not change the
       file, so the DOS handle stays where it was and the gap is only
       zero-filled when data is written there; reads at the position see
       EOF. Maintained by the __dos64 helpers under io_lock. */
    QUAD seekpastend;
    /* Date to give the file when it is closed, NULL when none: utimes() on
       a file that is open for writing here. DOS stamps a written file when
       it is closed, which would replace the date that was set. */
    struct DateStamp *closedate;

} fcb;

#include <proto/exec.h>
/* Serialise a whole POSIX/stdio operation against concurrent use of the
   same shared DOS handle. Recursive (SignalSemaphore), so a syscall may
   hold it across a sequence that itself calls the __dos64_* primitives
   (which also lock). A NULL/absent handle needs no serialisation. */
static inline void __fcb_lock(fcb *f)   { if (f) ObtainSemaphore(&f->io_lock); }
static inline void __fcb_unlock(fcb *f) { if (f) ReleaseSemaphore(&f->io_lock); }

/* Count the descriptors on an fcb. io_lock is not taken for this: a Task
   that waits in a read holds it for as long as the read takes, and a
   descriptor must be dup'd, inherited or closed meanwhile (a child started
   while a thread of the program reads a pipe inherits that pipe). The
   descriptors of one fcb belong to several programs, which run on
   different CPUs: the count is changed atomically. Where the CPU has no
   lock-free atomic add (the 68000), the system has one CPU and Forbid()
   is enough. Both return the new count. */
static inline unsigned int __fcb_retain(fcb *f)
{
#if __GCC_ATOMIC_INT_LOCK_FREE == 2
    return __atomic_add_fetch(&f->opencount, 1, __ATOMIC_SEQ_CST);
#else
    unsigned int count;

    Forbid();
    count = ++f->opencount;
    Permit();

    return count;
#endif
}

static inline unsigned int __fcb_release(fcb *f)
{
#if __GCC_ATOMIC_INT_LOCK_FREE == 2
    return __atomic_sub_fetch(&f->opencount, 1, __ATOMIC_SEQ_CST);
#else
    unsigned int count;

    Forbid();
    count = --f->opencount;
    Permit();

    return count;
#endif
}

/* privflags */
#define _FCB_ISDIR        ((unsigned int)1<<0)
#define _FCB_DONTCLOSE_FH ((unsigned int)1<<1)
#define _FCB_FLUSHONREAD  ((unsigned int)1<<2)
#define _FCB_CONSOLERAW   ((unsigned int)1<<3)
#define _FCB_FH64         ((unsigned int)1<<14)
#define _FCB_FS64         ((unsigned int)1<<15)

#define FLUSHONREADCHECK                                                \
    if (__builtin_expect(fdesc->fcb->privflags & _FCB_FLUSHONREAD, 0))  \
    {                                                                   \
        fdesc->fcb->privflags &= ~_FCB_FLUSHONREAD;                     \
        __fcb_lock(fdesc->fcb);                                         \
        Flush(fdesc->fcb->handle);                                      \
        __fcb_unlock(fdesc->fcb);                                       \
    }

/* file descriptor structure - one per descriptor */
typedef struct _fdesc
{
    fcb  *fcb;
    int  fdflags;
    int  fdlocal;     /* the number is not reserved in fd.library for this
                         descriptor: another subsystem holds it there (a
                         socket of another process), and this descriptor
                         stands for the number in this table only. */
    APTR allocpool;   /* pool this fdesc was allocated from; a descriptor
                         table can cross posixc.library instances during
                         vfork/launcher handoff, so free it to the allocator
                         it came from rather than the current base's pool. */
} fdesc;

struct PosixCIntBase;
int __getfdslots(void);
void __getfdarray(APTR *arrayptr, int *slotsptr);
void __setfdarray(APTR array, int slots);
void __setfdarraybase(struct PosixCIntBase *PosixCBase2);
fdesc *__getfdesc(register int fd);
void __setfdesc(register int fd, fdesc *fdesc);
fdesc *__take_fdesc(int fd);
fcb *__getfcb(int fd);
void __fcb_close(fcb *f);
int __getfdslot(int wanted_fd);
/* wanted_fd for __getfdslot()/__open(): the lowest free fd, picked and
   reserved under the table lock so two Tasks cannot get the same one */
#define __FD_FIRSTFREE (-2)
/* The same for the lowest free fd that is not below startfd */
int __getfreefdslot(int startfd);
/* Duplicate oldfd to the lowest free fd not below minimum; fdflags are the
   descriptor flags (FD_CLOEXEC) of the new one */
int __dupfd_from(int oldfd, int minimum, int fdflags);
int __getfirstfd(register int startfd);
int __open(int wanted_fd, const char *pathname, int flags, int mode);
void __updatestdio(void);
LONG __oflags2amode(int flags);
fdesc *__alloc_fdesc(void);
void __free_fdesc(fdesc *fdesc);
void __close_on_exec_fdescs(void);
/* Release the flock() lock of a description whose last descriptor is
   being closed (flock.c). */
void __flock_release(fcb *f);

/* Resolve the operation hooks for a descriptor owned by another subsystem
   (e.g. a bsdsocket.library socket) through fd.library.  Returns the hooks
   and, via datap, the owner data to act on; returns NULL for a plain posixc
   file descriptor (handled locally) or when fd.library is unavailable. */
struct fd_hooks;
const struct fd_hooks *__getfdhooks(int fd, APTR *datap);

void __fd_thread_attach(struct Task *parent);

#endif /* ___FDESC_H */
