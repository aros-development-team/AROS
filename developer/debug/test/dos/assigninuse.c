/*
    Copyright (C) 2026, The AROS Development Team. All rights reserved.

    Desc: A DevProc for an assign stays usable while the assign is changed.
*/

/*
 * GetDeviceProc() returns the lock of an assign. Another process can change
 * the assign before the caller is done with it, as the Startup-Sequence does
 * with ENV:. This test does it from the same process, so it needs no luck:
 * the lock has to name the old directory until FreeDeviceProc(), and has to
 * be unlocked after that, so that the directory can be deleted. The DosList
 * entry in the DevProc has to stay as well.
 *
 * "assigninuse RACE <seconds> <dir> <dir>" locks a directory through an
 * assign while other processes keep changing the assign from one of the two
 * directories to the other. If the lock is freed too early, the filesystem
 * of the directories can crash.
 */

#include <dos/dosextens.h>
#include <dos/dostags.h>
#include <proto/dos.h>
#include <proto/exec.h>
#include <string.h>

#define ASSIGN  "AIUTEST"
#define BASE    "RAM:assigninuse"
#define DIR_A   BASE "/a"
#define DIR_B   BASE "/b"
#define DIR_C   BASE "/c"
#define OTHER   BASE "/other"
#define REUSE   32
#define TASKS   3

static LONG failures;
static volatile BOOL stop;
static volatile LONG running;
static volatile ULONG changes;
static CONST_STRPTR racedir1, racedir2;

static void check(CONST_STRPTR how, CONST_STRPTR what, BOOL ok)
{
    Printf("  %s  %s: %s\n", ok ? "ok  " : "FAIL", how, what);
    if (!ok)
        failures++;
}

static BPTR lockdir(CONST_STRPTR dir)
{
    return Lock(dir, SHARED_LOCK);
}

/* The memory of a lock that was freed too early is used again by these */
static BOOL names(BPTR lock, CONST_STRPTR dir)
{
    BPTR reuse[REUSE];
    UBYTE path[128];
    BOOL ok;
    int i;

    for (i = 0; i < REUSE; i++)
        reuse[i] = lockdir(OTHER);

    path[0] = 0;
    ok = NameFromLock(lock, path, sizeof(path))
         && strcmp((const char *)FilePart(path), (const char *)FilePart(dir)) == 0;
    if (!ok)
        Printf("        the lock names '%s', not '%s'\n", path, dir);

    for (i = 0; i < REUSE; i++)
        UnLock(reuse[i]);

    return ok;
}

/* The same for the memory of the DosList entry */
static BOOL entry(const struct DosList *dl, LONG type)
{
    APTR reuse[REUSE];
    BOOL ok;
    int i;

    for (i = 0; i < REUSE; i++)
    {
        reuse[i] = AllocVec(sizeof(struct DosList), MEMF_PUBLIC);
        if (reuse[i] != NULL)
            memset(reuse[i], 0x55, sizeof(struct DosList));
    }

    ok = dl->dol_Type == type;
    if (!ok)
        Printf("        the entry has type %ld, not %ld\n", (LONG)dl->dol_Type, type);

    for (i = 0; i < REUSE; i++)
        FreeVec(reuse[i]);

    return ok;
}

/* Only a directory without locks can be deleted */
static BOOL unlocked(CONST_STRPTR dir)
{
    if (!DeleteFile(dir))
        return FALSE;
    UnLock(CreateDir(dir));
    return TRUE;
}

enum change { TO_LOCK, TO_NOTHING, TO_LATE, TO_PATH, REMOVE_DIR };

