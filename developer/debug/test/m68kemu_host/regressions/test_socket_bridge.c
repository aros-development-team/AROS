/*
    Copyright (C) 2026, The AROS Development Team. All rights reserved.

    Host test of rom/m68kemu/m68kemu_socket.c (bsdsocket.library for 68k
    programs, the TCP subset): the production file is compiled as it is, with
    the native bsdsocket calls replaced by recording stand-ins. The native
    constants here differ on purpose from the 68k ones, so every check that
    sees a native value also shows the conversion.
*/
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <strings.h>
#include <stdlib.h>

typedef uint8_t UBYTE; typedef uint16_t UWORD; typedef int16_t WORD; typedef uint32_t ULONG; typedef int32_t LONG;
typedef uintptr_t IPTR; typedef int BOOL; typedef const unsigned char *CONST_STRPTR;
typedef char *STRPTR;
#define TRUE 1
#define FALSE 0

/* native layer, deliberately not the 68k values */
#define AF_INET 33
#define SOL_SOCKET 7
#define SO_REUSEADDR 11
#define SO_KEEPALIVE 12
#define SO_SNDBUF 13
#define SO_RCVBUF 14
#define SO_ERROR 15
#define SO_TYPE 16
#define IPPROTO_TCP 17
#define TCP_NODELAY 18
#define FIONBIO 0x7001
#define FIONREAD 0x7002
#define EFAULT 14
#define EINVAL 22
#define EINPROGRESS 36
#define ENOPROTOOPT 42
#define EAFNOSUPPORT 47
#define ENETDOWN 50
#define EBADF 9
typedef ULONG socklen_t;
struct in_addr { ULONG s_addr; };
struct sockaddr { UBYTE sa_len, sa_family; char sa_data[14]; };
struct sockaddr_in { UBYTE sin_len, sin_family; UWORD sin_port; struct in_addr sin_addr; char sin_zero[8]; };
/* as the AROS SDK has it (aros/posixc/sys/select.h): 64 descriptors in signed 32-bit words */
#define FD_SETSIZE 64
typedef struct { int32_t fds_bits[FD_SETSIZE / 32]; } fd_set;
/* the SDK's own macros, signed shift included; the bridge does not use them */
#define NFDBITS 32
#define FD_ZERO(s) memset((s), 0, sizeof(*(s)))
#define FD_SET(n, p) ((p)->fds_bits[(n) / NFDBITS] |= (1 << ((n) % NFDBITS)))
#define FD_ISSET(n, p) ((p)->fds_bits[(n) / NFDBITS] & (1 << ((n) % NFDBITS)))
#define T_ISSET(fd, s) ((((uint32_t)(s)->fds_bits[(fd) / 32]) >> ((fd) % 32)) & 1u)
#define timeval n_timeval   /* the host headers have their own */
struct timeval { long tv_sec; long tv_usec; };

struct Library { UWORD lib_Version; };
struct M68KEmuContext {
    UBYTE *mem;
    ULONG mem_size;
    BOOL low_guard, trace_calls;
    UWORD num_libs, num_m68klibs;
    ULONG socket_base;
    struct { char name[64]; ULONG base, reopen; } m68klibs[1];
};
struct M68KTaskState {
    struct Library *sock_base;
    ULONG sock_opens, sock_errno_ptr;
    LONG sock_errno;
    UBYTE sock_errno_size;
    ULONG tail_pc, tail_d0, tail_a0, tail_a6;
};
struct M68KThunkEntry { UWORD lvo; IPTR (*fn)(struct M68KEmuContext *, void *); };
struct Regs { ULONG d[8], a[8]; };
#define THUNK_D(n) (((struct Regs *)cpu)->d[n])
#define THUNK_A(n) (((struct Regs *)cpu)->a[n])

static struct M68KTaskState the_ts, other_ts, *current_ts = &the_ts;
static struct M68KTaskState *m68k_ts(struct M68KEmuContext *c) { (void)c; return current_ts; }
static void m68k_low_write_trap(struct M68KEmuContext *c, ULONG a, const char *w) { (void)c; (void)a; (void)w; }
static int gil_held = 1, gil_releases, invalidations;
static void m68k_gil_release(struct M68KEmuContext *c) { (void)c; gil_held = 0; gil_releases++; }
static void m68k_gil_obtain(struct M68KEmuContext *c) { (void)c; gil_held = 1; }
static void m68k_engine_invalidate(struct M68KEmuContext *c) { (void)c; invalidations++; }

#include "constants.inc"
#define THUNK_PTR(n) (THUNK_A(n) && THUNK_A(n) < ctx->mem_size ? ctx->mem + THUNK_A(n) : NULL)
#define bug(...) ((void)0)

