/*
    Copyright (C) 1995-2026, The AROS Development Team. All rights reserved.

    File descriptor handling internals.
*/

#include <aros/debug.h>

#include LC_LIBDEFS_FILE

#include <proto/exec.h>
#include <proto/dos.h>
#include <exec/memory.h>
#include <exec/semaphores.h>
#include <dos/dos.h>
#include <dos/stdio.h>
#include <aros/symbolsets.h>
#include <libraries/fd.h>
#include <proto/fd.h>

#include <string.h>
#include <fcntl.h>
#include <stdlib.h>
#include <unistd.h>
#include <errno.h>

#include "__fdesc.h"
#include "__dos64.h"
#include "__upath.h"

#include <sys/stat.h>

ULONG prot_u2a(mode_t protect);

static int __fdlib_available(struct PosixCIntBase *PosixCBase)
{
    if (PosixCBase->PosixCFDBase == NULL)
        PosixCBase->PosixCFDBase = OpenLibrary("fd.library", 0);

    return PosixCBase->PosixCFDBase != NULL;
}

/* Descriptor numbers belong to a program. A task that works on the table
   of a program it is about to start attaches itself to it as a thread;
   parent is a task of that program, or NULL to detach again. */
void __fd_thread_attach(struct Task *parent)
{
    struct PosixCIntBase *PosixCBase =
        (struct PosixCIntBase *)__aros_getbase_PosixCBase();

    if (__fdlib_available(PosixCBase))
    {
        struct Library *FDBase = PosixCBase->PosixCFDBase;

        FD_ThreadAttach(parent);
    }
}

/*
    errno is the calling thread's (__stdc_geterrnoptr()), which need not be
    the errno of the stdc base this posixc base holds. While the library is
    being opened StdCBase is not set yet and errno cannot be reached.
*/
static void __set_errno(struct PosixCIntBase *PosixCBase, int enval)
{
    if (((struct PosixCBase *)PosixCBase)->StdCBase) {
        errno = enval;
    }
}

/* A pthread worker Task receives its own posixc.library base but the POSIX
   descriptor table belongs to the Process that created it.  __fd_owner()
   resolves the base that actually holds the descriptor array/slots/pool;
   it is the base itself for an ordinary Process or CLI child.  All descriptor
   table accesses go through FD_ARRAY()/FD_SLOTS()/FD_POOL() so a worker sees
   its creator's table. */
static struct PosixCIntBase *__fd_owner(struct PosixCIntBase *PosixCBase)
{
    /* The Task that pretends to be its vfork() child uses the child's table */
    if (PosixCBase->fd_pretend_task && PosixCBase->fd_pretend_task == FindTask(NULL))
        return PosixCBase->fd_pretend_owner;

    return PosixCBase->fd_owner ? PosixCBase->fd_owner : PosixCBase;
}

#define FD_SLOTS(base) (__fd_owner(base)->fd_slots)
#define FD_ARRAY(base) (__fd_owner(base)->fd_array)
#define FD_POOL(base)  (__fd_owner(base)->internalpool)

/* Serialise access to the shared descriptor table against a concurrent
   grow (see __getfdslot). The lock lives in the owning base and is a
   SignalSemaphore, so nested locking within one Task (e.g. __open ->
   __getfdslot -> close -> __setfdesc) is safe. */
#define FD_LOCK(base)   ObtainSemaphore(&__fd_owner(base)->fd_sem)
#define FD_UNLOCK(base) ReleaseSemaphore(&__fd_owner(base)->fd_sem)

/* Held in a slot of the table from __getfdslot() until __setfdesc(): the
   number is taken but has no descriptor yet. Numbers that are not reserved
   in fd.library (0..2, and all of them without fd.library) have no other
   record that they are taken. */
static fdesc __fd_reserved;
#define FD_RESERVED (&__fd_reserved)

/* The same, for a number that another subsystem holds in fd.library: this
   table uses it without a reservation of its own (see __getfdslot()). That
   is decided once, when the slot is taken. Whoever holds the number in
   fd.library can change before the descriptor is set, and asking again then
   would make this table treat another table's reservation as its own. */
static fdesc __fd_reserved_local;
#define FD_RESERVED_LOCAL (&__fd_reserved_local)

#define FD_IS_RESERVED(desc) ((desc) == FD_RESERVED || (desc) == FD_RESERVED_LOCAL)

/* TODO: Add locking to make filedesc usage thread safe
   Using vfork()+exec*() filedescriptors may be shared between different
   tasks. Only one DOS file handle is used between shared file descriptors.
   DOS file handles are not thread safe so we should add it here to make it
   thread safe.
   Possible implementation should look carefully at performance impact.
*/

void __getfdarray(APTR *arrayptr, int *slotsptr)
{
    struct PosixCIntBase *PosixCBase =
        (struct PosixCIntBase *)__aros_getbase_PosixCBase();

    *arrayptr = FD_ARRAY(PosixCBase);
    *slotsptr = FD_SLOTS(PosixCBase);
}

void __setfdarray(APTR array, int slots)
{
    struct PosixCIntBase *PosixCBase =
        (struct PosixCIntBase *)__aros_getbase_PosixCBase();

    FD_ARRAY(PosixCBase) = array;
    FD_SLOTS(PosixCBase) = slots;
}