static void replaced(CONST_STRPTR how, enum change change)
{
    struct DevProc *one, *two;
    BPTR dir;

    AssignLock(ASSIGN, lockdir(DIR_A));
    one = GetDeviceProc(ASSIGN ":file", NULL);
    two = GetDeviceProc(ASSIGN ":file", NULL);
    if (one == NULL || two == NULL)
    {
        check(how, "GetDeviceProc()", FALSE);
        FreeDeviceProc(one);
        FreeDeviceProc(two);
        return;
    }

    switch (change)
    {
    case TO_LOCK:
        AssignLock(ASSIGN, lockdir(DIR_B));
        break;
    case TO_NOTHING:
        AssignLock(ASSIGN, BNULL);
        break;
    case TO_LATE:
        AssignLate(ASSIGN, DIR_B);
        break;
    case TO_PATH:
        AssignPath(ASSIGN, DIR_B);
        break;
    case REMOVE_DIR:
        dir = lockdir(DIR_A);
        RemAssignList(ASSIGN, dir);
        UnLock(dir);
        break;
    }

    check(how, "entry is valid", entry(one->dvp_DevNode, DLT_DIRECTORY));
    check(how, "lock is valid", names(one->dvp_Lock, DIR_A));
    FreeDeviceProc(one);
    check(how, "entry is valid for the second user", entry(two->dvp_DevNode, DLT_DIRECTORY));
    check(how, "lock is valid for the second user", names(two->dvp_Lock, DIR_A));
    two = GetDeviceProc(ASSIGN ":file", two);
    check(how, "no further directory", two == NULL && IoErr() == ERROR_NO_MORE_ENTRIES);
    FreeDeviceProc(two);
    AssignLock(ASSIGN, BNULL);
    check(how, "lock is unlocked at the end", unlocked(DIR_A));
}

/* The lock of a non-binding assign belongs to the DevProc, the entry not */
static void nonbinding(void)
{
    CONST_STRPTR how = "non-binding";
    struct DevProc *dvp;

    AssignPath(ASSIGN, DIR_A);
    dvp = GetDeviceProc(ASSIGN ":file", NULL);
    AssignLock(ASSIGN, BNULL);
    check(how, "entry is valid", dvp != NULL && entry(dvp->dvp_DevNode, DLT_NONBINDING));
    check(how, "lock is valid", dvp != NULL && names(dvp->dvp_Lock, DIR_A));
    FreeDeviceProc(dvp);
    check(how, "lock is unlocked at the end", unlocked(DIR_A));

    AssignPath(ASSIGN, BASE "/missing");
    dvp = GetDeviceProc(ASSIGN ":file", NULL);
    check(how, "missing directory", dvp == NULL && IoErr() == ERROR_OBJECT_NOT_FOUND);
    FreeDeviceProc(dvp);
    AssignLock(ASSIGN, BNULL);
}

static void multi(void)
{
    CONST_STRPTR how = "several directories";
    struct DevProc *dvp, *other;
    BPTR dir;

    AssignLock(ASSIGN, lockdir(DIR_A));
    AssignAdd(ASSIGN, lockdir(DIR_B));
    AssignAdd(ASSIGN, lockdir(DIR_C));
    dvp = GetDeviceProc(ASSIGN ":file", NULL);
    check(how, "first directory", dvp != NULL && names(dvp->dvp_Lock, DIR_A));
    dvp = GetDeviceProc(ASSIGN ":file", dvp);
    check(how, "second directory", dvp != NULL && names(dvp->dvp_Lock, DIR_B));

    /* take the one in use out of the list */
    dir = lockdir(DIR_B);
    RemAssignList(ASSIGN, dir);
    UnLock(dir);
    check(how, "removed directory is valid", dvp != NULL && names(dvp->dvp_Lock, DIR_B));
    FreeDeviceProc(dvp);
    check(how, "removed directory is unlocked", unlocked(DIR_B));

    /* remove the assign while its list is followed */
    dvp = GetDeviceProc(ASSIGN ":file", NULL);
    other = GetDeviceProc(ASSIGN ":file", NULL);
    other = GetDeviceProc(ASSIGN ":file", other);
    AssignLock(ASSIGN, BNULL);
    check(how, "valid for the second user", other != NULL && names(other->dvp_Lock, DIR_C));
    check(how, "valid after the assign is gone", dvp != NULL && names(dvp->dvp_Lock, DIR_A));
    other = GetDeviceProc(ASSIGN ":file", other);
    check(how, "the list ends for the second user", other == NULL && IoErr() == ERROR_NO_MORE_ENTRIES);
    FreeDeviceProc(other);
    check(how, "its directory is unlocked", unlocked(DIR_C));
    check(how, "still valid for the first user", dvp != NULL && names(dvp->dvp_Lock, DIR_A)
          && entry(dvp->dvp_DevNode, DLT_DIRECTORY));
    dvp = GetDeviceProc(ASSIGN ":file", dvp);
    check(how, "the list ends", dvp == NULL && IoErr() == ERROR_NO_MORE_ENTRIES);
    FreeDeviceProc(dvp);
    check(how, "first directory is unlocked", unlocked(DIR_A));

    /* all three */
    AssignLock(ASSIGN, lockdir(DIR_A));
    AssignAdd(ASSIGN, lockdir(DIR_B));
    AssignAdd(ASSIGN, lockdir(DIR_C));
    dvp = GetDeviceProc(ASSIGN ":file", NULL);
    dvp = GetDeviceProc(ASSIGN ":file", dvp);
    dvp = GetDeviceProc(ASSIGN ":file", dvp);
    check(how, "third directory", dvp != NULL && names(dvp->dvp_Lock, DIR_C));
    dvp = GetDeviceProc(ASSIGN ":file", dvp);
    check(how, "the end", dvp == NULL && IoErr() == ERROR_NO_MORE_ENTRIES);
    FreeDeviceProc(dvp);
    AssignLock(ASSIGN, BNULL);
    check(how, "all are unlocked", unlocked(DIR_A) && unlocked(DIR_B) && unlocked(DIR_C));
}