/* native library */
static struct Library native_lib = { 5 };
static int stack_up = 1, opens, closes, setup_calls, setup_vectors, setup_count;
static const struct M68KThunkEntry *setup_table;
static struct Library *OpenLibrary(CONST_STRPTR n, ULONG v) { (void)v; if (strcmp((const char *)n, "bsdsocket.library") || !stack_up) return NULL; opens++; return &native_lib; }
static void CloseLibrary(struct Library *l) { (void)l; closes++; }
static ULONG M68KEmu_SetupLibBase(struct M68KEmuContext *c, UWORD id, const char *name, UWORD nvec,
                                  const struct M68KThunkEntry *t, ULONG n, const struct M68KThunkEntry *g, ULONG ng)
{
    (void)id; (void)g; (void)ng;
    setup_calls++; setup_vectors = nvec; setup_count = (int)n; setup_table = t;
    if (strcmp(name, "bsdsocket.library"))
        return 0;
    c->socket_base = 0x9000;
    c->mem[c->socket_base + M68K_LIB_VERSION + 1] = (UBYTE)native_lib.lib_Version;
    return c->socket_base;
}

/* native calls, recording */
static LONG nerrno, nret;
static int blocked_with_gil;          /* a blocking call ran while the program lock was held */
static struct { LONG d, t, p, s, level, name, len, flags; struct sockaddr_in sa; void *buf; ULONG req; int val; } last;
static fd_set rin, win, ein; static int had_r, had_w, had_e, had_t, had_m; static struct timeval tvin; static ULONG maskin;
static LONG Errno(void) { return nerrno; }
static LONG socket(LONG d, LONG t, LONG p) { last.d = d; last.t = t; last.p = p; return nret; }
static LONG connect(LONG s, struct sockaddr *a, LONG l) { blocked_with_gil |= gil_held; last.s = s; last.len = l; memcpy(&last.sa, a, sizeof(last.sa)); return nret; }
static LONG send(LONG s, const void *b, LONG l, LONG f) { blocked_with_gil |= gil_held; last.s = s; last.buf = (void *)b; last.len = l; last.flags = f; return nret; }
static LONG recv(LONG s, void *b, LONG l, LONG f) { blocked_with_gil |= gil_held; last.s = s; last.buf = b; last.len = l; last.flags = f; if (nret > 0) memset(b, 0xAB, (size_t)nret); return nret; }
static LONG setsockopt(LONG s, LONG lv, LONG n, const void *v, LONG l) { last.s = s; last.level = lv; last.name = n; last.len = l; last.val = *(const int *)v; return nret; }
static LONG getsockopt(LONG s, LONG lv, LONG n, void *v, socklen_t *l) { last.s = s; last.level = lv; last.name = n; *(int *)v = 61; *l = 4; return nret; }
/* AROSTCP clears IOCPARM_LEN = sizeof(long) bytes for an _IOR request before it writes the int */
static LONG IoctlSocket(LONG s, ULONG req, char *a) { last.s = s; last.req = req; last.val = *(int *)a; if (req == FIONREAD) memset(a, 0, sizeof(long)); *(int *)a = 777; return nret; }
static LONG CloseSocket(LONG s) { last.s = s; return nret; }
static int native_calls;
static void (*after_accept)(void);
static BOOL recv_without_peer;
static struct sockaddr_in peer_sa;    /* what accept/recvfrom/getsockname report */
static LONG bind(LONG s, struct sockaddr *a, socklen_t l) { native_calls++; last.s = s; last.len = (LONG)l; memcpy(&last.sa, a, sizeof(last.sa)); return nret; }
static LONG listen(LONG s, LONG b) { native_calls++; last.s = s; last.len = b; return nret; }
static LONG accept(LONG s, struct sockaddr *a, socklen_t *l) { native_calls++; blocked_with_gil |= gil_held; last.s = s; last.name = a != NULL; if (a) { memcpy(a, &peer_sa, sizeof(peer_sa)); *l = sizeof(peer_sa); } if (after_accept) after_accept(); return nret; }
static LONG sendto(LONG s, const void *b, LONG l, LONG f, const struct sockaddr *to, socklen_t tl)
{ native_calls++; blocked_with_gil |= gil_held; last.s = s; last.buf = (void *)b; last.len = l; last.flags = f; last.name = to != NULL; if (to) memcpy(&last.sa, to, sizeof(last.sa)); last.level = (LONG)tl; return nret; }
static LONG recvfrom(LONG s, void *b, LONG l, LONG f, struct sockaddr *from, socklen_t *fl)
{ native_calls++; blocked_with_gil |= gil_held; last.s = s; last.buf = b; last.len = l; last.flags = f; if (nret > 0) memset(b, 0xCD, (size_t)nret); if (from && recv_without_peer) *fl = 0; else if (from) { memcpy(from, &peer_sa, sizeof(peer_sa)); *fl = sizeof(peer_sa); } return nret; }
static LONG shutdown(LONG s, LONG h) { native_calls++; last.s = s; last.len = h; return nret; }
static LONG getsockname(LONG s, struct sockaddr *a, socklen_t *l) { native_calls++; last.s = s; last.name = 0; memcpy(a, &peer_sa, sizeof(peer_sa)); *l = sizeof(peer_sa); return nret; }
static LONG getpeername(LONG s, struct sockaddr *a, socklen_t *l) { native_calls++; last.s = s; last.name = 1; memcpy(a, &peer_sa, sizeof(peer_sa)); *l = sizeof(peer_sa); return nret; }
static LONG WaitSelect(LONG n, fd_set *r, fd_set *w, fd_set *e, struct timeval *t, ULONG *m)
{
    blocked_with_gil |= gil_held; last.len = n;
    had_r = r != NULL; had_w = w != NULL; had_e = e != NULL; had_t = t != NULL; had_m = m != NULL;
    if (r) { rin = *r; memset(r, 0, sizeof(*r)); }
    if (w) { win = *w; }
    if (e) { ein = *e; }
    if (t) tvin = *t;
    if (m) { maskin = *m; *m = 0x100; }
    return nret;
}