void __setfdarraybase(struct PosixCIntBase *PosixCBase2)
{
    struct PosixCIntBase *PosixCBase =
        (struct PosixCIntBase *)__aros_getbase_PosixCBase();

    FD_ARRAY(PosixCBase) = FD_ARRAY(PosixCBase2);
    FD_SLOTS(PosixCBase) = FD_SLOTS(PosixCBase2);
}

int __getfdslots(void)
{
    struct PosixCIntBase *PosixCBase =
        (struct PosixCIntBase *)__aros_getbase_PosixCBase();

    return FD_SLOTS(PosixCBase);
}

fdesc *__getfdesc(register int fd)
{
    struct PosixCIntBase *PosixCBase =
        (struct PosixCIntBase *)__aros_getbase_PosixCBase();
    fdesc *local;

    /* Read the slot count and array entry atomically w.r.t. a grow. */
    FD_LOCK(PosixCBase);
    local = ((FD_SLOTS(PosixCBase)>fd) && (fd>=0)) ?
                FD_ARRAY(PosixCBase)[fd] : NULL;
    FD_UNLOCK(PosixCBase);

    if (FD_IS_RESERVED(local))
        local = NULL;

    /* Standard streams (0..2) are always process-local. */
    if (fd >= 0 && fd <= STDERR_FILENO)
        return local;

    /* For fd > 2 fd.library is the authority on descriptor ownership.  If it
       says this number is owned by another subsystem (e.g. a bsdsocket
       socket) or is free, any local fd_array entry is stale - the descriptor
       is not a posixc file.  Returning NULL lets the caller dispatch through
       the owner's hooks instead of acting on a wrong file. */
    if (fd > STDERR_FILENO && __fdlib_available(PosixCBase)) {
        struct Library *FDBase = PosixCBase->PosixCFDBase;
        /* A descriptor that was put on a number another subsystem holds
           (see __getfdslot()) is this table's meaning of the number. */
        if (!(local && local->fdlocal) && FD_GetOwner(fd) != FD_OWNER_POSIXC)
            return NULL;
    }

    return local;
}

const struct fd_hooks *__getfdhooks(int fd, APTR *datap)
{
    struct PosixCIntBase *PosixCBase =
        (struct PosixCIntBase *)__aros_getbase_PosixCBase();
    struct Library *FDBase;
    fd_owner_t owner;
    const struct fd_hooks *hooks;

    if (fd < 0 || !__fdlib_available(PosixCBase))
        return NULL;

    FDBase = PosixCBase->PosixCFDBase;

    /* A plain posixc file descriptor is served from the local fd array; only
       descriptors owned by another subsystem (e.g. bsdsocket sockets) are
       dispatched through their registered hooks. */
    owner = FD_GetOwner(fd);
    hooks = (owner == FD_OWNER_NONE || owner == FD_OWNER_POSIXC)
              ? NULL : FD_GetOwnerHooks(owner);
    if (owner == FD_OWNER_NONE || owner == FD_OWNER_POSIXC)
        return NULL;

    if (hooks && datap)
        *datap = FD_GetData(fd);

    return hooks;
}

void __setfdesc(register int fd, fdesc *desc)
{
    struct PosixCIntBase *PosixCBase =
        (struct PosixCIntBase *)__aros_getbase_PosixCBase();

    /* FIXME: Check if fd is in valid range... */
    if (fd < 0)
        return;

    /* Publish the slot pointer under the table guard so a concurrent grow
       (which reallocates the array) cannot write into a stale array. */
    fdesc *old;

    FD_LOCK(PosixCBase);
    old = FD_ARRAY(PosixCBase)[fd];
    FD_ARRAY(PosixCBase)[fd] = desc;
    FD_UNLOCK(PosixCBase);

    /* Standard streams (0..2) are inherited DOS handles kept process-local;
       they are never published in fd.library, whose descriptor numbers are
       system-wide.  Publishing them there would collide with the stdio of
       other processes (and with sockets allocated by bsdsocket.library). */
    if (fd > STDERR_FILENO && __fdlib_available(PosixCBase)) {
        struct Library *FDBase = PosixCBase->PosixCFDBase;
        if (desc)
        {
            /* Not reserved for posixc: the number is held by another
               subsystem and the descriptor is local to this table. */
            if (old == FD_RESERVED_LOCAL)
                desc->fdlocal = 1;
            else if (FD_SetData(fd, FD_OWNER_POSIXC, desc) != 0)
                desc->fdlocal = 1;
        }
        else if (!(old == FD_RESERVED_LOCAL
                   || (old && old != FD_RESERVED && old->fdlocal)))
            FD_Free(fd, FD_OWNER_POSIXC);
    }
}

/* Take a descriptor out of the table and free its number. Looking it up and
   removing it is one step under the table lock: of two Tasks that close the
   same number only one gets it, and a descriptor that is in the table always
   has a counted reference to its fcb. Returns NULL when fd is no posixc
   descriptor. The caller owns the result. */
fdesc *__take_fdesc(int fd)
{
    struct PosixCIntBase *PosixCBase =
        (struct PosixCIntBase *)__aros_getbase_PosixCBase();
    fdesc *desc;

    FD_LOCK(PosixCBase);
    desc = __getfdesc(fd);
    if (desc)
        __setfdesc(fd, NULL);
    FD_UNLOCK(PosixCBase);

    return desc;
}

