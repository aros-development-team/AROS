/*
    Copyright (C) 2026, The AROS Development Team. All rights reserved.
*/

/* Tests shared-lock writes through MODE_OLDFILE and MODE_READWRITE
   handles, FileInfoBlock name clamping on long filenames, and
   exclusive-lock refusal alongside ExNext() directory listing.

   Usage: oldfilewrite [directory]     (default T:, give a FAT volume to
                                        test the FAT handler)

   The test creates up to four scratch files in the directory
   (oldfilewrite.<task>.tmp, oldfilewrite.<task>.rw.tmp,
   oldfilewrite.<task>.ex.tmp and a 120-character
   oldfilewrite.<task>.aaa... name where supported) and refuses to run
   without touching anything if any of those names already exists.
   Returns 0 if every check passed, 10 if a check failed and 20 if the
   test could not set itself up (no memory, cannot create or protect its
   files). */

#include <exec/memory.h>
#include <dos/dos.h>
#include <proto/dos.h>
#include <proto/exec.h>

#include <stdio.h>
#include <string.h>

#define SIZE  133
#define BIG   70000     /* more than one cluster on any FAT volume */
#define TOTAL (SIZE + BIG)
#define CUT   65536     /* a cluster boundary for any cluster size */

static int failures;
static char name[256];

static void check(int ok, const char *what)
{
    LONG error = IoErr();

    printf("%s: %s", ok ? "PASS" : "FAIL", what);
    if (!ok)
    {
        printf(" (error %ld)", (long)error);
        failures++;
    }
    printf("\n");
}

/* The test's own I/O, not a check: the caller stops if it fails */
static BPTR setup_open(LONG mode)
{
    BPTR fh = Open(name, mode);

    if (fh == BNULL)
        printf("SETUP: cannot open %s in mode %ld (error %ld)\n", name,
            (long)mode, (long)IoErr());
    return fh;
}

static void close_fh(BPTR *fh, const char *what)
{
    check(Close(*fh), what);
    *fh = BNULL;
}

/* Size from a lock on the name, or -1 */
static LONG file_size(void)
{
    struct FileInfoBlock *fib = AllocDosObject(DOS_FIB, NULL);
    LONG size = -1;

    if (fib != NULL)
    {
        BPTR lock = Lock(name, SHARED_LOCK);

        if (lock != BNULL)
        {
            if (Examine(lock, fib))
                size = fib->fib_Size;
            UnLock(lock);
        }
        FreeDosObject(DOS_FIB, fib);
    }
    return size;
}

/* Size as a handle sees it, or -1 */
static LONG fh_size(BPTR fh)
{
    struct FileInfoBlock *fib = AllocDosObject(DOS_FIB, NULL);
    LONG size = -1;

    if (fib != NULL)
    {
        if (ExamineFH(fh, fib))
            size = fib->fib_Size;
        FreeDosObject(DOS_FIB, fib);
    }
    return size;
}

/* Bytes that do not repeat at any cluster size */
static void fill(UBYTE *buf, LONG len, ULONG seed)
{
    LONG i;

    for (i = 0; i < len; i++)
    {
        seed = seed * 1103515245 + 12345;
        buf[i] = (UBYTE)(seed >> 16);
    }
}

/* Build a scratch path and refuse to touch it if the name already exists */
static int build_scratch_path(char *dst, size_t dstsize, const char *basedir,
    const char *leaf)
{
    BPTR lock;

    dst[0] = '\0';
    if (!AddPart(dst, basedir, dstsize) || !AddPart(dst, leaf, dstsize))
    {
        printf("SETUP: directory name too long\n");
        return 0;
    }
    if ((lock = Lock(dst, SHARED_LOCK)) != BNULL)
    {
        UnLock(lock);
        printf("SETUP: %s already exists, not touching it\n", dst);
        return 0;
    }
    if (IoErr() == ERROR_OBJECT_IN_USE)
    {
        printf("SETUP: %s already exists and is in use, not touching it\n",
            dst);
        return 0;
    }
    return 1;
}