#include "accessors.inc"
#include "socket_bridge.inc"

/* Keep the real classic Open/OldOpen/Close entry points. Only the unrelated
   class and disk library resolution paths are stand-ins. */
static ULONG M68KEmu_FindLibBase(struct M68KEmuContext *ctx, const char *name)
{
    return strcmp(name, "bsdsocket.library") ? 0 : ctx->socket_base;
}

static ULONG M68KEmu_OpenLibrary(struct M68KEmuContext *ctx, const char *name)
{
    ULONG base = M68KEmu_FindLibBase(ctx, name);
    return base ? base : m68k_socket_open(ctx, name);
}

static ULONG m68k_open_class_library(struct M68KEmuContext *ctx, const char *name, ULONG version)
{
    (void)ctx; (void)name; (void)version;
    return 0;
}

static ULONG M68KEmu_LoadM68KLibrary(struct M68KEmuContext *ctx, const char *name, ULONG version)
{
    (void)ctx; (void)name; (void)version;
    return 0;
}

static STRPTR FilePart(STRPTR name) { return name; }
#include "exec_library.inc"

static unsigned checks, failed;
#define CHECK(c, l) do { checks++; if (!(c)) { failed++; printf("FAIL line %d: %s\n", __LINE__, l); } } while (0)

static UBYTE mem[0x20000];
static struct M68KEmuContext ctx = {.mem = mem, .mem_size = sizeof(mem), .num_libs = 3};
static struct Regs R;
static void w32(ULONG a, ULONG v) { mem[a] = v >> 24; mem[a + 1] = v >> 16; mem[a + 2] = v >> 8; mem[a + 3] = v; }
static ULONG r32(ULONG a) { return ((ULONG)mem[a] << 24) | ((ULONG)mem[a + 1] << 16) | ((ULONG)mem[a + 2] << 8) | mem[a + 3]; }
#define ERRNO_CELL 0x4000
static void reset(void) { memset(&R, 0, sizeof(R)); memset(&last, 0, sizeof(last)); nret = 0; nerrno = 0; blocked_with_gil = 0; gil_releases = 0; memset(mem + ERRNO_CELL, 0, 4); }

static IPTR call_socket(UWORD lvo)
{
    for (int i = 0; i < setup_count; i++)
        if (setup_table[i].lvo == lvo)
            return setup_table[i].fn(&ctx, &R);
    return 0;   /* the emulator returns zero for an unimplemented vector */
}

static IPTR call_socket_taglist(ULONG list)
{
    R.a[0] = list;
    return call_socket(294);
}

static void test_taglist(void)
{
    const ULONG list = 0x5000, ref = 0x5100;
    reset();
    memset(&the_ts, 0, sizeof(the_ts));
    w32(list, SBTM_SETVAL(SBTC_LOGTAGPTR));
    w32(list + 8, SBTM_SETVAL(SBTC_BREAKMASK));
    w32(list + 16, SBTM_SETVAL(SBTC_HERRNOLONGPTR));
    w32(list + 24, SBTM_SETVAL(SBTC_ERRNOLONGPTR));
    w32(list + 28, ERRNO_CELL);
    w32(list + 32, TAG_DONE);
    CHECK(call_socket_taglist(list) == 0, "startup tags accepted");
    R.d[0] = 2;
    nret = -1;
    nerrno = EINPROGRESS;
    CHECK(thunk_socket_socket(&ctx, &R) == 0xFFFFFFFFu && r32(ERRNO_CELL) == EINPROGRESS,
          "-294 registers the guest cell written by a native socket failure");
    w32(list, SBTM_GETVAL(SBTC_ERRNO));
    w32(list + 4, 0);
    w32(list + 8, SBTM_GETREF(SBTC_ERRNO));
    w32(list + 12, ref);
    w32(list + 16, SBTM_SETVAL(0x1234));
    CHECK(call_socket_taglist(list) == 3 && r32(list + 4) == EINPROGRESS &&
          r32(ref) == EINPROGRESS, "GETVAL and GETREF return errno before the first unsupported tag");
    w32(list, SBTM_SETREF(SBTC_ERRNOWORDPTR));
    w32(list + 4, ref);
    w32(ref, ERRNO_CELL + 4);
    w32(list + 8, SBTM_SETVAL(SBTC_ERRNOBYTEPTR));
    w32(list + 12, sizeof(mem));
    CHECK(call_socket_taglist(list) == 2 && the_ts.sock_errno_size == 2 &&
          the_ts.sock_errno_ptr == ERRNO_CELL + 4, "a bad pointer preserves the preceding word registration");
    w32(list + 12, ERRNO_CELL + 6);
    w32(list + 16, TAG_DONE);
    CHECK(call_socket_taglist(list) == 0 && the_ts.sock_errno_size == 1 &&
          the_ts.sock_errno_ptr == ERRNO_CELL + 6, "byte errno registration");
    ctx.low_guard = 1;
    w32(list, SBTM_GETREF(SBTC_ERRNO));
    w32(list + 4, 0x140);
    CHECK(call_socket_taglist(list) == 1, "GETREF refuses to write over emulator stubs");
    ctx.low_guard = 0;
    CHECK(call_socket_taglist(sizeof(mem) - 1) == 1, "truncated tag is refused");
    w32(list, TAG_IGNORE);
    w32(list + 8, TAG_SKIP);
    w32(list + 12, 1);
    w32(list + 16, SBTM_SETVAL(0x1234));
    w32(list + 24, TAG_MORE);
    w32(list + 28, ref);
    w32(ref, SBTM_SETVAL(0x1234));
    CHECK(call_socket_taglist(list) == 5, "index includes ignored, skipped and chained items");
    w32(ref, TAG_MORE);
    w32(ref + 4, ref);
    CHECK(call_socket_taglist(ref) != 0, "cyclic TAG_MORE terminates with an error");
    m68k_socket_task_end(&ctx, &the_ts);
}