/* The fcb of a descriptor, with a reference of its own for the caller, who
   gives it back with __fcb_close(). NULL when fd is no posixc descriptor. */
fcb *__getfcb(int fd)
{
    struct PosixCIntBase *PosixCBase =
        (struct PosixCIntBase *)__aros_getbase_PosixCBase();
    fdesc *desc;
    fcb *f = NULL;

    FD_LOCK(PosixCBase);
    desc = __getfdesc(fd);
    if (desc)
    {
        f = desc->fcb;
        __fcb_retain(f);
    }
    FD_UNLOCK(PosixCBase);

    return f;
}

/* Is fh the output or error stream the calling process has now? */
static BOOL is_process_handle(BPTR fh)
{
    const struct Process *me = (const struct Process *)FindTask(NULL);

    return me->pr_Task.tc_Node.ln_Type == NT_PROCESS
        && (fh == me->pr_COS || fh == me->pr_CES);
}

/* Give back a reference to an fcb; the last one closes the file. This can
   wait for I/O that another Task has running on the file, so it must not be
   called with the descriptor table locked: that Task may be waiting for
   something a third one has to do with another descriptor. */
void __fcb_close(fcb *f)
{
    const struct PosixCIntBase *PosixCBase =
        (const struct PosixCIntBase *)__aros_getbase_PosixCBase();

    /* Only the last descriptor on the fcb waits for I/O that is still
       running on the handle (io_lock) before it closes it: another
       descriptor of the same file, held by a child or left by dup(), goes
       without waiting for a read that a Task is blocked in. When the count
       reaches zero no other Task holds a reference, so releasing the lock
       immediately before FreeVec() is safe. */
    if (__fcb_release(f) == 0)
    {
        __fcb_lock(f);
        /* Due to a *stupid* behaviour of the dos.library we cannot handle closing failures cleanly :-(
        if (
            !(f->privflags & _FCB_DONTCLOSE_FH) &&
            !Close(f->handle)
        )
        {
            f->opencount++;
            errno = __stdc_ioerr2errno(IoErr());

            return -1;
        }
        */
        /* FIXME: Damn dos.library! We cannot report the error code correctly! This oughta change someday... */
        /* Since the dos.library destroys the file handle anyway, even if the closing fails, we cannot
           report the error code correctly, so just close the file and get out of here */

        if (!(f->privflags & _FCB_DONTCLOSE_FH))
        {
            // don't close directories because we don't Open() them.
            if (f->privflags & _FCB_ISDIR)
            {
                UnLock(f->handle);
            }
            else
            {
                char *datename = NULL;

                /* The date that utimes() set while the file was open */
                if (f->closedate != NULL
                    && (datename = AllocVec(1024, MEMF_ANY)) != NULL
                    && !NameFromFH(f->handle, datename, 1024))
                {
                    FreeVec(datename);
                    datename = NULL;
                }

                Close(f->handle);

                if (datename != NULL)
                {
                    SetFileDate(datename, f->closedate);
                    FreeVec(datename);
                }
            }
        }
        else if (f->flags & (O_WRONLY | O_RDWR))
        {
            /* The handle belongs to someone else and stays open: what was
               written through it must not stay behind in its buffer, to
               come out after what its owner writes next.
               A library's base can outlive that owner: it is closed when
               the library is expunged, by whichever task ran the low-memory
               handlers, and the handle may be freed memory by then. While
               a base goes away, flush only what is still this process's. */
            if (!(PosixCBase->flags & EXIT_FD) || is_process_handle(f->handle))
                Flush(f->handle);
        }

        __fcb_unlock(f);
        __flock_release(f);
        FreeVec(f->closedate);
        FreeVec(f);
    }
}

int __getfirstfd(register int startfd)
{
    struct PosixCIntBase *PosixCBase =
        (struct PosixCIntBase *)__aros_getbase_PosixCBase();

    FD_LOCK(PosixCBase);
    struct Library *FDBase =
        __fdlib_available(PosixCBase) ? PosixCBase->PosixCFDBase : NULL;

    while ((startfd < FD_SLOTS(PosixCBase) && FD_ARRAY(PosixCBase)[startfd]) ||
           (FDBase && FD_Check(startfd) != 0))
        startfd++;

    FD_UNLOCK(PosixCBase);
    return startfd;
}

/* Close the file of a descriptor that was replaced in the table */
static void __discard_fdesc(fdesc *desc)
{
    if (desc)
    {
        fcb *f = desc->fcb;

        __free_fdesc(desc);
        __fcb_close(f);
    }
}

