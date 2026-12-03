/*
    Copyright (C) 2026, The AROS Development Team. All rights reserved.
    Author: Michele Dipace (@kaffeine1)

    Host regression for errno and h_errno string tags.
*/

#define SOCKET_BRIDGE_FOCUSED
#include "test_socket_bridge.c"

static BOOL netdb_string(ULONG addr, ULONG base, const char *text)
{
    size_t len = strnlen(text, 256) + 1;   /* fixture literals are short */

    return base && addr >= base && addr - base <= heap_allocated_size &&
           len <= heap_allocated_size - (addr - base) && !memcmp(mem + addr, text, len);
}

int main(void)
{
    const ULONG list = 0x5000, ref = 0x5100;
    const ULONG last_cell = sizeof(mem) - 3;
    ULONG error_text, host_text, second_text, first_block;
    int calls;

    start_socket_fixture();

    w32(list, SBTM_GETVAL(SBTC_ERRNOSTRPTR));
    w32(list + 4, 35);
    w32(list + 8, TAG_DONE);
    CHECK(call_socket_taglist(list) == 0, "net.lib strerror's GETVAL tag is accepted");
    error_text = r32(list + 4);
    first_block = the_ts.sock_netdb;
    CHECK(netdb_string(error_text, first_block, native_errno_35),
          "errno 35 returns a guest address holding the native string");
    CHECK(tl_calls == 1 && tl_seen[0].ti_Tag == SBTM_GETVAL(SBTC_ERRNOSTRPTR) &&
          tl_seen[0].ti_Data == 35, "the native tag receives the requested errno");

    w32(list, SBTM_GETREF(SBTC_HERRNO));
    w32(list + 4, ref);
    w32(list + 8, SBTM_GETREF(SBTC_HERRNOSTRPTR));
    w32(list + 12, ref);
    w32(list + 16, TAG_DONE);
    CHECK(call_socket_taglist(list) == 0, "net.lib herror's two GETREF tags are accepted");
    host_text = r32(ref);
    CHECK(host_text != error_text && netdb_string(host_text, first_block, native_herrno_1) &&
          netdb_string(error_text, first_block, native_errno_35),
          "h_errno text has its own slot and leaves the errno text intact");
    CHECK(tl_calls == 3 && tl_seen[2].ti_Tag == SBTM_GETVAL(SBTC_HERRNOSTRPTR) &&
          tl_seen[2].ti_Data == 1 && r32(list + 12) == ref,
          "the REF tag passes the code by value and updates only the referenced cell");

    memset(native_long_error, 'x', sizeof(native_long_error) - 1);
    w32(list, SBTM_GETREF(SBTC_ERRNOSTRPTR));
    w32(list + 4, ref);
    w32(list + 8, TAG_DONE);
    w32(ref, 61);
    CHECK(call_socket_taglist(list) == 0 && r32(ref) == error_text && error_text > 61 &&
          !memcmp(mem + error_text, native_long_error, 79) && mem[error_text + 79] == 0 &&
          netdb_string(host_text, first_block, native_herrno_1),
          "a long error string is terminated at 79 bytes without overwriting h_errno");

    calls = tl_calls;
    w32(list + 4, last_cell);
    CHECK(call_socket_taglist(list) == 1 && tl_calls == calls, "an out-of-bounds REF cell fails before native lookup");
    ctx.low_guard = TRUE;
    w32(list + 4, 0x140);
    CHECK(call_socket_taglist(list) == 1 && tl_calls == calls, "a guarded REF cell fails before native lookup");
    ctx.low_guard = FALSE;
    w32(list, SBTM_SETVAL(SBTC_ERRNOSTRPTR));
    w32(list + 4, 35);
    CHECK(call_socket_taglist(list) == 1 && tl_calls == calls && r32(list + 4) == 35,
          "the error string tag is read-only");

    current_ts = &other_ts;
    w32(list, SBTM_GETVAL(SBTC_ERRNOSTRPTR));
    w32(list + 4, 35);
    heap_full = 1;
    CHECK(call_socket_taglist(list) == 1 && r32(list + 4) == 0 && !other_ts.sock_netdb,
          "failed guest allocation clears the output instead of leaving errno as an address");
    heap_full = 0;
    w32(list + 4, 35);
    CHECK(call_socket_taglist(list) == 0, "a second task can request its own error text");
    second_text = r32(list + 4);
    CHECK(second_text != error_text && netdb_string(second_text, other_ts.sock_netdb, native_errno_35) &&
          netdb_string(host_text, first_block, native_herrno_1),
          "the second task has an independent block");
    m68k_socket_task_end(&ctx, &other_ts);
    CHECK(!other_ts.sock_netdb && heap_frees == 1 && heap_freed_size == heap_allocated_size,
          "task cleanup frees the whole expanded block");

    printf("m68kemu socket error strings: %u checks, %u failed\n", checks, failed);
    return failed ? 1 : 0;
}