static void test_library_lifetime(void)
{
    const ULONG name = 0x5200;
    reset();
    opens = closes = 0;
    memcpy(mem + name, "bsdsocket.library", sizeof("bsdsocket.library"));
    R.a[1] = name;
    R.d[0] = native_lib.lib_Version + 1;
    CHECK(thunk_exec_OpenLibrary(&ctx, &R) == 0 && !opens, "rejected version does not open a task base");
    R.d[0] = native_lib.lib_Version;
    CHECK(thunk_exec_OpenLibrary(&ctx, &R) == ctx.socket_base &&
          thunk_exec_OldOpenLibrary(&ctx, &R) == ctx.socket_base,
          "OpenLibrary and OldOpenLibrary share the guest base");
    CHECK(the_ts.sock_opens == 2 && opens == 1, "two opens keep one native base");
    current_ts = &other_ts;
    CHECK(thunk_exec_OpenLibrary(&ctx, &R) == ctx.socket_base &&
          other_ts.sock_opens == 1 && opens == 2, "another task opens its own native base");
    current_ts = &the_ts;
    R.a[0] = ERRNO_CELL;
    R.d[0] = 4;
    thunk_socket_SetErrnoPtr(&ctx, &R);
    R.d[0] = 10;
    thunk_socket_socket(&ctx, &R);
    R.a[1] = 0x8000;
    thunk_exec_CloseLibrary(&ctx, &R);
    CHECK(!closes && the_ts.sock_opens == 2, "another library base does not affect the socket count");
    R.a[1] = ctx.socket_base;
    thunk_exec_CloseLibrary(&ctx, &R);
    CHECK(!closes && the_ts.sock_opens == 1 && the_ts.sock_errno_ptr == ERRNO_CELL,
          "the first close retains the base and errno registration");
    thunk_exec_CloseLibrary(&ctx, &R);
    CHECK(closes == 1 && !the_ts.sock_opens && !the_ts.sock_base &&
          !the_ts.sock_errno_ptr && !the_ts.sock_errno_size && !the_ts.sock_errno,
          "last close drops the native base and all guest errno state");
    CHECK(other_ts.sock_base != NULL && other_ts.sock_opens == 1, "another task's base stays open");
    thunk_exec_CloseLibrary(&ctx, &R);
    CHECK(closes == 1, "extra close cannot release another task's base");
    R.a[1] = name;
    CHECK(thunk_exec_OldOpenLibrary(&ctx, &R) == ctx.socket_base && opens == 3 &&
          thunk_socket_Errno(&ctx, &R) == 0, "reopen starts with a fresh native base and errno");
    m68k_socket_task_end(&ctx, &the_ts);
    m68k_socket_task_end(&ctx, &other_ts);
    CHECK(closes == 3 && !the_ts.sock_opens && !other_ts.sock_opens,
          "task exit releases any remaining native opens");
}

static void change_peer_length(void)
{
    w32(0x5120, 16);
}

