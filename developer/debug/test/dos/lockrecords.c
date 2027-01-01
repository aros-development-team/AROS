/*
    Copyright (C) 2026-2027, The AROS Development Team. All rights reserved.
*/

/* Run with a three-byte file named "data" on a volume with record locking.
   The second request must collide. Rolling back the first must leave
   the original error intact, even if an extra unlock would fail. */
#include <dos/dos.h>
#include <dos/record.h>
#include <proto/dos.h>
#include <stdio.h>

static int test_rollback(BPTR holder, BPTR requester)
{
    struct RecordLock records[] = {
        {requester, 0, 1, REC_EXCLUSIVE_IMMED},
        {requester, 1, 1, REC_EXCLUSIVE_IMMED},
        {requester, 2, 1, REC_EXCLUSIVE_IMMED},
        {0},
    };
    BOOL result;
    LONG error;

    if (!LockRecord(holder, 1, 1, REC_EXCLUSIVE_IMMED, 0)) {
        puts("Could not lock the second byte");
        return RETURN_FAIL;
    }

    result = LockRecords(records, 0);
    error = IoErr();
    if (!UnLockRecord(holder, 1, 1)) {
        puts("Could not release the second byte");
        return RETURN_ERROR;
    }
    if (result || error != ERROR_LOCK_COLLISION) {
        printf("LockRecords returned %d, IoErr=%ld (expected 0, %d)\n", (int)result, (long)error,
               (int)ERROR_LOCK_COLLISION);
        return RETURN_ERROR;
    }
    if (records[1].rec_FH != requester) {
        puts("LockRecords changed the caller's array");
        return RETURN_ERROR;
    }
    if (!LockRecord(holder, 0, 1, REC_EXCLUSIVE_IMMED, 0)) {
        puts("First byte still locked");
        return RETURN_ERROR;
    }
    if (!UnLockRecord(holder, 0, 1)) {
        puts("Could not release the first byte");
        return RETURN_ERROR;
    }
    puts("PASS");
    return RETURN_OK;
}

int main(void)
{
    CONST_STRPTR name = (CONST_STRPTR) "data";
    BPTR holder = Open(name, MODE_OLDFILE);
    BPTR requester = Open(name, MODE_OLDFILE);
    int rc = RETURN_FAIL;

    if (holder && requester) {
        rc = test_rollback(holder, requester);
    } else {
        puts("Could not open data twice");
    }
    if (requester) {
        Close(requester);
    }
    if (holder) {
        Close(holder);
    }
    return rc;
}