static int __getfdslot_from(int wanted_fd, int startfd)
{
    struct PosixCIntBase *PosixCBase =
        (struct PosixCIntBase *)__aros_getbase_PosixCBase();
    LONG error;
    int local_only = 0;
    int keep = 0;
    fdesc *old = NULL;

    /* Hold the table guard across the grow below: the realloc+free must not
       run while another Task is indexing the array. */
    FD_LOCK(PosixCBase);

    if (wanted_fd == __FD_FIRSTFREE)
        wanted_fd = __getfirstfd(startfd);

    if (wanted_fd>=FD_SLOTS(PosixCBase))
    {
        void *tmp;

        /* Note: internalpool is created with MEMF_CLEAR (see __posixc_init.c),
           so AllocPooled() returns zeroed memory - the slots above the copied
           range are already NULL. Do not call memset()/other stdc helpers
           here: __getfdslot() runs during posixc OpenLib (via __init_stdfiles)
           before stdc.library's relbase is available. */
        tmp = AllocPooled(FD_POOL(PosixCBase), (wanted_fd+1)*sizeof(fdesc *));

        if (!tmp) {
            FD_UNLOCK(PosixCBase);
            __set_errno(PosixCBase, ENOMEM);
            return -1;
        }

        if (FD_ARRAY(PosixCBase))
        {
            size_t size = FD_SLOTS(PosixCBase)*sizeof(fdesc *);
            CopyMem(FD_ARRAY(PosixCBase), tmp, size);
            FreePooled(FD_POOL(PosixCBase), FD_ARRAY(PosixCBase), size);
        }

        FD_ARRAY(PosixCBase) = tmp;
        FD_SLOTS(PosixCBase) = wanted_fd+1;
    }
    else if (wanted_fd < 0)
    {
        FD_UNLOCK(PosixCBase);
        __set_errno(PosixCBase, EINVAL);
        return -1;
    }
    else if (FD_IS_RESERVED(FD_ARRAY(PosixCBase)[wanted_fd]))
    {
        /* Another Task is opening this number */
        FD_UNLOCK(PosixCBase);
        __set_errno(PosixCBase, EBUSY);
        return -1;
    }
    else if (FD_ARRAY(PosixCBase)[wanted_fd])
    {
        /* Only the descriptor goes, its number stays reserved for the new
           one. The file is closed below, without the table lock. */
        old = FD_ARRAY(PosixCBase)[wanted_fd];
        if (wanted_fd > STDERR_FILENO && !old->fdlocal
            && __fdlib_available(PosixCBase))
        {
            struct Library *FDBase = PosixCBase->PosixCFDBase;

            /* fd.library must not keep a pointer to the old descriptor */
            keep = (FD_SetData(wanted_fd, FD_OWNER_POSIXC, NULL) == 0);
        }
    }

    /* Still under the lock: until the number is reserved, __getfirstfd() in
       another Task would pick it too. */

    /* Standard streams (0..2) stay process-local; do not reserve their
       numbers in the system-wide fd.library table (see __setfdesc()). */
    if (!keep && wanted_fd > STDERR_FILENO && __fdlib_available(PosixCBase)) {
        struct Library *FDBase = PosixCBase->PosixCFDBase;
        /* A vfork child inherits the parent's descriptor table (__copy_fdarray),
           and dup2() may name a number another table still holds: such a
           number is already reserved system-wide as FD_OWNER_POSIXC, and
           reserving it again fails.  This table takes a reference of its own
           on the reservation instead, which its close() gives back: the
           number stays reserved for the other table until that one closes
           it too. */
        for (;;) {
            fd_owner_t owner;

            error = FD_Reserve(wanted_fd, FD_OWNER_POSIXC, NULL);
            if (error != EBUSY)
                break;

            /* The number can be released, or change owner, between any two
               of these calls: each answer is acted on by itself. */
            owner = FD_GetOwner(wanted_fd);
            if (owner == FD_OWNER_NONE)
                continue;   /* released in between: reserve it */

            if (owner != FD_OWNER_POSIXC) {
                /* fd.library numbers are system-wide. A number held there
                   by another subsystem is as a rule a socket of another
                   process, which must not stop this process from using the
                   number: dup2() and the shell's "exec 5>file" name their
                   target. The descriptor then lives in this table only
                   (fdesc.fdlocal, set in __setfdesc()). */
                error = 0;
                local_only = 1;
                break;
            }

            error = FD_Retain(wanted_fd, FD_OWNER_POSIXC);
            if (error != EBADF)
                break;
            /* the other table released the number in between: reserve it */
        }
        if (error) {
            if (old)
                FD_ARRAY(PosixCBase)[wanted_fd] = NULL;
            FD_UNLOCK(PosixCBase);
            __discard_fdesc(old);
            __set_errno(PosixCBase, error);
            return -1;
        }
    }

    FD_ARRAY(PosixCBase)[wanted_fd] = local_only ? FD_RESERVED_LOCAL : FD_RESERVED;

    FD_UNLOCK(PosixCBase);
    __discard_fdesc(old);
    return wanted_fd;
}

int __getfdslot(int wanted_fd)
{
    return __getfdslot_from(wanted_fd, 0);
}

int __getfreefdslot(int startfd)
{
    return __getfdslot_from(__FD_FIRSTFREE, startfd);
}