static void test_address_calls(void)
{
    reset();
    R.a[0] = ERRNO_CELL;
    R.d[0] = 4;
    thunk_socket_SetErrnoPtr(&ctx, &R);
    /* bind, listen, accept */
    reset(); native_calls = 0; memset(mem + 0x5000, 0, 16); mem[0x5001] = 2; mem[0x5002] = 0x1F; mem[0x5003] = 0x90;   /* port 8080, INADDR_ANY */
    R.d[0] = 7; R.a[0] = 0x5000; R.d[1] = 16;
    CHECK(call_socket(36) == 0 && last.sa.sin_family == AF_INET && last.len == sizeof(struct sockaddr_in) && mem[0x5002] == 0x1F, "bind: sockaddr converted");
    reset(); R.d[0] = 7; R.d[1] = 5;
    CHECK(call_socket(42) == 0 && last.s == 7 && last.len == 5, "listen passed on");
    memset(&peer_sa, 0, sizeof(peer_sa)); peer_sa.sin_len = sizeof(peer_sa); peer_sa.sin_family = AF_INET;
    memcpy(&peer_sa.sin_port, "\x30\x39", 2); memcpy(&peer_sa.sin_addr, "\x0a\x00\x02\x02", 4);       /* 10.0.2.2:12345 */
    reset(); memset(mem + 0x5100, 0xEE, 32); w32(0x5120, 16); R.d[0] = 7; R.a[0] = 0x5100; R.a[1] = 0x5120; nret = 8;
    CHECK(call_socket(48) == 8 && !blocked_with_gil, "accept: the native descriptor, lock released");
    CHECK(mem[0x5100] == 16 && mem[0x5101] == 2 && mem[0x5102] == 0x30 && mem[0x5103] == 0x39 && mem[0x5104] == 10 && mem[0x5107] == 2 && r32(0x5120) == 16,
          "accept: the peer in the 68k layout (len 16, family 2, network order), length 16");
    reset(); w32(0x5120, 6); memset(mem + 0x5100, 0xEE, 16); R.d[0] = 7; R.a[0] = 0x5100; R.a[1] = 0x5120; nret = 9;
    CHECK(call_socket(48) == 9 && mem[0x5105] == 0 && mem[0x5106] == 0xEE && r32(0x5120) == 16, "accept: a short buffer gets 6 bytes, the length says 16");
    reset(); native_calls = 0; R.a[0] = 0x5100; R.a[1] = sizeof(mem) - 2;
    CHECK(call_socket(48) == 0xFFFFFFFFu && r32(ERRNO_CELL) == EFAULT && native_calls == 0, "accept: addrlen outside memory: EFAULT before the native call (no socket left behind)");
    reset(); R.d[0] = 7; nret = 10;
    CHECK(call_socket(48) == 10 && !last.name, "accept without an address");

    /* A second task can change the length while accept is blocked. */
    reset(); memset(mem + 0x5100, 0xEE, 16); w32(0x5120, 6);
    R.a[0] = 0x5100; R.a[1] = 0x5120; nret = 8; after_accept = change_peer_length;
    CHECK(call_socket(48) == 8 && mem[0x5105] == 0 && mem[0x5106] == 0xEE &&
          r32(0x5120) == 16, "accept uses the length checked before it released the lock");
    after_accept = NULL;
    reset(); native_calls = 0; R.a[0] = 0x5100;
    CHECK(call_socket(48) == 0xFFFFFFFFu && r32(ERRNO_CELL) == EFAULT &&
          native_calls == 0, "accept requires a length when an output address is supplied");

    /* sendto, recvfrom, shutdown */
    reset(); memset(mem + 0x5200, 0, 16); mem[0x5201] = 2; mem[0x5202] = 0; mem[0x5203] = 53; memcpy(mem + 0x5204, "\x0a\x00\x02\x03", 4);
    R.d[0] = 7; R.a[0] = 0x2000; R.d[1] = 40; R.d[2] = 0; R.a[1] = 0x5200; R.d[3] = 16; nret = 40;
    CHECK(call_socket(60) == 40 && last.buf == mem + 0x2000 && last.name == 1 && last.sa.sin_family == AF_INET && !blocked_with_gil, "sendto: buffer in place, address converted");
    reset(); R.d[0] = 7; R.a[0] = 0x2000; R.d[1] = 4; nret = 4;
    CHECK(call_socket(60) == 4 && last.name == 0, "sendto without an address");
    reset(); native_calls = 0; R.a[0] = 0x2000; R.d[1] = 4; R.a[1] = 0x5200; R.d[3] = 3;
    CHECK(call_socket(60) == 0xFFFFFFFFu && r32(ERRNO_CELL) == EINVAL && native_calls == 0, "sendto tolen 3: EINVAL, no native call");
    reset(); invalidations = 0; memset(mem + 0x5300, 0, 16); w32(0x5310, 16); R.d[0] = 7; R.a[0] = 0x3000; R.d[1] = 64; R.a[1] = 0x5300; R.a[2] = 0x5310; nret = 12;
    CHECK(call_socket(72) == 12 && mem[0x3000] == 0xCD && invalidations == 1 && mem[0x5301] == 2 && mem[0x5304] == 10 && r32(0x5310) == 16 && !blocked_with_gil,
          "recvfrom: data in place, the sender in the 68k layout, engine told");
    reset(); native_calls = 0; ctx.low_guard = 1; R.a[0] = 0x3000; R.d[1] = 8; R.a[1] = 0x5300; R.a[2] = 0x160;
    CHECK(call_socket(72) == 0xFFFFFFFFu && r32(ERRNO_CELL) == EFAULT && native_calls == 0, "recvfrom: fromlen over the stubs: EFAULT, no native call");
    ctx.low_guard = 0;
    reset(); R.d[0] = 7; R.d[1] = 2;
    CHECK(call_socket(84) == 0 && last.len == 2, "shutdown passed on");

    reset(); w32(0x5310, 16); memset(mem + 0x5300, 0xEE, 16);
    R.a[1] = 0x5300; R.a[2] = 0x5310; recv_without_peer = TRUE;
    CHECK(call_socket(72) == 0 && !r32(0x5310) && mem[0x5300] == 0xEE,
          "recvfrom without a native source address reports zero bytes of address");
    recv_without_peer = FALSE;

    /* getsockname, getpeername */
    reset(); w32(0x5410, 16); R.d[0] = 7; R.a[0] = 0x5400; R.a[1] = 0x5410;
    CHECK(call_socket(102) == 0 && last.name == 0 && mem[0x5401] == 2 && r32(0x5410) == 16, "getsockname in the 68k layout");
    reset(); w32(0x5410, 16); R.d[0] = 7; R.a[0] = 0x5400; R.a[1] = 0x5410;
    CHECK(call_socket(108) == 0 && last.name == 1, "getpeername");
    reset(); R.d[0] = 7; R.a[0] = 0x5400; R.a[1] = 0;
    CHECK(call_socket(102) == 0xFFFFFFFFu && r32(ERRNO_CELL) == EFAULT, "getsockname without a length: EFAULT");
}