int main(int argc, char **argv)
{
    UBYTE data[SIZE], back[SIZE], *big = NULL, *bigback = NULL;
    BPTR fh = BNULL, fh2 = BNULL;
    LONG r, size;
    int setup_failed = 1, created = 0;
    const char *basedir = argc > 1 ? argv[1] : "T:";
    unsigned long taskid = (unsigned long)(IPTR)FindTask(NULL);
    char own[40], rwown[48], rwpath[256], longown[124], longpath[256];
    char rw2own[48], rw2path[256];
    size_t plen;

    if (argc > 2)
    {
        printf("Usage: %s [directory]\n", argv[0]);
        return RETURN_FAIL;
    }
    sprintf(own, "oldfilewrite.%08lx.tmp", taskid);
    sprintf(rwown, "oldfilewrite.%08lx.rw.tmp", taskid);
    sprintf(longown, "oldfilewrite.%08lx.", taskid);
    plen = strlen(longown);
    memset(longown + plen, 'a', 120 - plen);
    longown[120] = '\0';
    sprintf(rw2own, "oldfilewrite.%08lx.ex.tmp", taskid);
    if (!build_scratch_path(name, sizeof(name), basedir, own)
        || !build_scratch_path(rwpath, sizeof(rwpath), basedir, rwown)
        || !build_scratch_path(longpath, sizeof(longpath), basedir, longown)
        || !build_scratch_path(rw2path, sizeof(rw2path), basedir, rw2own))
        return RETURN_FAIL;
    big = AllocVec(BIG, MEMF_ANY);
    bigback = AllocVec(BIG, MEMF_ANY);
    if (big == NULL || bigback == NULL)
    {
        printf("SETUP: no memory\n");
        goto out;
    }
    fill(data, SIZE, 1);
    fill(big, BIG, 2);

    /* An empty file, rewritten in place through MODE_OLDFILE */
    if ((fh = setup_open(MODE_NEWFILE)) == BNULL)
        goto out;
    created = 1;
    close_fh(&fh, "Close() of the new empty file");
    check(file_size() == 0, "MODE_NEWFILE file closed empty");

    if ((fh = setup_open(MODE_OLDFILE)) == BNULL)
        goto out;
    check(Seek(fh, 0, OFFSET_BEGINNING) == 0, "Seek() to 0 returns 0");
    check(Write(fh, data, SIZE) == SIZE,
        "Write() of 133 bytes through a MODE_OLDFILE handle");
    check(Seek(fh, SIZE, OFFSET_BEGINNING) == SIZE,
        "Seek() to 133 returns the old position 133");
    close_fh(&fh, "Close() after the write");
    check(file_size() == SIZE, "Examine() gives size 133 after Close()");

    if ((fh = setup_open(MODE_OLDFILE)) == BNULL)
        goto out;
    memset(back, 0, SIZE);
    check(Read(fh, back, SIZE) == SIZE && memcmp(back, data, SIZE) == 0,
        "the 133 bytes read back through a new MODE_OLDFILE handle");
    check(Read(fh, back, 1) == 0, "Read() at the end returns 0");
    close_fh(&fh, "Close() after reading");

    /* Two handles on a file that starts empty: the first write gives the
       file its first cluster, the other handle must use the same one */
    if ((fh = setup_open(MODE_NEWFILE)) == BNULL)
        goto out;
    close_fh(&fh, "Close() of the file emptied again");
    if ((fh = setup_open(MODE_OLDFILE)) == BNULL
        || (fh2 = setup_open(MODE_OLDFILE)) == BNULL)
        goto out;
    check(Write(fh, data, SIZE) == SIZE,
        "Write() through the first of two MODE_OLDFILE handles");
    check(fh_size(fh2) == SIZE, "the second handle sees size 133");
    memset(back, 0, SIZE);
    check(Read(fh2, back, SIZE) == SIZE && memcmp(back, data, SIZE) == 0,
        "the second handle reads the 133 bytes");
    check(Write(fh2, big, BIG) == BIG,
        "Write() of 70000 bytes at the end through the second handle");
    check(fh_size(fh) == TOTAL, "the first handle sees size 70133");
    memset(bigback, 0, BIG);
    check(Read(fh, bigback, BIG) == BIG && memcmp(bigback, big, BIG) == 0,
        "the first handle reads the 70000 bytes");
    close_fh(&fh2, "Close() of the second handle");
    close_fh(&fh, "Close() of the first handle");
    check(file_size() == TOTAL, "Examine() gives size 70133");

    /* Overwrite in the middle without changing the size */
    if ((fh = setup_open(MODE_OLDFILE)) == BNULL)
        goto out;
    fill(data + 50, 20, 3);
    check(Seek(fh, 50, OFFSET_BEGINNING) == 0, "Seek() to 50 returns 0");
    check(Write(fh, data + 50, 20) == 20, "Write() of 20 bytes at offset 50");
    close_fh(&fh, "Close() after the overwrite");
    check(file_size() == TOTAL, "the size is still 70133");
    if ((fh = setup_open(MODE_OLDFILE)) == BNULL)
        goto out;
    memset(back, 0, SIZE);
    check(Read(fh, back, SIZE) == SIZE && memcmp(back, data, SIZE) == 0,
        "the first 133 bytes hold the overwritten middle");
    close_fh(&fh, "Close() after reading the middle");

    /* Shrink to a cluster boundary through one handle while the other has
       read into the last cluster and seeked back to the new end. The
       other handle must not keep writing into a cluster that was freed */
    if ((fh = setup_open(MODE_OLDFILE)) == BNULL
        || (fh2 = setup_open(MODE_OLDFILE)) == BNULL)
        goto out;
    check(Read(fh2, back, SIZE) == SIZE && Read(fh2, bigback, BIG) == BIG,
        "the second handle reads the whole file");
    check(Seek(fh2, CUT, OFFSET_BEGINNING) == TOTAL,
        "the second handle seeks back to 65536");
    check(SetFileSize(fh, CUT, OFFSET_BEGINNING) == CUT,
        "SetFileSize() to 65536 through the first handle");
    check(fh_size(fh2) == CUT, "the second handle sees size 65536");
    check(Write(fh2, big, 10) == 10,
        "the second handle writes 10 bytes at the new end");
    close_fh(&fh2, "Close() of the second handle");
    if ((fh2 = setup_open(MODE_OLDFILE)) == BNULL)
        goto out;
    memset(bigback, 0, 20);
    check(Seek(fh2, CUT, OFFSET_BEGINNING) == 0
        && Read(fh2, bigback, 20) == 10 && memcmp(bigback, big, 10) == 0,
        "a new handle reads those 10 bytes at 65536 and no more");

    /* Shrink below another handle's position: the other handle moves to
       the new end, as on RAM: and SFS */
    Seek(fh2, 0, OFFSET_END);
    r = SetFileSize(fh, 5, OFFSET_BEGINNING);
    check(r == 5 && fh_size(fh) == 5 && fh_size(fh2) == 5
        && Seek(fh2, 0, OFFSET_CURRENT) == 5,
        "a shrink below the other handle moves it to the new end");
    check(Read(fh2, back, 10) == 0,
        "the clamped handle reads 0 bytes at the new end");
    check(Write(fh2, data + 5, 5) == 5 && fh_size(fh) == 10,
        "the clamped handle writes 5 bytes from the new end");
    memset(back, 0, 10);
    check(Seek(fh, 5, OFFSET_BEGINNING) != -1 && Read(fh, back, 10) == 5
        && memcmp(back, data + 5, 5) == 0,
        "the first handle reads those 5 bytes at offset 5");

    /* Truncate to zero through one handle, then write through the other */
    Seek(fh2, 0, OFFSET_BEGINNING);
    check(SetFileSize(fh, 0, OFFSET_BEGINNING) == 0,
        "SetFileSize() to 0 through the first handle");
    check(fh_size(fh2) == 0, "the second handle sees size 0");
    check(Write(fh2, data, SIZE) == SIZE,
        "the second handle writes 133 bytes into the empty file");
    memset(back, 0, SIZE);
    check(Seek(fh, 0, OFFSET_BEGINNING) != -1
        && Read(fh, back, SIZE) == SIZE && memcmp(back, data, SIZE) == 0,
        "the first handle reads those 133 bytes");
    close_fh(&fh2, "Close() of the second handle");
    close_fh(&fh, "Close() of the first handle");
    check(file_size() == SIZE, "Examine() gives size 133");

    /* A write-protected file still refuses, also through a handle that
       was open before the protection was set */
    if ((fh2 = setup_open(MODE_OLDFILE)) == BNULL)
        goto out;
    if (!SetProtection(name, FIBF_WRITE | FIBF_DELETE))
    {
        printf("SETUP: cannot protect %s (error %ld)\n", name, (long)IoErr());
        goto out;
    }
    check(Write(fh2, data, 5) == -1 && IoErr() == ERROR_WRITE_PROTECTED,
        "Write() through a handle opened before the protection fails with"
        " ERROR_WRITE_PROTECTED");
    if ((fh = setup_open(MODE_OLDFILE)) == BNULL)
        goto out;
    check(Write(fh, data, 5) == -1 && IoErr() == ERROR_WRITE_PROTECTED,
        "Write() to a write-protected file fails with ERROR_WRITE_PROTECTED");
    check(SetFileSize(fh, 0, OFFSET_BEGINNING) == -1
        && IoErr() == ERROR_WRITE_PROTECTED,
        "SetFileSize() of a write-protected file fails with"
        " ERROR_WRITE_PROTECTED");
    close_fh(&fh, "Close() of the protected file");
    close_fh(&fh2, "Close() of the handle opened before the protection");
    size = file_size();
    check(size == SIZE, "the write-protected file keeps its size");
    if (!SetProtection(name, 0))
    {
        printf("SETUP: cannot unprotect %s (error %ld)\n", name,
            (long)IoErr());
        goto out;
    }

    /* MODE_READWRITE takes a shared lock, matching RAM: and SFS, both on an
       existing file and when creating a new one */
    if ((fh = setup_open(MODE_READWRITE)) == BNULL)
        goto out;
    {
        BPTR sh = Lock(name, SHARED_LOCK);

        check(sh != BNULL,
            "Lock(SHARED_LOCK) succeeds while MODE_READWRITE is open");
        if (sh != BNULL)
        {
            BPTR olddir = CurrentDir(sh);
            BPTR empty = Open("", MODE_READWRITE);

            CurrentDir(olddir);
            check(empty != BNULL,
                "Open(\"\", MODE_READWRITE) on a shared file lock succeeds");
            if (empty != BNULL)
                Close(empty);
            UnLock(sh);
        }
    }
    {
        BPTR rd = Open(name, MODE_OLDFILE);

        memset(back, 0, SIZE);
        check(rd != BNULL && Read(rd, back, SIZE) == SIZE
            && memcmp(back, data, SIZE) == 0,
            "Open(MODE_OLDFILE) reads 133 bytes while MODE_READWRITE is open");
        if (rd != BNULL)
            Close(rd);
    }
    {
        BPTR rw2 = Open(name, MODE_READWRITE);

        check(rw2 != BNULL && Write(rw2, big, 10) == 10,
            "second Open(MODE_READWRITE) succeeds and writes 10 bytes");
        if (rw2 != BNULL)
            Close(rw2);
        memset(back, 0, 10);
        check(Seek(fh, 0, OFFSET_BEGINNING) != -1
            && Read(fh, back, 10) == 10 && memcmp(back, big, 10) == 0,
            "first MODE_READWRITE handle reads the 10 bytes written by second");
    }
    {
        BPTR ex = Lock(name, EXCLUSIVE_LOCK);

        check(ex == BNULL && IoErr() == ERROR_OBJECT_IN_USE,
            "Lock(EXCLUSIVE_LOCK) while MODE_READWRITE is open fails with"
            " ERROR_OBJECT_IN_USE");
        if (ex != BNULL)
            UnLock(ex);
    }
    close_fh(&fh, "Close() of the existing MODE_READWRITE handle");

    {
        BPTR rwf = Open(rwpath, MODE_READWRITE);

        check(rwf != BNULL && Write(rwf, data, SIZE) == SIZE,
            "MODE_READWRITE creates a new file and writes 133 bytes");
        if (rwf != BNULL)
        {
            BPTR sh = Lock(rwpath, SHARED_LOCK);

            check(sh != BNULL,
                "Lock(SHARED_LOCK) succeeds on file created by MODE_READWRITE");
            if (sh != BNULL)
                UnLock(sh);
            {
                BPTR rd = Open(rwpath, MODE_OLDFILE);

                memset(back, 0, SIZE);
                check(rd != BNULL && Read(rd, back, SIZE) == SIZE
                    && memcmp(back, data, SIZE) == 0,
                    "Open(MODE_OLDFILE) reads file created by MODE_READWRITE");
                if (rd != BNULL)
                    Close(rd);
            }
            {
                BPTR rw2 = Open(rwpath, MODE_READWRITE);

                check(rw2 != BNULL,
                    "second Open(MODE_READWRITE) succeeds on newly created file");
                if (rw2 != BNULL)
                    Close(rw2);
            }
            {
                BPTR ex = Lock(rwpath, EXCLUSIVE_LOCK);

                check(ex == BNULL && IoErr() == ERROR_OBJECT_IN_USE,
                    "Lock(EXCLUSIVE_LOCK) fails on file created by MODE_READWRITE");
                if (ex != BNULL)
                    UnLock(ex);
            }
            check(Close(rwf), "Close() of the created MODE_READWRITE handle");
            check(DeleteFile(rwpath),
                "DeleteFile() removes the MODE_READWRITE scratch file");
        }
    }

    /* Examine() and ExamineFH() on a name longer than 106 characters must
       clamp fib_FileName without corrupting following FileInfoBlock fields */
    {
        BPTR lfh = Open(longpath, MODE_NEWFILE);

        if (lfh == BNULL && IoErr() == ERROR_INVALID_COMPONENT_NAME)
        {
            check(1,
                "filesystem refuses filenames longer than 107 characters");
        }
        else if (lfh == BNULL)
        {
            check(0, "create a 120-character filename");
        }
        else
        {
            struct FileInfoBlock *fib = AllocDosObject(DOS_FIB, NULL);
            BPTR llock;

            check(fib != NULL && Write(lfh, data, SIZE) == SIZE,
                "write 133 bytes to a 120-character filename");
            if (fib != NULL)
            {
                memset(fib, 0x5a, sizeof(*fib));
                check(ExamineFH(lfh, fib)
                    && strlen((char *)fib->fib_FileName) == 106
                    && memcmp(fib->fib_FileName, longown, 106) == 0
                    && fib->fib_EntryType == ST_FILE
                    && fib->fib_Size == SIZE
                    && fib->fib_Comment[0] == '\0',
                    "ExamineFH() clamps a 120-character name to 106 without"
                    " corrupting FileInfoBlock fields");
            }
            check(Close(lfh), "Close() of the 120-character file");
            llock = Lock(longpath, SHARED_LOCK);
            if (llock != BNULL && fib != NULL)
            {
                memset(fib, 0x5a, sizeof(*fib));
                check(Examine(llock, fib)
                    && strlen((char *)fib->fib_FileName) == 106
                    && memcmp(fib->fib_FileName, longown, 106) == 0
                    && fib->fib_EntryType == ST_FILE
                    && fib->fib_Size == SIZE
                    && fib->fib_Comment[0] == '\0',
                    "Examine() clamps a 120-character name to 106 without"
                    " corrupting FileInfoBlock fields");
            }
            else
            {
                check(0, "Lock() of the 120-character file for Examine()");
            }
            if (llock != BNULL)
                UnLock(llock);
            if (fib != NULL)
                FreeDosObject(DOS_FIB, fib);
            check(DeleteFile(longpath),
                "DeleteFile() removes the 120-character scratch file");
        }
    }

    /* An exclusive lock refuses any shared or exclusive lock on the same
       file, while directory listing still sees both MODE_NEWFILE and
       MODE_READWRITE open files */
    if ((fh = setup_open(MODE_NEWFILE)) == BNULL)
        goto out;
    check(Write(fh, data, SIZE) == SIZE,
        "Write() of 133 bytes through MODE_NEWFILE");
    {
        BPTR dup = Open(name, MODE_OLDFILE);

        check(dup == BNULL && IoErr() == ERROR_OBJECT_IN_USE,
            "Open(MODE_OLDFILE) while MODE_NEWFILE is open fails with"
            " ERROR_OBJECT_IN_USE");
        if (dup != BNULL)
            Close(dup);
    }
    {
        BPTR rw = Open(name, MODE_READWRITE);

        check(rw == BNULL && IoErr() == ERROR_OBJECT_IN_USE,
            "Open(MODE_READWRITE) while MODE_NEWFILE is open fails with"
            " ERROR_OBJECT_IN_USE");
        if (rw != BNULL)
            Close(rw);
    }
    {
        BPTR sh = Lock(name, SHARED_LOCK);

        check(sh == BNULL && IoErr() == ERROR_OBJECT_IN_USE,
            "Lock(SHARED_LOCK) while MODE_NEWFILE is open fails with"
            " ERROR_OBJECT_IN_USE");
        if (sh != BNULL)
            UnLock(sh);
    }
    {
        BPTR ex = Lock(name, EXCLUSIVE_LOCK);

        check(ex == BNULL && IoErr() == ERROR_OBJECT_IN_USE,
            "Lock(EXCLUSIVE_LOCK) while MODE_NEWFILE is open fails with"
            " ERROR_OBJECT_IN_USE");
        if (ex != BNULL)
            UnLock(ex);
    }
    {
        BPTR dup = DupLockFromFH(fh);

        check(dup == BNULL && IoErr() == ERROR_OBJECT_IN_USE,
            "DupLockFromFH() on a MODE_NEWFILE handle fails with"
            " ERROR_OBJECT_IN_USE");
        if (dup != BNULL)
            UnLock(dup);
    }
    {
        BPTR rwf = Open(rw2path, MODE_READWRITE);
        BPTR dir = BNULL;
        struct FileInfoBlock *fib = NULL;
        int found_new = 0, found_rw = 0, exnext_ok = 0;

        check(rwf != BNULL && Write(rwf, data, SIZE) == SIZE,
            "open and write second file with MODE_READWRITE for ExNext()");
        dir = ParentOfFH(fh);
        fib = AllocDosObject(DOS_FIB, NULL);
        if (dir != BNULL && fib != NULL && Examine(dir, fib))
        {
            while (ExNext(dir, fib))
            {
                if (strcmp((char *)fib->fib_FileName, own) == 0
                    && fib->fib_Size == SIZE)
                    found_new = 1;
                if (strcmp((char *)fib->fib_FileName, rw2own) == 0
                    && fib->fib_Size == SIZE)
                    found_rw = 1;
            }
            if (IoErr() == ERROR_NO_MORE_ENTRIES)
                exnext_ok = 1;
        }
        check(dir != BNULL && found_new && found_rw && exnext_ok,
            "ExNext() lists both MODE_NEWFILE and MODE_READWRITE open files");
        if (fib != NULL)
            FreeDosObject(DOS_FIB, fib);
        if (dir != BNULL)
            UnLock(dir);
        if (rwf != BNULL)
        {
            check(Close(rwf), "Close() of the ExNext() MODE_READWRITE file");
            check(DeleteFile(rw2path),
                "DeleteFile() removes the ExNext() scratch file");
        }
    }
    close_fh(&fh, "Close() of the MODE_NEWFILE handle");

    {
        BPTR ex = Lock(name, EXCLUSIVE_LOCK);

        check(ex != BNULL, "Lock(EXCLUSIVE_LOCK) succeeds once closed");
        if (ex != BNULL)
        {
            BPTR open_sh = Open(name, MODE_OLDFILE);

            check(open_sh == BNULL && IoErr() == ERROR_OBJECT_IN_USE,
                "Open(MODE_OLDFILE) while exclusively locked fails with"
                " ERROR_OBJECT_IN_USE");
            if (open_sh != BNULL)
                Close(open_sh);
            {
                BPTR open_rw = Open(name, MODE_READWRITE);

                check(open_rw == BNULL && IoErr() == ERROR_OBJECT_IN_USE,
                    "Open(MODE_READWRITE) while exclusively locked fails with"
                    " ERROR_OBJECT_IN_USE");
                if (open_rw != BNULL)
                    Close(open_rw);
            }
            {
                BPTR lock_sh = Lock(name, SHARED_LOCK);

                check(lock_sh == BNULL && IoErr() == ERROR_OBJECT_IN_USE,
                    "Lock(SHARED_LOCK) while exclusively locked fails with"
                    " ERROR_OBJECT_IN_USE");
                if (lock_sh != BNULL)
                    UnLock(lock_sh);
            }
            {
                BPTR dup = DupLock(ex);

                check(dup == BNULL && IoErr() == ERROR_OBJECT_IN_USE,
                    "DupLock() on an exclusive lock fails with"
                    " ERROR_OBJECT_IN_USE");
                if (dup != BNULL)
                    UnLock(dup);
            }
            UnLock(ex);
        }
    }

    setup_failed = 0;

out:
    if (fh2 != BNULL)
        Close(fh2);
    if (fh != BNULL)
        Close(fh);
    if (created)
    {
        SetProtection(name, 0);
        if (!DeleteFile(name))
        {
            printf("SETUP: cannot delete %s (error %ld)\n", name,
                (long)IoErr());
            setup_failed = 1;
        }
    }
    FreeVec(bigback);
    FreeVec(big);

    if (setup_failed)
    {
        printf("OLDFILEWRITE SETUP FAILED, %d check(s) failed before\n",
            failures);
        return RETURN_FAIL;
    }
    printf("OLDFILEWRITE %s\n", failures ? "FAIL" : "PASS");
    return failures ? RETURN_ERROR : RETURN_OK;
}