static void changer(void)
{
    ULONG n = 0;

    while (!stop)
    {
        BPTR lock = lockdir((n++ & 1) ? racedir1 : racedir2);

        if (lock != BNULL && !AssignLock(ASSIGN, lock))
            UnLock(lock);
        changes++;
    }
    Forbid();
    running--;
    Permit();
}

static LONG now(void)
{
    struct DateStamp ds;

    DateStamp(&ds);
    return (ds.ds_Days * 1440 + ds.ds_Minute) * 60 + ds.ds_Tick / TICKS_PER_SECOND;
}

static void race(LONG seconds)
{
    ULONG lookups = 0, missing = 0;
    LONG end;
    int i;

    AssignLock(ASSIGN, lockdir(racedir1));
    for (i = 0; i < TASKS; i++)
    {
        running++;
        if (!CreateNewProcTags(NP_Entry, (IPTR)changer, NP_Name, (IPTR)"assigninuse changer",
                               NP_StackSize, 32768, TAG_DONE))
            running--;
    }

    end = now() + seconds;
    do
    {
        BPTR lock = lockdir(ASSIGN ":");
        lookups++;
        if (lock == BNULL)
            missing++;
        UnLock(lock);
    } while (now() < end);

    stop = TRUE;
    while (running > 0)
        Delay(5);
    AssignLock(ASSIGN, BNULL);

    Printf("  %lu lookups, %lu not found, %lu changes\n", lookups, missing, changes);
    check("race", "every lookup finds the directory", missing == 0 && changes > 0);
}

int main(int argc, char **argv)
{
    static const CONST_STRPTR dirs[] = { BASE, DIR_A, DIR_B, DIR_C, OTHER };
    LONG seconds;

    if (argc == 5 && !strcmp(argv[1], "RACE") && StrToLong(argv[2], &seconds) > 0)
    {
        racedir1 = argv[3];
        racedir2 = argv[4];
        race(seconds);
    }
    else
    {
        int i;

        for (i = 0; i < 5; i++)
            UnLock(CreateDir(dirs[i]));

        replaced("AssignLock", TO_LOCK);
        replaced("AssignLock without a lock", TO_NOTHING);
        replaced("AssignLate", TO_LATE);
        replaced("AssignPath", TO_PATH);
        replaced("RemAssignList", REMOVE_DIR);
        nonbinding();
        multi();

        for (i = 4; i >= 0; i--)
            check(dirs[i], "deleted", DeleteFile(dirs[i]));
    }

    Printf("%ld failure(s)\n", failures);

    return failures ? RETURN_ERROR : RETURN_OK;
}