int main(void)
{
    /* open */
    stack_up = 0;
    CHECK(m68k_socket_open(&ctx, "bsdsocket.library") == 0 && setup_calls == 0, "no native stack: no base");
    stack_up = 1;
    CHECK(m68k_socket_open(&ctx, "bsdsocket.library") == 0x9000 && setup_calls == 1, "native stack: a base");
    CHECK(setup_vectors == 54, "jump table to -300");
    CHECK(opens == 1 && closes == 1, "the probe open is closed again");

    /* per-task base, errno cell */
    reset(); opens = closes = 0;
    R.a[0] = ERRNO_CELL; R.d[0] = 4;
    CHECK(thunk_socket_SetErrnoPtr(&ctx, &R) == 0 && the_ts.sock_errno_ptr == ERRNO_CELL && the_ts.sock_errno_size == 4, "SetErrnoPtr 4");
    reset(); R.d[0] = 2; R.d[1] = 1; R.d[2] = 0; nret = 5;
    CHECK(thunk_socket_socket(&ctx, &R) == 5 && last.d == AF_INET && last.t == 1 && last.p == 0, "socket: AF_INET converted, type and protocol passed");
    CHECK(opens == 1 && the_ts.sock_base == &native_lib, "the task's native base opened on its first call");
    reset(); R.d[0] = 2; nret = 6;
    CHECK(thunk_socket_socket(&ctx, &R) == 6 && opens == 1, "and not again");
    reset(); R.d[0] = 10;
    CHECK(thunk_socket_socket(&ctx, &R) == 0xFFFFFFFFu && r32(ERRNO_CELL) == EAFNOSUPPORT, "another domain: -1, errno EAFNOSUPPORT in the program's cell");
    CHECK(thunk_socket_Errno(&ctx, &R) == EAFNOSUPPORT, "Errno() gives it too");

    /* connect */
    reset(); memset(mem + 0x1000, 0, 16); mem[0x1001] = 2; mem[0x1002] = 0x00; mem[0x1003] = 0x50;
    mem[0x1004] = 93; mem[0x1005] = 184; mem[0x1006] = 215; mem[0x1007] = 14;
    R.d[0] = 5; R.a[0] = 0x1000; R.d[1] = 16;
    CHECK(thunk_socket_connect(&ctx, &R) == 0, "connect with sin_len 0");
    CHECK(last.sa.sin_len == sizeof(struct sockaddr_in) && last.sa.sin_family == AF_INET && last.len == sizeof(struct sockaddr_in), "native sockaddr: length and family set");
    CHECK(memcmp(&last.sa.sin_port, mem + 0x1002, 2) == 0 && memcmp(&last.sa.sin_addr, mem + 0x1004, 4) == 0, "port and address in network order");
    CHECK(!blocked_with_gil && gil_releases == 1 && gil_held, "the program lock let go while it waits, held again after");
    reset(); R.a[0] = 0x1000; R.d[1] = 7;
    CHECK(thunk_socket_connect(&ctx, &R) == 0xFFFFFFFFu && r32(ERRNO_CELL) == EINVAL, "namelen 7: EINVAL");
    reset(); mem[0x1001] = 10; R.a[0] = 0x1000; R.d[1] = 16;
    CHECK(thunk_socket_connect(&ctx, &R) == 0xFFFFFFFFu && r32(ERRNO_CELL) == EAFNOSUPPORT, "family 10: EAFNOSUPPORT"); mem[0x1001] = 2;
    reset(); R.a[0] = sizeof(mem) - 4; R.d[1] = 16;
    CHECK(thunk_socket_connect(&ctx, &R) == 0xFFFFFFFFu && r32(ERRNO_CELL) == EFAULT, "outside memory: EFAULT");
    reset(); R.a[0] = 0x1000; R.d[1] = 16; nret = -1; nerrno = EINPROGRESS;
    CHECK(thunk_socket_connect(&ctx, &R) == 0xFFFFFFFFu && r32(ERRNO_CELL) == EINPROGRESS, "a native failure keeps the native errno");

    /* send, recv */
    reset(); R.d[0] = 5; R.a[0] = 0x2000; R.d[1] = 100; R.d[2] = 0; nret = 100;
    CHECK(thunk_socket_send(&ctx, &R) == 100 && last.buf == mem + 0x2000 && last.len == 100 && !blocked_with_gil, "send: the buffer in place, lock released");
    reset(); R.a[0] = 0x2000; R.d[1] = 0x7FFFFFFF;
    CHECK(thunk_socket_send(&ctx, &R) == 0xFFFFFFFFu && r32(ERRNO_CELL) == EFAULT, "send longer than memory: EFAULT");
    reset(); R.a[0] = 0x2000; R.d[1] = 0x80000000u;
    CHECK(thunk_socket_send(&ctx, &R) == 0xFFFFFFFFu && r32(ERRNO_CELL) == EINVAL, "negative length: EINVAL");
    reset(); invalidations = 0; R.d[0] = 5; R.a[0] = 0x3000; R.d[1] = 64; nret = 10;
    CHECK(thunk_socket_recv(&ctx, &R) == 10 && mem[0x3000] == 0xAB && mem[0x3009] == 0xAB && invalidations == 1 && !blocked_with_gil, "recv writes in place, the engine is told");
    reset(); ctx.low_guard = 1; R.a[0] = 0x100; R.d[1] = 16; nret = 16;
    CHECK(thunk_socket_recv(&ctx, &R) == 0xFFFFFFFFu && last.buf == NULL && r32(ERRNO_CELL) == EFAULT, "recv over the guarded low memory: EFAULT, no native call");
    ctx.low_guard = 0;

    /* options */
    reset(); R.d[0] = 5; R.d[1] = 0xffff; R.d[2] = 0x1001; R.a[0] = 0x2100; R.d[3] = 4; w32(0x2100, 65536);
    CHECK(thunk_socket_setsockopt(&ctx, &R) == 0 && last.level == SOL_SOCKET && last.name == SO_SNDBUF && last.val == 65536, "setsockopt SO_SNDBUF converted");
    reset(); R.d[1] = 0xffff; R.d[2] = 0x1001; R.a[0] = 0x2100; R.d[3] = 2;
    CHECK(thunk_socket_setsockopt(&ctx, &R) == 0xFFFFFFFFu && r32(ERRNO_CELL) == EINVAL, "optlen 2: EINVAL");
    reset(); R.d[1] = 0xffff; R.d[2] = 0x2000; R.a[0] = 0x2100; R.d[3] = 4;
    CHECK(thunk_socket_setsockopt(&ctx, &R) == 0xFFFFFFFFu && r32(ERRNO_CELL) == ENOPROTOOPT, "unknown option: ENOPROTOOPT");
    reset(); R.d[0] = 5; R.d[1] = 0xffff; R.d[2] = 0x1007; R.a[0] = 0x2200; R.a[1] = 0x2204; w32(0x2204, 4);
    CHECK(thunk_socket_getsockopt(&ctx, &R) == 0 && last.name == SO_ERROR && r32(0x2200) == 61 && r32(0x2204) == 4, "getsockopt SO_ERROR written big-endian");
    reset(); R.d[1] = 0xffff; R.d[2] = 0x1007; R.a[0] = 0x2200; R.a[1] = 0x2204; w32(0x2204, 2);
    CHECK(thunk_socket_getsockopt(&ctx, &R) == 0xFFFFFFFFu && r32(ERRNO_CELL) == EINVAL, "optlen below 4: EINVAL");
    reset(); R.d[1] = 6; R.d[2] = 1; R.a[0] = 0x2100; R.d[3] = 4; w32(0x2100, 1);
    CHECK(thunk_socket_setsockopt(&ctx, &R) == 0 && last.level == IPPROTO_TCP && last.name == TCP_NODELAY, "TCP_NODELAY converted");

    /* ioctl, close */
    reset(); R.d[0] = 5; R.d[1] = 0x8004667e; R.a[0] = 0x2300; w32(0x2300, 1);
    CHECK(thunk_socket_IoctlSocket(&ctx, &R) == 0 && last.req == FIONBIO && last.val == 1 && r32(0x2300) == 1, "FIONBIO converted, the program's value left");
    reset(); R.d[1] = 0x4004667f; R.a[0] = 0x2300;
    CHECK(thunk_socket_IoctlSocket(&ctx, &R) == 0 && last.req == FIONREAD && r32(0x2300) == 777, "FIONREAD written back");
    reset(); R.d[1] = 0x12345678; R.a[0] = 0x2300;
    CHECK(thunk_socket_IoctlSocket(&ctx, &R) == 0xFFFFFFFFu && r32(ERRNO_CELL) == EINVAL, "another request: EINVAL");
    reset(); R.d[0] = 5;
    CHECK(thunk_socket_CloseSocket(&ctx, &R) == 0 && last.s == 5, "CloseSocket passed on");

    /* WaitSelect */
    reset(); memset(mem + 0x2400, 0, 0x40);
    w32(0x2400, (1u << 3) | (1u << 31)); w32(0x2404, 1u << 13);   /* read set: fd 3 and 31; fd 45 is at/above nfds 40 */
    w32(0x2410, 0); w32(0x2414, 1u << 1);                    /* write set: fd 33 */
    w32(0x2420, 2); w32(0x2424, 500000);                     /* 2.5 s */
    w32(0x2430, 0x1000);                                     /* signal mask */
    R.d[0] = 40; R.a[0] = 0x2400; R.a[1] = 0x2410; R.a[2] = 0; R.a[3] = 0x2420; R.d[1] = 0x2430; nret = 1;
    CHECK(thunk_socket_WaitSelect(&ctx, &R) == 1 && !blocked_with_gil, "WaitSelect, lock released");
    CHECK(T_ISSET(3, &rin) && T_ISSET(31, &rin) && T_ISSET(33, &win) && had_r && had_w && !had_e, "native sets from the 68k words, bit 31 unsigned");
    CHECK(tvin.tv_sec == 2 && tvin.tv_usec == 500000 && maskin == 0x1000, "timeout and mask read");
    CHECK(r32(0x2400) == 0 && (r32(0x2404) & (1u << 13)) && r32(0x2414) == (1u << 1) && r32(0x2430) == 0x100, "results written back, bits at/above nfds kept, mask returned");
    reset(); w32(0x2424, 1000000); R.d[0] = 4; R.a[3] = 0x2420;
    CHECK(thunk_socket_WaitSelect(&ctx, &R) == 0xFFFFFFFFu && r32(ERRNO_CELL) == EINVAL, "tv_usec 1000000: EINVAL");
    reset(); R.d[0] = 2000;
    CHECK(thunk_socket_WaitSelect(&ctx, &R) == 0xFFFFFFFFu && r32(ERRNO_CELL) == EINVAL, "nfds 2000: EINVAL");
    reset(); R.d[0] = 0; nret = 0;
    CHECK(thunk_socket_WaitSelect(&ctx, &R) == 0 && !had_r && !had_w && !had_e && !had_t && !had_m, "no sets, no timeout, no mask: NULLs");
    reset(); memset(mem + 0x2500, 0, 16); w32(0x2500, 0); w32(0x2504, 1u << 31); R.d[0] = 64; R.a[0] = 0x2500; nret = 1;
    CHECK(thunk_socket_WaitSelect(&ctx, &R) == 1 && T_ISSET(63, &rin), "nfds 64: descriptor 63, the last a native set holds");
    reset(); w32(0x2508, 1u << 0); R.d[0] = 65; R.a[0] = 0x2500; last.len = -1;
    CHECK(thunk_socket_WaitSelect(&ctx, &R) == 0xFFFFFFFFu && r32(ERRNO_CELL) == EBADF && last.len == -1, "descriptor 64 set: EBADF, no native call");
    reset(); w32(0x2508, 0); w32(0x2504, 0); w32(0x250C, 0); R.d[0] = 100; R.a[0] = 0x2500; nret = 0;
    CHECK(thunk_socket_WaitSelect(&ctx, &R) == 0 && last.len == 64, "nfds 100 with nothing above 63: accepted, native nfds clamped to 64");
    reset(); ctx.low_guard = 1; R.d[0] = 8; R.a[1] = 0x140; last.len = -1;
    CHECK(thunk_socket_WaitSelect(&ctx, &R) == 0xFFFFFFFFu && r32(ERRNO_CELL) == EFAULT && last.len == -1, "an fd_set over the emulator's stubs at 0x140: EFAULT, no native call");
    ctx.low_guard = 0;

    /* errno cell sizes */
    reset(); R.a[0] = ERRNO_CELL + 0x10; R.d[0] = 1; thunk_socket_SetErrnoPtr(&ctx, &R);
    reset(); R.d[0] = 10; thunk_socket_socket(&ctx, &R);
    CHECK(mem[ERRNO_CELL + 0x10] == EAFNOSUPPORT, "a one-byte errno cell");
    reset(); R.a[0] = ERRNO_CELL + 0x20; R.d[0] = 8; thunk_socket_SetErrnoPtr(&ctx, &R);
    reset(); R.d[0] = 10; thunk_socket_socket(&ctx, &R);
    CHECK(r32(ERRNO_CELL + 0x20) == 0 && r32(ERRNO_CELL + 0x24) == EAFNOSUPPORT, "an eight-byte errno cell");
    reset(); ctx.low_guard = 1; R.a[0] = 0x150; R.d[0] = 4;
    CHECK(thunk_socket_SetErrnoPtr(&ctx, &R) == 0xFFFFFFFFu && the_ts.sock_errno_ptr == ERRNO_CELL + 0x20, "an errno cell over the stubs refused");
    ctx.low_guard = 0;
    reset(); R.a[0] = ERRNO_CELL; R.d[0] = 3;
    CHECK(thunk_socket_SetErrnoPtr(&ctx, &R) == 0xFFFFFFFFu && the_ts.sock_errno_ptr == ERRNO_CELL + 0x20, "size 3 refused, the old cell kept");

    test_address_calls();

    /* the task leaves the program */
    m68k_socket_task_end(&ctx, &the_ts);
    CHECK(closes == 1 && the_ts.sock_base == NULL && the_ts.sock_errno_ptr == 0, "task end closes its native base and forgets its errno cell");
    m68k_socket_task_end(&ctx, &the_ts);
    CHECK(closes == 1, "and only once");
    reset(); stack_up = 0; R.d[0] = 2;
    CHECK(thunk_socket_socket(&ctx, &R) == 0xFFFFFFFFu && thunk_socket_Errno(&ctx, &R) == ENETDOWN, "no native stack for the task: ENETDOWN");
    stack_up = 1;
    test_taglist();
    test_library_lifetime();
    printf("m68kemu socket bridge: %u checks, %u failed\n", checks, failed);
    return failed ? 1 : 0;
}