LONG __oflags2amode(int flags)
{
    LONG openmode = -1;

    /* filter out invalid modes */
    switch (flags & (O_CREAT|O_TRUNC|O_EXCL))
    {
        case O_EXCL:
        case O_EXCL|O_TRUNC:
            return -1;
    }

    /* Sorted in 'trumping' order. Ie if
     * O_WRITE is on, that overrides O_READ.
     * Similarly, O_CREAT overrides O_WRITE.
     */
    if (flags & O_RDONLY)
        openmode = MODE_OLDFILE;
    if (flags & O_WRONLY)
        openmode = MODE_OLDFILE;
    if (flags & O_RDWR)
        openmode = MODE_OLDFILE;
    if (flags & O_READ)
        openmode = MODE_OLDFILE;
    if (flags & O_WRITE)
        openmode = MODE_READWRITE;
    if (flags & O_CREAT)
        /* Handled later */;
    if (flags & O_APPEND)
        /* Handled later */;
    if (flags & O_TRUNC)
        /* Handled later */;
    if (flags & O_EXEC)
        /* Ignored */;
    if (flags & O_NONBLOCK)
        /* Ignored */;

    return openmode;
}

/* The descriptor that /dev/stdin, /dev/stdout or /dev/stderr names, or -1 */
static int __devstdfd(const char *path)
{
    if (strncmp(path, "/dev/std", 8) == 0)
    {
        if (strcmp(path + 8, "in") == 0)
            return STDIN_FILENO;
        if (strcmp(path + 8, "out") == 0)
            return STDOUT_FILENO;
        if (strcmp(path + 8, "err") == 0)
            return STDERR_FILENO;
    }

    return -1;
}

int __open(int wanted_fd, const char *pathname, int flags, int mode)
{
    struct PosixCIntBase *PosixCBase =
        (struct PosixCIntBase *)__aros_getbase_PosixCBase();

    BPTR fh = BNULL, lock = BNULL;
    fdesc *currdesc = NULL;
    int reserved_fd = 0;
    fcb *cblock = NULL;
    struct FileInfoBlock *fib = NULL;
    LONG  openmode = __oflags2amode(flags);

    if (PosixCBase->doupath && pathname[0] == '\0')
    {
        /* On *nix "" is not really a valid file name.  */
        __set_errno(PosixCBase, ENOENT);
        return -1;
    }

    /*
     * /dev/stdin, /dev/stdout and /dev/stderr are the caller's own
     * descriptors 0, 1 and 2, whatever they are open on: opening one
     * gives another descriptor for the same open file.
     */
    if (PosixCBase->doupath)
    {
        int stdfd = __devstdfd(pathname);

        if (stdfd >= 0)
            return (wanted_fd == __FD_FIRSTFREE) ? __dupfd_from(stdfd, 0, 0) : dup2(stdfd, wanted_fd);
    }

    pathname = __path_u2a(pathname);
    if (!pathname) return -1;

    D(bug("__open: entering, wanted fd = %d, path = %s, flags = %d, mode = %d\n", wanted_fd, pathname, flags, mode));

    if (openmode == -1)
    {
        __set_errno(PosixCBase, EINVAL);
        D(bug( "__open: bad mode, exiting with error EINVAL\n"));
        return -1;
    }

    cblock = AllocVec(sizeof(fcb), MEMF_ANY | MEMF_CLEAR);
    if (!cblock) { D(bug("__open: no memory [1]\n")); goto err; }
    InitSemaphore(&cblock->io_lock);
    currdesc = __alloc_fdesc();
    if (!currdesc) { D(bug("__open: no memory [2]\n")); goto err; }
    currdesc->fdflags = 0;
    currdesc->fcb = cblock;

    wanted_fd = __getfdslot(wanted_fd);
    if (wanted_fd == -1) { D(bug("__open: no free fd\n")); goto err; }
    reserved_fd = 1;

    /*
     * In case of file system, test existance of file. Non-file system handlers (i.e CON:)
     * support opening a file while not supporting locking.
     */
    /* (handlers differ in how they say yes: DOSTRUE, or just non-zero) */
    if(IsFileSystem(pathname) != DOSFALSE)
    {
        lock = Lock((char *)pathname, SHARED_LOCK);
        if (!lock)
        {
            if (IoErr() == ERROR_OBJECT_WRONG_TYPE)
            {
                /*
                   Needed for sfs file system which reports this error number on a
                   Lock aaa/bbb/ccc with bbb being a file instead of a directory.
                */
                __set_errno(PosixCBase, ENOTDIR);
                goto err;
            }

            if
            (
                (IoErr() != ERROR_OBJECT_NOT_FOUND) ||
                /* If the file doesn't exist and the flag O_CREAT is not set return an error */
                (IoErr() == ERROR_OBJECT_NOT_FOUND && !(flags & O_CREAT))
            )
            {
                __set_errno(PosixCBase, __stdc_ioerr2errno(IoErr()));
                goto err;
            }
        }
        else
        {
            /* If the file exists, but O_EXCL is set, then return an error */
            if (flags & O_EXCL)
            {
                __set_errno(PosixCBase, EEXIST);
                goto err;
            }

            fib = AllocDosObject(DOS_FIB, NULL);
            if (!fib)
            {
                __set_errno(PosixCBase, __stdc_ioerr2errno(IoErr()));
               goto err;
            }

            if (!Examine(lock, fib))
            {
                /*
                    The filesystem in which the file resides doesn't support
                    the EXAMINE action. It might be broken or might also not
                    be a filesystem at all. So let's assume the file is not a
                    diretory.
               */
               fib->fib_DirEntryType = 0;
            }

            /* FIXME: implement softlink handling */

            /* Check if it's a directory or a softlink.
               Softlinks are not handled yet, though */
            if (fib->fib_DirEntryType > 0)
            {
                /* A directory cannot be opened for writing */
                if (openmode != MODE_OLDFILE)
                {
                    __set_errno(PosixCBase, EISDIR);
                    goto err;
                }

                fh = lock;
                FreeDosObject(DOS_FIB, fib);
                currdesc->fcb->privflags |= _FCB_ISDIR;

                goto success;
            }
            FreeDosObject(DOS_FIB, fib);
            fib = NULL;
        }
    }

    /* O_DIRECTORY: only an existing directory may be opened */
    if (flags & O_DIRECTORY)
    {
        __set_errno(PosixCBase, lock ? ENOTDIR : ENOENT);
        goto err;
    }

    /* the file exists and it's not a directory or the file doesn't exist */

    if (lock)
    {
        UnLock(lock);
        lock = BNULL;
    }
    else
    {
        /* Handle O_CREAT (creates the file only if it does not exist) */
        if (flags & O_CREAT)
        {
            BPTR tmp = Open((char *)pathname, MODE_NEWFILE);
            if (tmp != BNULL)
            {
                Close(tmp);
                /* The new file gets the permissions asked for, less the
                   umask - not the execute bit a new AmigaDOS file has. A
                   mode without owner write is left alone: the file is
                   opened for writing right below. */
                if ((mode & ~PosixCBase->umask) & S_IWUSR)
                    SetProtection((char *)pathname,
                                  prot_u2a(mode & ~PosixCBase->umask & 07777));
            }
            /* File is closed as O_CREAT does not define access
             * mode. This is handled by R/W modes.
             */
        }
    }

    if (!(fh = Open((char *)pathname, openmode)))
    {
        ULONG ioerr = IoErr();
        D(bug("__open: Open ioerr=%d\n", ioerr));
        __set_errno(PosixCBase, __stdc_ioerr2errno(ioerr));
        goto err;
    }

    /* Allow opening NIL: (/dev/null) regardless of additional flags/modes */
    if (!strcasecmp(pathname, "NIL:"))
        goto success;

    /* Handle O_TRUNC */
    if ((flags & O_TRUNC) && (flags & (O_RDWR | O_WRONLY)))
    {
        if(SetFileSize(fh, 0, OFFSET_BEGINNING) != 0)
        {
            ULONG ioerr = IoErr();
            /* Ignore error if ACTION_SET_FILE_SIZE is not implemented */
            if(ioerr != ERROR_NOT_IMPLEMENTED &&
               ioerr != ERROR_ACTION_NOT_KNOWN)
            {
                D(bug("__open: SetFileSize ioerr=%d\n", ioerr));
                __set_errno(PosixCBase, __stdc_ioerr2errno(ioerr));
                goto err;
            }
        }
    }

    /* Handle O_APPEND */
    if ((flags & O_APPEND) && (flags & (O_RDWR | O_WRONLY)))
    {
        if(Seek(fh, 0, OFFSET_END) != 0) {
            __set_errno(PosixCBase, __stdc_ioerr2errno(IoErr()));
            goto err;
        }
    }


success:
    currdesc->fcb->handle    = fh;
    currdesc->fcb->flags     = flags;
    currdesc->fcb->opencount = 1;
    if (flags & O_CLOEXEC)
        currdesc->fdflags |= FD_CLOEXEC;

    /* Detect 64-bit filesystem support once, and cache it in the fcb */
    if (!(currdesc->fcb->privflags & _FCB_ISDIR))
        __dos64_probe(currdesc->fcb);

    __setfdesc(wanted_fd, currdesc);

    D(bug("__open: exiting fd=%d\n", wanted_fd));

    return wanted_fd;

err:
    if (fib) FreeDosObject(DOS_FIB, fib);
    FreeVec(cblock);
    if (currdesc) __free_fdesc(currdesc);
    if (fh && fh != lock) Close(fh);
    if (lock) UnLock(lock);
    if (reserved_fd)
        __setfdesc(wanted_fd, NULL);

    D(bug("__open: exiting with error %d\n", errno ));

    return -1;
}

