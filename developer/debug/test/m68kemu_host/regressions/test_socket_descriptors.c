/*
    Copyright (C) 2026, The AROS Development Team. All rights reserved.
    Author: Michele Dipace (@kaffeine1)

    Host regression for socket descriptor duplication and event polling.
*/

#define SOCKET_BRIDGE_FOCUSED
#include "test_socket_bridge.c"

int main(void)
{
    const ULONG cell = 0x5000, pending = 0x11223344;
    const ULONG invalid_cells[] = { 0, sizeof(mem) - 3, 0x140, 0x80 };

    start_socket_fixture();

    R.d[0] = 5;
    R.d[1] = (ULONG)-1;
    nret = 7;
    CHECK(call_socket(264) == 7 && last.s == 5 && last.val == -1,
          "dup uses the new descriptor, not a synthetic descriptor 0");

    R.d[1] = 9;
    nret = 9;
    CHECK(call_socket(264) == 9 && last.s == 5 && last.val == 9, "dup2 passes both descriptors");

    R.d[0] = (ULONG)-1;
    CHECK(call_socket(264) == 9 && last.s == -1 && last.val == 9,
          "fhopen can reserve a descriptor using Dup2Socket(-1, fd)");

    nret = -1;
    nerrno = EBADF;
    CHECK(call_socket(264) == (ULONG)-1 && r32(ERRNO_CELL) == EBADF,
          "native dup failure updates guest errno");

    w32(cell, SBTM_SETVAL(SBTC_SIGEVENTMASK));
    w32(cell + 4, 0x2000);
    w32(cell + 8, TAG_DONE);
    CHECK(call_socket_taglist(cell) == 0 && tl_calls == 1 &&
          tl_seen[0].ti_Tag == SBTM_SETVAL(SBTC_SIGEVENTMASK) && tl_seen[0].ti_Data == 0x2000,
          "the task can register its event signal");

    R.d[0] = 0;
    R.d[1] = 0xFFFF;
    R.d[2] = 0x2001;
    R.d[3] = 4;
    R.a[0] = cell;
    w32(cell, pending);
    nret = 0;
    CHECK(call_socket(90) == 0 && last.level == SOL_SOCKET && last.name == SO_EVENTMASK &&
          (ULONG)last.val == pending, "setsockopt forwards the per-socket event mask");
    R.a[1] = cell + 4;
    w32(cell + 4, 4);
    CHECK(call_socket(96) == 0 && last.name == SO_EVENTMASK &&
          r32(cell) == 61 && r32(cell + 4) == 4, "getsockopt returns the 32-bit event mask");

    w32(cell - 4, 0xDEADBEEF);
    w32(cell + 4, 0xDEADBEEF);
    native_events = pending;
    native_event_dequeued = TRUE;
    CHECK(call_socket(300) == 0 && r32(cell) == pending && mem[cell] == 0x11 &&
          mem[cell + 3] == 0x44 && r32(cell - 4) == 0xDEADBEEF && r32(cell + 4) == 0xDEADBEEF,
          "a real descriptor 0 can report events, with bounded big-endian writeback");

    nret = -1;
    nerrno = EINVAL;
    native_event_dequeued = FALSE;
    w32(cell, 0xAABBCCDD);
    CHECK(call_socket(300) == (ULONG)-1 && r32(cell) == 0xAABBCCDD &&
          r32(ERRNO_CELL) == EBADF && call_socket(162) == EBADF,
          "an empty event queue preserves the output cell and errno");

    native_event_dequeued = TRUE;
    CHECK(call_socket(300) == (ULONG)-1 && r32(cell) == pending && r32(ERRNO_CELL) == EBADF,
          "an event for a retired descriptor preserves native mask writeback and errno");

    ctx.low_guard = TRUE;
    for (unsigned i = 0; i < sizeof(invalid_cells) / sizeof(invalid_cells[0]); i++)
    {
        int calls = native_calls;

        R.a[0] = invalid_cells[i];
        CHECK(call_socket(300) == (ULONG)-1 && r32(ERRNO_CELL) == EFAULT &&
              native_calls == calls, "an invalid output cell cannot consume an event");
    }
    ctx.low_guard = FALSE;

    R.a[0] = 0;
    CHECK(call_socket(270) == (ULONG)-1 && r32(ERRNO_CELL) == EOPNOTSUPP,
          "sendmsg fails explicitly");
    w32(ERRNO_CELL, 0);
    CHECK(call_socket(276) == (ULONG)-1 && r32(ERRNO_CELL) == EOPNOTSUPP,
          "recvmsg fails explicitly");

    printf("m68kemu socket descriptors: %u checks, %u failed\n", checks, failed);
    return failed ? 1 : 0;
}