fdesc *__alloc_fdesc(void)
{
    struct PosixCIntBase *PosixCBase =
        (struct PosixCIntBase *)__aros_getbase_PosixCBase();
    fdesc * desc;

    desc = AllocPooled(FD_POOL(PosixCBase), sizeof(fdesc));
    if (desc)
    {
        desc->allocpool = FD_POOL(PosixCBase);
        desc->fdlocal = 0;
    }

    D(bug("Allocated fdesc %x from %x pool\n", desc, FD_POOL(PosixCBase)));

    return desc;
}

void __free_fdesc(fdesc *desc)
{
    struct PosixCIntBase *PosixCBase =
        (struct PosixCIntBase *)__aros_getbase_PosixCBase();
    /* A descriptor table can cross posixc instances during vfork/launcher
       handoff; free each fdesc to the pool that actually allocated it. */
    APTR pool = desc->allocpool ? desc->allocpool : FD_POOL(PosixCBase);

    D(bug("Freeing fdesc %x from %x pool\n", desc, pool));
    FreePooled(pool, desc, sizeof(fdesc));
}

static void stderrlogic(struct Process *me, fcb *fcb)
{
    if ((fcb->handle != BNULL) && !(fcb->privflags & _FCB_DONTCLOSE_FH))
        Close(fcb->handle);
    if (me->pr_CES != BNULL)
    {
        fcb->handle = me->pr_CES;
        fcb->privflags |= _FCB_DONTCLOSE_FH;
    }
    else
    {
        fcb->handle = Open("NIL:", MODE_OLDFILE);
        fcb->privflags &= ~_FCB_DONTCLOSE_FH;
    }
    /* stderr is expected to be unbuffered for POSIX. */
    SetVBuf(fcb->handle, NULL, BUF_NONE, -1);
}

/* FIXME: perhaps this has to be handled in a different way...  */
int __init_stdfiles(struct PosixCIntBase *PosixCBase)
{
    struct Process *me;
    fcb *infcb = NULL, *outfcb = NULL, *errfcb = NULL;
    fdesc *indesc=NULL, *outdesc=NULL, *errdesc=NULL;
    int res = __getfdslot(2);

    if
    (
        res == -1                           ||
        !(infcb  = AllocVec(sizeof(fcb), MEMF_ANY | MEMF_CLEAR)) ||
        !(indesc  = __alloc_fdesc()) ||
        !(outfcb = AllocVec(sizeof(fcb), MEMF_ANY | MEMF_CLEAR)) ||
        !(outdesc = __alloc_fdesc()) ||
        !(errfcb = AllocVec(sizeof(fcb), MEMF_ANY | MEMF_CLEAR)) ||
        !(errdesc = __alloc_fdesc())
    )
    {
        FreeVec(infcb);
        if(indesc)
            __free_fdesc(indesc);
        FreeVec(outfcb);
        if(outdesc)
            __free_fdesc(outdesc);
        FreeVec(errfcb);
        if(errdesc)
            __free_fdesc(errdesc);
        SetIoErr(ERROR_NO_FREE_STORE);
        return 0;
    }

    me = (struct Process *)FindTask (NULL);

    infcb->handle = Input();
    InitSemaphore(&infcb->io_lock);
    InitSemaphore(&outfcb->io_lock);
    InitSemaphore(&errfcb->io_lock);

    infcb->flags  = O_RDONLY;
    infcb->opencount = 1;
    /* Remove (remaining) command line args on first read */
    infcb->privflags = _FCB_FLUSHONREAD;
    infcb->privflags |= _FCB_DONTCLOSE_FH;
    indesc->fcb = infcb;
    indesc->fdflags = 0;
    D(bug("[__init_stdfiles]Input(): %p, infcb->handle: %p\n",
          BADDR(Input()), BADDR(infcb->handle)
    ));

    outfcb->handle = Output();
    outfcb->flags = O_WRONLY | O_APPEND;
    outfcb->opencount = 1;
    outfcb->privflags |= _FCB_DONTCLOSE_FH;
    outdesc->fcb = outfcb;
    outdesc->fdflags = 0;
    D(bug("[__init_stdfiles]Output(): %p, outfcb->handle: %p\n",
          BADDR(Output()), BADDR(outfcb->handle)
    ));

    errfcb->privflags = 0;
    stderrlogic(me, errfcb);
    errfcb->flags = O_WRONLY | O_APPEND;
    errfcb->opencount = 1;
    errdesc->fcb = errfcb;
    errdesc->fdflags = 0;
    D(bug("[__init_stdfiles]me->pr_CES: %p, errfcb->handle: %p\n",
          BADDR(me->pr_CES), BADDR(errfcb->handle)
    ));

    /* Std streams may be redirected to files; detect 64-bit support */
    __dos64_probe(infcb);
    __dos64_probe(outfcb);
    __dos64_probe(errfcb);

    FD_ARRAY(PosixCBase)[STDIN_FILENO]  = indesc;
    FD_ARRAY(PosixCBase)[STDOUT_FILENO] = outdesc;
    FD_ARRAY(PosixCBase)[STDERR_FILENO] = errdesc;

    return 1;
}

static int __copy_fdarray(fdesc **__src_fd_array, int fd_slots)
{
    struct PosixCIntBase *PosixCBase =
        (struct PosixCIntBase *)__aros_getbase_PosixCBase();
    int i;
    
    for(i = fd_slots - 1; i >= 0; i--)
    {
        if(__src_fd_array[i] && !FD_IS_RESERVED(__src_fd_array[i]))
        {
            int local_only;

            if(__getfdslot(i) != i)
                return 0;

            /* whether this table holds a reservation of its own for the
               number is this table's matter, not the source's */
            local_only = (FD_ARRAY(PosixCBase)[i] == FD_RESERVED_LOCAL);

            if((FD_ARRAY(PosixCBase)[i] = __alloc_fdesc()) == NULL)
                return 0;

            FD_ARRAY(PosixCBase)[i]->fdflags = __src_fd_array[i]->fdflags;
            FD_ARRAY(PosixCBase)[i]->fdlocal = local_only;
            FD_ARRAY(PosixCBase)[i]->fcb = __src_fd_array[i]->fcb;
            /* The source (parent) may still be using this fcb, a thread of
               it even waiting in a read on it: count the new descriptor
               without waiting for that I/O. */
            __fcb_retain(FD_ARRAY(PosixCBase)[i]->fcb);
        }
    }

    return 1;
}

int __init_fd(struct PosixCIntBase *PosixCBase)
{
    struct PosixCIntBase *pPosixCBase =
        (struct PosixCIntBase *)__GM_GetBaseParent(PosixCBase);
    struct Task *task = FindTask(NULL);

    D(bug("Found parent PosixCBase %p with flags 0x%x\n",
          pPosixCBase, pPosixCBase ? pPosixCBase->flags : 0
    ));

    /* Initialise this base's own table lock up front, before any descriptor
       call can reach FD_LOCK: the owner path's __init_stdfiles() below takes
       it via __getfdslot(), and a borrower's later fdopen() (from
       __init_stdio, a lower OpenLib priority that runs afterwards) takes it
       via __getfdesc().  A borrower normally locks the owner's lock through
       __fd_owner(), leaving its own unused - but every base keeping its own
       initialised means a lookup that resolves to self (a borrower whose
       owner is not yet resolved) never obtains an uninitialised semaphore.
       This was the "ObtainSemaphore called on a not initialized semaphore"
       seen for pthread workers under load. */
    InitSemaphore(&PosixCBase->fd_sem);

    /* A worker that says it is one is one, whatever its creator's base is
       flagged with: another task of the program may be in vfork() while the
       worker is created. */
    if (pPosixCBase &&
        (__posixc_thread_opening() ||
         (!(pPosixCBase->flags & (VFORK_PARENT | EXEC_PARENT)) &&
          (task->tc_Node.ln_Type == NT_TASK ||
           (task->tc_Node.ln_Type == NT_PROCESS &&
            ((struct Process *)task)->pr_CLI == BNULL)))))
    {
        /*
         * pthread workers are implemented by CreateNewProcTags(NP_Entry) and
         * therefore appear as CLI-less Exec Processes (some alternate thread
         * implementations use plain Tasks).  They receive a distinct per-task
         * posixc.library base, but the POSIX file descriptors belong to the
         * creator Process.  Route descriptor lookups and allocation through
         * the creator's owning base while retaining this task's own errno,
         * stdio, signal mask and other per-base state.
         *
         * A CLI child (a vfork launcher runs with NP_Cli=TRUE) takes the
         * independent table path below.
         */
        PosixCBase->fd_owner = __fd_owner(pPosixCBase);
        return TRUE;
    }

    PosixCBase->fd_owner = PosixCBase;

    if (pPosixCBase && (pPosixCBase->flags & (VFORK_PARENT | EXEC_PARENT)))
    {
        /* VFORK_PARENT use case - child manipulates file descriptors prior to calling exec* */
        /* The argument line of an exec()ed program is not in the buffer of
           this standard input: exec() runs the program with an input stream
           structure of its own. */
        /* A pthread worker that called vfork() has no table of its own: the
           descriptors are in the table of the Process that created it. */
        struct PosixCIntBase *oPosixCBase = __fd_owner(pPosixCBase);
        int copied;

        ObtainSemaphore(&oPosixCBase->fd_sem);
        copied = __copy_fdarray(oPosixCBase->fd_array, oPosixCBase->fd_slots);
        ReleaseSemaphore(&oPosixCBase->fd_sem);
        return copied;
    }
    else
        return __init_stdfiles(PosixCBase);
}

void __exit_fd(struct PosixCIntBase *PosixCBase)
{
    int i;

    /* A pthread worker shares its creator Process' descriptor table; the
       creator owns and closes it, so a worker must not tear it down. */
    if (__fd_owner(PosixCBase) != PosixCBase)
        return;

    PosixCBase->flags |= EXIT_FD;

    i = FD_SLOTS(PosixCBase);
    while (i)
    {
        if (FD_ARRAY(PosixCBase)[--i])
            close(i);
    }
}

void __close_on_exec_fdescs(void)
{
    struct PosixCIntBase *PosixCBase =
        (struct PosixCIntBase *)__aros_getbase_PosixCBase();
    int i;
    fdesc *fd;

    for (i = FD_SLOTS(PosixCBase) - 1; i >= 0; i--)
    {
        if ((fd = __getfdesc(i)) != NULL)
        {
            D(bug("__close_fdesc_on_exec: checking fd %d\n", i));
            if (fd->fdflags & FD_CLOEXEC)
            {
                D(bug("__close_fdesc_on_exec: closing fd %d\n", i));
                close(i);
            }
        }
    }
}

#include <stdio.h>

void __updatestdio(void)
{
    struct PosixCIntBase *PosixCBase =
        (struct PosixCIntBase *)__aros_getbase_PosixCBase();
    struct Process *me;
    fcb *fcb = NULL;

    me = (struct Process *)FindTask(NULL);

    fflush(((struct PosixCBase *)PosixCBase)->_stdin);
    fflush(((struct PosixCBase *)PosixCBase)->_stdout);
    fflush(((struct PosixCBase *)PosixCBase)->_stderr);

    fcb = FD_ARRAY(PosixCBase)[STDIN_FILENO]->fcb;
    fcb->handle = Input();

    fcb = FD_ARRAY(PosixCBase)[STDOUT_FILENO]->fcb;
    fcb->handle = Output();

    fcb = FD_ARRAY(PosixCBase)[STDERR_FILENO]->fcb;
    stderrlogic(me, fcb);
}

ADD2OPENLIB(__init_fd, 2);
ADD2CLOSELIB(__exit_fd, 2);
