/*
    Copyright (C) 2026, The AROS Development Team. All rights reserved.

    IPv4 bsdsocket.library bridge for 68k programs.

    The program gets one 68k library base; each of its tasks gets its own
    native SocketBase. The task opens it at its first OpenLibrary (or first
    call through a shared guest base) and closes it on its last CloseLibrary
    or on task exit. Descriptors belong to that native SocketBase.

    Every structure the program passes is read from its memory in the 68k
    layout and converted: struct sockaddr_in (sin_len may be 0, as old
    headers leave it), fd_set as big-endian 32-bit words, struct timeval
    as two big-endian ULONGs, option and ioctl values as big-endian LONGs.
    Buffers are bounded by the program's memory and passed to native code
    in place. Calls that can block let go
    of the program lock while they wait.

    Provides IPv4 stream and datagram I/O, socket options and names,
    descriptor and signal waits, socket hand-over, name and service lookups,
    errno and socket base tags. Resolver results and address text live in
    separate areas of each task's guest memory. Unimplemented
    vectors through -300 use the emulator's unimplemented-call path.
*/

#include <exec/types.h>
#include <exec/memory.h>
#include <proto/exec.h>
#define __BSDSOCKET_NOLIBBASE__   /* each thunk has its own SocketBase, the task's */
#include <sys/socket.h>           /* the socket types before the bsdsocket prototypes name them */
#include <sys/ioctl.h>
#include <sys/errno.h>
#include <sys/time.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <netdb.h>
#include <proto/bsdsocket.h>
#include <bsdsocket/socketbasetags.h>
#include <string.h>

#include "m68kemu_intern.h"
#include "m68kemu_thunks.h"

/* the 68k values (AmiTCP/NDK headers), compared with the program's arguments */
#define M68K_AF_INET        2
#define M68K_SOL_SOCKET     0xffff
#define M68K_SO_REUSEADDR   0x0004
#define M68K_SO_KEEPALIVE   0x0008
#define M68K_SO_SNDBUF      0x1001
#define M68K_SO_RCVBUF      0x1002
#define M68K_SO_ERROR       0x1007
#define M68K_SO_TYPE        0x1008
#define M68K_SO_EVENTMASK   0x2001
#define M68K_IPPROTO_TCP    6
#define M68K_TCP_NODELAY    1
#define M68K_FIONBIO        0x8004667eUL
#define M68K_FIONREAD       0x4004667fUL

#define SOCK_IO_MAX         (1024 * 1024)   /* bytes one send or recv moves */
#define SOCK_FD_MAX         1024            /* highest nfds WaitSelect takes */
#define SOCK_FD_NATIVE      FD_SETSIZE      /* descriptors a native fd_set holds (64 on AROS) */
#define SOCK_VECTORS        (300 / 6 + 4)   /* the jump table reaches -300 */


#define SOCK_NAME_MAX       256
/* Independent result areas in the task's guest netdb block. */
#define SOCK_NETDB_HOST     0
#define SOCK_NETDB_SERV     768
#define SOCK_NETDB_NTOA     1008
#define SOCK_ERROR_TEXT_MAX 80
#define SOCK_NETDB_ERRNO    1024
#define SOCK_NETDB_HERRNO   (SOCK_NETDB_ERRNO + SOCK_ERROR_TEXT_MAX)
#define SOCK_NETDB_PROTO    (SOCK_NETDB_HERRNO + SOCK_ERROR_TEXT_MAX)
#define SOCK_NETDB_SIZE     (SOCK_NETDB_PROTO + 256)

/* ---------------------------------------------------------------------- */
/* conversions: pure, no native call                                       */

/* the program's struct sockaddr_in at m of len bytes -> *out. 0, or an errno */
static LONG sock_addr_in(struct M68KEmuContext *ctx, ULONG m, ULONG len, struct sockaddr_in *out)
{
    if (len < 8 || len > 128)
        return EINVAL;
    if (!m68k_in_mem(ctx, m, len))
        return EFAULT;
    if (ctx->mem[m + 1] != M68K_AF_INET)
        return EAFNOSUPPORT;
    memset(out, 0, sizeof(*out));
    out->sin_len = sizeof(*out);
    out->sin_family = AF_INET;
    memcpy(&out->sin_port, ctx->mem + m + 2, 2);    /* network order in both layouts */
    memcpy(&out->sin_addr, ctx->mem + m + 4, 4);
    return 0;
}

/* a native fd_set holds SOCK_FD_NATIVE descriptors as 32-bit words (fd_mask);
   the bits are set and read unsigned, not with FD_SET's signed shift */
static void sock_fd_set(fd_set *s, LONG fd)
{
    ((ULONG *)s->fds_bits)[fd >> 5] |= 1UL << (fd & 31);
}

static BOOL sock_fd_isset(const fd_set *s, LONG fd)
{
    return (((const ULONG *)s->fds_bits)[fd >> 5] >> (fd & 31)) & 1;
}

/* the program's fd_set at m, for descriptors below nfds -> *out. The words
   must be the program's to write, as the result goes back there. A set bit
   at or above SOCK_FD_NATIVE names a descriptor no native SocketBase has.
   0, or EFAULT / EBADF */
static LONG sock_fdset_in(struct M68KEmuContext *ctx, ULONG m, LONG nfds, fd_set *out)
{
    ULONG words = ((ULONG)nfds + 31) / 32;

    memset(out, 0, sizeof(*out));
    if (!m || !words)
        return 0;
    if (!m68k_in_mem(ctx, m, words * 4) || m68k_guest_write_guarded(ctx, m, words * 4))
        return EFAULT;
    for (LONG fd = 0; fd < nfds; fd++)
        if (m68k_read32(ctx, m + (fd >> 5) * 4) & (1UL << (fd & 31)))
        {
            if (fd >= SOCK_FD_NATIVE)
                return EBADF;
            sock_fd_set(out, fd);
        }
    return 0;
}

/* *in -> the program's fd_set at m (checked by sock_fdset_in): the words below
   nfds; bits of the last word at or above nfds keep what the program had there */
static void sock_fdset_out(struct M68KEmuContext *ctx, ULONG m, LONG nfds, const fd_set *in)
{
    ULONG words = ((ULONG)nfds + 31) / 32;

    if (!m)
        return;
    for (ULONG w = 0; w < words; w++)
    {
        ULONG v = 0, keep = 0;

        for (int b = 0; b < 32; b++)
        {
            LONG fd = (LONG)(w * 32 + b);

            if (fd >= nfds)
                keep |= 1UL << b;
            else if (fd < SOCK_FD_NATIVE && sock_fd_isset(in, fd))
                v |= 1UL << b;
        }
        if (keep)
            v |= m68k_read32(ctx, m + w * 4) & keep;
        m68k_write32(ctx, m + w * 4, v);
    }
}

/* the program's struct timeval (two ULONGs) at m -> *out. 0, or EFAULT/EINVAL */
static LONG sock_timeval_in(struct M68KEmuContext *ctx, ULONG m, struct timeval *out)
{
    ULONG s, us;

    if (!m68k_in_mem(ctx, m, 8))
        return EFAULT;
    s = m68k_read32(ctx, m);
    us = m68k_read32(ctx, m + 4);
    if (s > 100000000 || us >= 1000000)
        return EINVAL;
    out->tv_sec = s;
    out->tv_usec = us;
    return 0;
}

/* a 68k (level, name) the bridge passes on as an integer option -> native; FALSE when not one */
static BOOL sock_option(LONG level, LONG name, int *nlevel, int *nname)
{
    if (level == M68K_SOL_SOCKET)
    {
        *nlevel = SOL_SOCKET;
        switch (name)
        {
            case M68K_SO_REUSEADDR: *nname = SO_REUSEADDR; return TRUE;
            case M68K_SO_KEEPALIVE: *nname = SO_KEEPALIVE; return TRUE;
            case M68K_SO_SNDBUF:    *nname = SO_SNDBUF;    return TRUE;
            case M68K_SO_RCVBUF:    *nname = SO_RCVBUF;    return TRUE;
            case M68K_SO_ERROR:     *nname = SO_ERROR;     return TRUE;
            case M68K_SO_TYPE:      *nname = SO_TYPE;      return TRUE;
            case M68K_SO_EVENTMASK: *nname = SO_EVENTMASK; return TRUE;
        }
        return FALSE;
    }
    if (level == M68K_IPPROTO_TCP && name == M68K_TCP_NODELAY)
    {
        *nlevel = IPPROTO_TCP;
        *nname = TCP_NODELAY;
        return TRUE;
    }
    return FALSE;
}

/* a buffer of the program the bridge may hand to native code: inside its
   memory, and for writes not over what the emulator guards */
static BOOL sock_buffer(struct M68KEmuContext *ctx, ULONG m, ULONG len, BOOL write)
{
    return len == 0 || (m68k_in_mem(ctx, m, len) && (!write || !m68k_guest_write_guarded(ctx, m, len)));
}

/* the program's NUL-terminated string at m -> out (max bytes with the NUL). 0, or EFAULT / ENAMETOOLONG */
static LONG sock_str_in(struct M68KEmuContext *ctx, ULONG m, char *out, ULONG max)
{
    for (ULONG i = 0; i < max; i++)
    {
        if (!m68k_in_mem(ctx, m + i, 1))
            return EFAULT;
        if (!(out[i] = (char)ctx->mem[m + i]))
            return 0;
    }
    return ENAMETOOLONG;
}

/* an IPv4 address: the native 32-bit value whose bytes in memory are network
   order -> the program's ULONG (big-endian value, network order) */
static ULONG sock_in_m68k(ULONG n)
{
    UBYTE b[4];

    memcpy(b, &n, 4);
    return ((ULONG)b[0] << 24) | ((ULONG)b[1] << 16) | ((ULONG)b[2] << 8) | b[3];
}

/* Validate the writable span before calling native code. Keep the checked
   length across a blocking call, since another guest task can change *ml. */
static LONG sock_addr_out_check(struct M68KEmuContext *ctx, ULONG m, ULONG ml, ULONG *len)
{
    *len = 0;
    if (!m)
        return 0;
    if (!sock_buffer(ctx, ml, 4, TRUE))
        return EFAULT;
    *len = m68k_read32(ctx, ml);
    if ((LONG)*len < 0)
        return EINVAL;
    if (*len > 16)
        *len = 16;
    return sock_buffer(ctx, m, *len, TRUE) ? 0 : EFAULT;
}

/* Return a BSD sockaddr_in in the guest layout and report its full size. */
static void sock_addr_out(struct M68KEmuContext *ctx, ULONG m, ULONG ml, ULONG len,
                          const struct sockaddr_in *in, socklen_t native_len)
{
    UBYTE b[16] = { 16, M68K_AF_INET };

    if (!m)
        return;
    if (!native_len)
    {
        m68k_write32(ctx, ml, 0);
        return;
    }
    memcpy(b + 2, &in->sin_port, 2);
    memcpy(b + 4, &in->sin_addr, 4);
    if (len)
        memcpy(ctx->mem + m, b, len);
    m68k_write32(ctx, ml, sizeof(b));
}

/* ---------------------------------------------------------------------- */
/* per task                                                                */

/* the calling task's native SocketBase, opened on its first call; NULL when
   the stack is not running */
static struct Library *sock_base(struct M68KTaskState *ts)
{
    if (!ts->sock_base)
        ts->sock_base = OpenLibrary((CONST_STRPTR)"bsdsocket.library", 4);
    return ts->sock_base;
}

/* Update the task's errno and any registered guest cell. */
static void sock_store_errno(struct M68KEmuContext *ctx, struct M68KTaskState *ts, LONG err)
{
    ULONG p = ts->sock_errno_ptr;

    ts->sock_errno = err;
    if (p && m68k_in_mem(ctx, p, ts->sock_errno_size) && !m68k_guest_write_guarded(ctx, p, ts->sock_errno_size))
    {
        switch (ts->sock_errno_size)
        {
            case 1: ctx->mem[p] = (UBYTE)err; break;
            case 2: m68k_write16(ctx, p, (UWORD)err); break;
            case 4: m68k_write32(ctx, p, (ULONG)err); break;
            case 8: m68k_write32(ctx, p, err < 0 ? 0xFFFFFFFFUL : 0); m68k_write32(ctx, p + 4, (ULONG)err); break;
        }
    }
}

static IPTR sock_fail(struct M68KEmuContext *ctx, struct M68KTaskState *ts, LONG err)
{
    sock_store_errno(ctx, ts, err);
    return (IPTR)(ULONG)-1;
}

/* the native result r of a call made through SocketBase: -1 takes the native errno */
static IPTR sock_result(struct M68KEmuContext *ctx, struct M68KTaskState *ts, struct Library *SocketBase, LONG r)
{
    (void)SocketBase;
    if (r < 0)
        return sock_fail(ctx, ts, Errno());
    return (IPTR)(ULONG)r;
}

BOOL m68k_socket_task_open(struct M68KEmuContext *ctx)
{
    struct M68KTaskState *ts = m68k_ts(ctx);

    if (ts->sock_opens == (ULONG)-1 || !sock_base(ts))
        return FALSE;
    ts->sock_opens++;
    return TRUE;
}

/* the task's netdb block in the program's memory, made on its first use; 0 when there is no room */
static ULONG sock_netdb(struct M68KEmuContext *ctx, struct M68KTaskState *ts)
{
    if (!ts->sock_netdb)
        ts->sock_netdb = M68KEmu_HeapAlloc(ctx, SOCK_NETDB_SIZE, MEMF_CLEAR);
    return ts->sock_netdb;
}

/* Transfer a value through a native TagItem without passing a guest pointer. */
static BOOL sock_native_tag(struct Library *SocketBase, ULONG tag, IPTR *value)
{
    struct TagItem tags[] = {
        { tag, *value },
        { TAG_DONE, 0 }
    };

    (void)SocketBase;
    if (SocketBaseTagList(tags) != 0)
        return FALSE;
    *value = tags[0].ti_Data;
    return TRUE;
}

/* The native tag returns a pointer. Only the guest copy crosses the bridge. */
static ULONG sock_error_text(struct M68KEmuContext *ctx, struct M68KTaskState *ts,
                             ULONG code, ULONG error)
{
    struct Library *SocketBase = sock_base(ts);
    IPTR value = error;
    const char *text;
    ULONG b, dest, len;

    if (!SocketBase || !sock_native_tag(SocketBase, SBTM_GETVAL(code), &value) || !value)
        return 0;
    if (!(b = sock_netdb(ctx, ts)))
        return 0;
    dest = b + (code == SBTC_ERRNOSTRPTR ? SOCK_NETDB_ERRNO : SOCK_NETDB_HERRNO);
    text = (const char *)value;
    len = strnlen(text, SOCK_ERROR_TEXT_MAX - 1);
    memcpy(ctx->mem + dest, text, len);
    ctx->mem[dest + len] = 0;
    m68k_engine_invalidate(ctx);
    return dest;
}

static void sock_store_herrno(struct M68KEmuContext *ctx, struct M68KTaskState *ts,
                              ULONG error)
{
    ULONG p = ts->sock_herrno_ptr;

    if (sock_buffer(ctx, p, 4, TRUE))
        m68k_write32(ctx, p, error);
}

/* Closing the native base releases all descriptors owned by this task. */
void m68k_socket_task_end(struct M68KEmuContext *ctx, struct M68KTaskState *ts)
{
    if (ts->sock_base)
    {
        CloseLibrary(ts->sock_base);
        ts->sock_generation++;
    }
    ts->sock_base = NULL;
    ts->sock_opens = 0;
    ts->sock_errno_ptr = 0;
    ts->sock_errno_size = 0;
    ts->sock_errno = 0;
    ts->sock_herrno_ptr = 0;
    if (ts->sock_netdb)
        M68KEmu_HeapFree(ctx, ts->sock_netdb, SOCK_NETDB_SIZE);
    ts->sock_netdb = 0;
}

void m68k_socket_task_close(struct M68KEmuContext *ctx)
{
    struct M68KTaskState *ts = m68k_ts(ctx);

    if (ts->sock_opens && --ts->sock_opens == 0)
        m68k_socket_task_end(ctx, ts);
}

/* ---------------------------------------------------------------------- */
/* the thunks                                                              */

#define SOCK_PROLOGUE \
    struct M68KTaskState *ts = m68k_ts(ctx); \
    struct Library *SocketBase = sock_base(ts); \
    if (!SocketBase) \
        return sock_fail(ctx, ts, ENETDOWN)

/* -30: socket(D0=domain, D1=type, D2=protocol) */
static IPTR thunk_socket_socket(struct M68KEmuContext *ctx, void *cpu)
{
    SOCK_PROLOGUE;
    if ((LONG)THUNK_D(0) != M68K_AF_INET)
        return sock_fail(ctx, ts, EAFNOSUPPORT);
    return sock_result(ctx, ts, SocketBase, socket(AF_INET, (LONG)THUNK_D(1), (LONG)THUNK_D(2)));
}

/* -54: connect(D0=s, A0=name, D1=namelen) */
static IPTR thunk_socket_connect(struct M68KEmuContext *ctx, void *cpu)
{
    struct sockaddr_in sa;
    LONG s = (LONG)THUNK_D(0), err, r;
    SOCK_PROLOGUE;
    if ((err = sock_addr_in(ctx, THUNK_A(0), THUNK_D(1), &sa)))
        return sock_fail(ctx, ts, err);
    m68k_gil_release(ctx);
    r = connect(s, (struct sockaddr *)&sa, sizeof(sa));
    m68k_gil_obtain(ctx);
    return sock_result(ctx, ts, SocketBase, r);
}

/* -66: send(D0=s, A0=msg, D1=len, D2=flags); -78: recv(D0=s, A0=buf, D1=len, D2=flags) */
static IPTR sock_transfer(struct M68KEmuContext *ctx, void *cpu, BOOL in)
{
    ULONG m = THUNK_A(0), len = THUNK_D(1);
    LONG s = (LONG)THUNK_D(0), flags = (LONG)THUNK_D(2), r;
    SOCK_PROLOGUE;
    if ((LONG)len < 0)
        return sock_fail(ctx, ts, EINVAL);
    if (len > SOCK_IO_MAX)
        len = SOCK_IO_MAX;
    if (!sock_buffer(ctx, m, len, in))
        return sock_fail(ctx, ts, EFAULT);
    /* the buffer is the program's memory, which stays mapped for the whole
       context: another task of the program may change or free the block
       while this one waits, as on the Amiga, but native code never writes
       outside the program's memory */
    m68k_gil_release(ctx);
    if (in)
        r = recv(s, len ? ctx->mem + m : NULL, (LONG)len, flags);
    else
        r = send(s, len ? ctx->mem + m : NULL, (LONG)len, flags);
    m68k_gil_obtain(ctx);
    if (in && r > 0)
        m68k_engine_invalidate(ctx);    /* native code wrote program memory */
    return sock_result(ctx, ts, SocketBase, r);
}

static IPTR thunk_socket_send(struct M68KEmuContext *ctx, void *cpu) { return sock_transfer(ctx, cpu, FALSE); }
static IPTR thunk_socket_recv(struct M68KEmuContext *ctx, void *cpu) { return sock_transfer(ctx, cpu, TRUE); }

/* -90: setsockopt(D0=s, D1=level, D2=optname, A0=optval, D3=optlen): integer options only */
static IPTR thunk_socket_setsockopt(struct M68KEmuContext *ctx, void *cpu)
{
    int nlevel, nname, v;
    ULONG m = THUNK_A(0);
    SOCK_PROLOGUE;
    if (!sock_option((LONG)THUNK_D(1), (LONG)THUNK_D(2), &nlevel, &nname))
        return sock_fail(ctx, ts, ENOPROTOOPT);
    if (THUNK_D(3) != 4 || !m68k_in_mem(ctx, m, 4))
        return sock_fail(ctx, ts, THUNK_D(3) != 4 ? EINVAL : EFAULT);
    v = (int)(LONG)m68k_read32(ctx, m);
    return sock_result(ctx, ts, SocketBase, setsockopt((LONG)THUNK_D(0), nlevel, nname, &v, sizeof(v)));
}

/* -96: getsockopt(D0=s, D1=level, D2=optname, A0=optval, A1=optlen): integer options only */
static IPTR thunk_socket_getsockopt(struct M68KEmuContext *ctx, void *cpu)
{
    int nlevel, nname, v = 0;
    socklen_t nlen = sizeof(v);
    ULONG m = THUNK_A(0), ml = THUNK_A(1);
    LONG r;
    SOCK_PROLOGUE;
    if (!sock_option((LONG)THUNK_D(1), (LONG)THUNK_D(2), &nlevel, &nname))
        return sock_fail(ctx, ts, ENOPROTOOPT);
    if (!m68k_in_mem(ctx, ml, 4) || m68k_guest_write_guarded(ctx, ml, 4))
        return sock_fail(ctx, ts, EFAULT);
    if (m68k_read32(ctx, ml) < 4)
        return sock_fail(ctx, ts, EINVAL);
    if (!m68k_in_mem(ctx, m, 4) || m68k_guest_write_guarded(ctx, m, 4))
        return sock_fail(ctx, ts, EFAULT);
    r = getsockopt((LONG)THUNK_D(0), nlevel, nname, &v, &nlen);
    if (r == 0)
    {
        m68k_write32(ctx, m, (ULONG)(LONG)v);
        m68k_write32(ctx, ml, 4);
    }
    return sock_result(ctx, ts, SocketBase, r);
}

/* -114: IoctlSocket(D0=s, D1=request, A0=argp): FIONBIO and FIONREAD, a LONG at argp */
static IPTR thunk_socket_IoctlSocket(struct M68KEmuContext *ctx, void *cpu)
{
    ULONG m = THUNK_A(0), req = THUNK_D(1);
    union { long l; int i; } v = { 0 };   /* FIONBIO/FIONREAD are _IOW/_IOR of long: 8 bytes on AArch64 */
    LONG r;
    SOCK_PROLOGUE;
    if (req != M68K_FIONBIO && req != M68K_FIONREAD)
        return sock_fail(ctx, ts, EINVAL);
    if (!m68k_in_mem(ctx, m, 4) || (req == M68K_FIONREAD && m68k_guest_write_guarded(ctx, m, 4)))
        return sock_fail(ctx, ts, EFAULT);
    v.i = (int)(LONG)m68k_read32(ctx, m);
    r = IoctlSocket((LONG)THUNK_D(0), req == M68K_FIONBIO ? FIONBIO : FIONREAD, (char *)&v);
    if (r == 0 && req == M68K_FIONREAD)
        m68k_write32(ctx, m, (ULONG)(LONG)v.i);
    return sock_result(ctx, ts, SocketBase, r);
}

/* -120: CloseSocket(D0=s) */
static IPTR thunk_socket_CloseSocket(struct M68KEmuContext *ctx, void *cpu)
{
    SOCK_PROLOGUE;
    return sock_result(ctx, ts, SocketBase, CloseSocket((LONG)THUNK_D(0)));
}

/* -126: WaitSelect(D0=nfds, A0=readfds, A1=writefds, A2=exceptfds, A3=timeout, D1=maskp) */
static IPTR thunk_socket_WaitSelect(struct M68KEmuContext *ctx, void *cpu)
{
    LONG nfds = (LONG)THUNK_D(0), r, err;
    ULONG mr = THUNK_A(0), mw = THUNK_A(1), me = THUNK_A(2), mt = THUNK_A(3), mm = THUNK_D(1);
    fd_set rs, ws, es;
    struct timeval tv;
    ULONG mask = 0, signals = 0, generation;
    unsigned long long remaining = 0;
    fd_set read_in, write_in, except_in;
    BOOL chipset_armed;
    SOCK_PROLOGUE;
    generation = ts->sock_generation;
    if (nfds < 0 || nfds > SOCK_FD_MAX)
        return sock_fail(ctx, ts, EINVAL);
    if ((err = sock_fdset_in(ctx, mr, nfds, &rs)) || (err = sock_fdset_in(ctx, mw, nfds, &ws)) || (err = sock_fdset_in(ctx, me, nfds, &es)))
        return sock_fail(ctx, ts, err);
    if (mt)
    {
        if ((err = sock_timeval_in(ctx, mt, &tv)))
            return sock_fail(ctx, ts, err);
        remaining = (unsigned long long)tv.tv_sec * 1000000 + tv.tv_usec;
    }
    if (mm)
    {
        if (!m68k_in_mem(ctx, mm, 4) || m68k_guest_write_guarded(ctx, mm, 4))
            return sock_fail(ctx, ts, EFAULT);
        signals = m68k_read32(ctx, mm);
    }

    read_in = rs;
    write_in = ws;
    except_in = es;
    for (;;)
    {
        unsigned long long interval = remaining;
        ULONG next, start = 0, freq = 0;
        BOOL sliced = FALSE;

        m68k_window_flags_in(ctx);
        next = m68k_chipset_wait_us(ctx, M68KEmu_GetVBR(cpu), (M68KEmu_GetSR(cpu) >> 8) & 7);
        chipset_armed = next != 0xFFFFFFFFu;
        if (chipset_armed)
        {
            if (next > 2000000)
                next = 2000000;
            if (!mt || next < remaining)
            {
                interval = next;
                sliced = TRUE;
                if (mt)
                    start = m68k_eclock_now(ctx, &freq);
            }
        }
        tv.tv_sec = interval / 1000000;
        tv.tv_usec = interval % 1000000;

        /* Native WaitSelect overwrites its output sets and mask. Retry from
           the original inputs when only the internal timeout expires. */
        rs = read_in;
        ws = write_in;
        es = except_in;
        mask = signals;
        if (sliced)
            m68k_gil_release_wait(ctx);
        else
            m68k_gil_release(ctx);
        r = WaitSelect(nfds > SOCK_FD_NATIVE ? SOCK_FD_NATIVE : nfds,
                       mr ? &rs : NULL, mw ? &ws : NULL, me ? &es : NULL,
                       mt || sliced ? &tv : NULL, mm ? &mask : NULL);
        m68k_gil_obtain(ctx);
        if (r != 0 || mask || !sliced)
            break;

        if (m68k_task_removed(ctx))
            return 0;
        M68KEmu_ServiceWaitIRQs(ctx, cpu);
        if (ctx->faulted || m68k_task_removed(ctx))
            return 0;
        if (ts->sock_generation != generation)
            return sock_fail(ctx, ts, EBADF);
        if (mt)
        {
            unsigned long long elapsed = interval;

            if (freq)
            {
                ULONG ticks = m68k_eclock_now(ctx, NULL) - start;
                unsigned long long measured = (unsigned long long)ticks * 1000000 / freq;

                if (measured > elapsed)
                    elapsed = measured;
            }
            remaining = elapsed < remaining ? remaining - elapsed : 0;
        }
    }
    if (r >= 0)
    {
        sock_fdset_out(ctx, mr, nfds, &rs);
        sock_fdset_out(ctx, mw, nfds, &ws);
        sock_fdset_out(ctx, me, nfds, &es);
    }
    if (mm)
        m68k_write32(ctx, mm, mask);
    if (r < 0)
        return sock_result(ctx, ts, SocketBase, r);
    if (chipset_armed)
        M68KEmu_ServiceWaitIRQs(ctx, cpu);
    return (IPTR)(ULONG)r;
}

/* -36: bind(D0=s, A0=name, D1=namelen) */
static IPTR thunk_socket_bind(struct M68KEmuContext *ctx, void *cpu)
{
    struct sockaddr_in sa;
    LONG err;
    SOCK_PROLOGUE;
    if ((err = sock_addr_in(ctx, THUNK_A(0), THUNK_D(1), &sa)))
        return sock_fail(ctx, ts, err);
    return sock_result(ctx, ts, SocketBase, bind((LONG)THUNK_D(0), (struct sockaddr *)&sa, sizeof(sa)));
}

/* -42: listen(D0=s, D1=backlog) */
static IPTR thunk_socket_listen(struct M68KEmuContext *ctx, void *cpu)
{
    SOCK_PROLOGUE;
    return sock_result(ctx, ts, SocketBase, listen((LONG)THUNK_D(0), (LONG)THUNK_D(1)));
}

/* -48: accept(D0=s, A0=addr, A1=addrlen): the new descriptor is the task's native one */
static IPTR thunk_socket_accept(struct M68KEmuContext *ctx, void *cpu)
{
    struct sockaddr_in sa;
    socklen_t nl = sizeof(sa);
    ULONG m = THUNK_A(0), ml = THUNK_A(1), len;
    LONG s = (LONG)THUNK_D(0), err, r;
    SOCK_PROLOGUE;
    if ((err = sock_addr_out_check(ctx, m, ml, &len)))
        return sock_fail(ctx, ts, err);
    memset(&sa, 0, sizeof(sa));
    m68k_gil_release(ctx);
    r = accept(s, m ? (struct sockaddr *)&sa : NULL, m ? &nl : NULL);
    m68k_gil_obtain(ctx);
    if (r >= 0 && m)
    {
        sock_addr_out(ctx, m, ml, len, &sa, nl);
        m68k_engine_invalidate(ctx);
    }
    return sock_result(ctx, ts, SocketBase, r);
}

/* -60: sendto(D0=s, A0=msg, D1=len, D2=flags, A1=to, D3=tolen); no address: send */
static IPTR thunk_socket_sendto(struct M68KEmuContext *ctx, void *cpu)
{
    struct sockaddr_in sa;
    ULONG m = THUNK_A(0), len = THUNK_D(1), mt = THUNK_A(1);
    LONG s = (LONG)THUNK_D(0), flags = (LONG)THUNK_D(2), err, r;
    SOCK_PROLOGUE;
    if ((LONG)len < 0)
        return sock_fail(ctx, ts, EINVAL);
    if (len > SOCK_IO_MAX)
        len = SOCK_IO_MAX;
    if (!sock_buffer(ctx, m, len, FALSE))
        return sock_fail(ctx, ts, EFAULT);
    if (mt && (err = sock_addr_in(ctx, mt, THUNK_D(3), &sa)))
        return sock_fail(ctx, ts, err);
    m68k_gil_release(ctx);
    r = sendto(s, len ? ctx->mem + m : NULL, (LONG)len, flags,
               mt ? (struct sockaddr *)&sa : NULL, mt ? sizeof(sa) : 0);
    m68k_gil_obtain(ctx);
    return sock_result(ctx, ts, SocketBase, r);
}

/* -72: recvfrom(D0=s, A0=buf, D1=len, D2=flags, A1=from, A2=fromlen) */
static IPTR thunk_socket_recvfrom(struct M68KEmuContext *ctx, void *cpu)
{
    struct sockaddr_in sa;
    socklen_t nl = sizeof(sa);
    ULONG m = THUNK_A(0), len = THUNK_D(1), mf = THUNK_A(1), ml = THUNK_A(2), alen;
    LONG s = (LONG)THUNK_D(0), flags = (LONG)THUNK_D(2), err, r;
    SOCK_PROLOGUE;
    if ((LONG)len < 0)
        return sock_fail(ctx, ts, EINVAL);
    if (len > SOCK_IO_MAX)
        len = SOCK_IO_MAX;
    if (!sock_buffer(ctx, m, len, TRUE))
        return sock_fail(ctx, ts, EFAULT);
    if ((err = sock_addr_out_check(ctx, mf, ml, &alen)))
        return sock_fail(ctx, ts, err);
    memset(&sa, 0, sizeof(sa));
    m68k_gil_release(ctx);
    r = recvfrom(s, len ? ctx->mem + m : NULL, (LONG)len, flags,
                 mf ? (struct sockaddr *)&sa : NULL, mf ? &nl : NULL);
    m68k_gil_obtain(ctx);
    if (r >= 0)
    {
        sock_addr_out(ctx, mf, ml, alen, &sa, nl);
        if (r > 0 || mf)
            m68k_engine_invalidate(ctx);
    }
    return sock_result(ctx, ts, SocketBase, r);
}

/* -84: shutdown(D0=s, D1=how) */
static IPTR thunk_socket_shutdown(struct M68KEmuContext *ctx, void *cpu)
{
    SOCK_PROLOGUE;
    return sock_result(ctx, ts, SocketBase, shutdown((LONG)THUNK_D(0), (LONG)THUNK_D(1)));
}

/* -102: getsockname(D0=s, A0=name, A1=namelen); -108: getpeername */
static IPTR sock_name(struct M68KEmuContext *ctx, void *cpu, BOOL peer)
{
    struct sockaddr_in sa;
    socklen_t nl = sizeof(sa);
    ULONG m = THUNK_A(0), ml = THUNK_A(1), len;
    LONG err, r;
    SOCK_PROLOGUE;
    if (!ml || !m)
        return sock_fail(ctx, ts, EFAULT);
    if ((err = sock_addr_out_check(ctx, m, ml, &len)))
        return sock_fail(ctx, ts, err);
    memset(&sa, 0, sizeof(sa));
    r = peer ? getpeername((LONG)THUNK_D(0), (struct sockaddr *)&sa, &nl)
             : getsockname((LONG)THUNK_D(0), (struct sockaddr *)&sa, &nl);
    if (r == 0)
    {
        sock_addr_out(ctx, m, ml, len, &sa, nl);
        m68k_engine_invalidate(ctx);
    }
    return sock_result(ctx, ts, SocketBase, r);
}

static IPTR thunk_socket_getsockname(struct M68KEmuContext *ctx, void *cpu) { return sock_name(ctx, cpu, FALSE); }
static IPTR thunk_socket_getpeername(struct M68KEmuContext *ctx, void *cpu) { return sock_name(ctx, cpu, TRUE); }

/* -162: Errno() */
static IPTR thunk_socket_Errno(struct M68KEmuContext *ctx, void *cpu)
{
    (void)cpu;
    return (IPTR)(ULONG)m68k_ts(ctx)->sock_errno;
}

static LONG sock_set_errno_ptr(struct M68KEmuContext *ctx, struct M68KTaskState *ts,
                               ULONG p, ULONG size)
{
    if (!p || (size != 1 && size != 2 && size != 4 && size != 8))
        return EINVAL;
    if (!m68k_in_mem(ctx, p, size) || m68k_guest_write_guarded(ctx, p, size))
        return EFAULT;
    ts->sock_errno_ptr = p;
    ts->sock_errno_size = (UBYTE)size;
    return 0;
}

/* -168: SetErrnoPtr(A0=errno_p, D0=size) */
static IPTR thunk_socket_SetErrnoPtr(struct M68KEmuContext *ctx, void *cpu)
{
    struct M68KTaskState *ts = m68k_ts(ctx);
    LONG err = sock_set_errno_ptr(ctx, ts, THUNK_A(0), THUNK_D(0));

    return err ? sock_fail(ctx, ts, err) : 0;
}

/* -132: SetSocketSignals(D0=intrmask, D1=iomask, D2=urgmask): the task's own signals */
static IPTR thunk_socket_SetSocketSignals(struct M68KEmuContext *ctx, void *cpu)
{
    struct Library *SocketBase = sock_base(m68k_ts(ctx));

    if (SocketBase)
        SetSocketSignals(THUNK_D(0), THUNK_D(1), THUNK_D(2));
    return 0;
}

/* -138: getdtablesize(): no more than a native fd_set holds, as WaitSelect can wait on no more */
static IPTR thunk_socket_getdtablesize(struct M68KEmuContext *ctx, void *cpu)
{
    LONG n;
    SOCK_PROLOGUE;
    (void)cpu;
    n = getdtablesize();
    return (IPTR)(ULONG)(n > SOCK_FD_NATIVE ? SOCK_FD_NATIVE : n);
}

/* -144: ObtainSocket(D0=id, D1=domain, D2=type, D3=protocol): a socket another
   task of the program (or another program) released, as a descriptor of this
   task's SocketBase */
static IPTR thunk_socket_ObtainSocket(struct M68KEmuContext *ctx, void *cpu)
{
    SOCK_PROLOGUE;
    if ((LONG)THUNK_D(1) != M68K_AF_INET)
        return sock_fail(ctx, ts, EAFNOSUPPORT);
    return sock_result(ctx, ts, SocketBase, ObtainSocket((LONG)THUNK_D(0), AF_INET, (LONG)THUNK_D(2), (LONG)THUNK_D(3)));
}

/* -150: ReleaseSocket(D0=sd, D1=id); -156: ReleaseCopyOfSocket(D0=sd, D1=id): the id, or -1 */
static IPTR thunk_socket_ReleaseSocket(struct M68KEmuContext *ctx, void *cpu)
{
    SOCK_PROLOGUE;
    return sock_result(ctx, ts, SocketBase, ReleaseSocket((LONG)THUNK_D(0), (LONG)THUNK_D(1)));
}

static IPTR thunk_socket_ReleaseCopyOfSocket(struct M68KEmuContext *ctx, void *cpu)
{
    SOCK_PROLOGUE;
    return sock_result(ctx, ts, SocketBase, ReleaseCopyOfSocket((LONG)THUNK_D(0), (LONG)THUNK_D(1)));
}

/* -174: Inet_NtoA(D0=in): dotted text in the task's netdb block; 0 when there is no room */
static IPTR thunk_socket_Inet_NtoA(struct M68KEmuContext *ctx, void *cpu)
{
    struct M68KTaskState *ts = m68k_ts(ctx);
    ULONG in = THUNK_D(0), b = sock_netdb(ctx, ts), o;

    if (!b)
        return 0;
    o = b + SOCK_NETDB_NTOA;
    for (int i = 3; i >= 0; i--)
    {
        UBYTE v = (UBYTE)(in >> (i * 8));

        if (v >= 100)
            ctx->mem[o++] = '0' + v / 100;
        if (v >= 10)
            ctx->mem[o++] = '0' + (v / 10) % 10;
        ctx->mem[o++] = '0' + v % 10;
        ctx->mem[o++] = i ? '.' : 0;
    }
    m68k_engine_invalidate(ctx);
    return b + SOCK_NETDB_NTOA;
}

/* -180: inet_addr(A0=cp): the address as the program's ULONG, INADDR_NONE when not one */
static IPTR thunk_socket_inet_addr(struct M68KEmuContext *ctx, void *cpu)
{
    char name[SOCK_NAME_MAX];
    struct M68KTaskState *ts = m68k_ts(ctx);
    struct Library *SocketBase = sock_base(ts);

    (void)SocketBase;
    if (!SocketBase || sock_str_in(ctx, THUNK_A(0), name, sizeof(name)))
        return 0xFFFFFFFFUL;
    return sock_in_m68k(inet_addr(name));
}

/* -186: Inet_LnaOf(D0=in): the local part of a classful address, on the program's values */
static IPTR thunk_socket_Inet_LnaOf(struct M68KEmuContext *ctx, void *cpu)
{
    ULONG in = THUNK_D(0);

    (void)ctx;
    if (!(in & 0x80000000UL))
        return in & 0x00FFFFFFUL;
    if ((in & 0xC0000000UL) == 0x80000000UL)
        return in & 0x0000FFFFUL;
    return in & 0x000000FFUL;
}

/* a native string -> the program's memory at *o, below end: its address, or 0 when it does not fit */
static ULONG sock_put_str(struct M68KEmuContext *ctx, ULONG *o, ULONG end, const char *str)
{
    ULONG a = *o, len;

    if (a >= end)
        return 0;
    len = strnlen(str, end - a);
    if (len == end - a)
        return 0;
    memcpy(ctx->mem + a, str, len + 1);
    *o = a + len + 1;
    return a;
}

/* a native NULL-terminated string array -> a ULONG array then the strings, at *o below end;
   entries that do not fit are left out, the array always ends with 0 */
static ULONG sock_put_strv(struct M68KEmuContext *ctx, ULONG *o, ULONG end, char **v)
{
    ULONG n = 0, k = 0, a;

    while (v && n < 16 && v[n])
        n++;
    a = (*o + 3) & ~3UL;
    if (a + 4 * (n + 1) > end)
        return 0;
    *o = a + 4 * (n + 1);
    for (ULONG i = 0; i < n; i++)
    {
        ULONG s = sock_put_str(ctx, o, end, v[i]);

        if (s)
            m68k_write32(ctx, a + 4 * k++, s);
    }
    m68k_write32(ctx, a + 4 * k, 0);
    return a;
}

/* Copy an IPv4 hostent or report the resolver's h_errno to the guest. */
static ULONG sock_hostent(struct M68KEmuContext *ctx, struct M68KTaskState *ts,
                          struct Library *SocketBase, const struct hostent *he, const char *name)
{
    ULONG b, h, o, end, al;
    int n = 0;
    if (!he || he->h_addrtype != AF_INET || he->h_length != 4)
    {
        IPTR error = 0;

        if (ts->sock_herrno_ptr && sock_native_tag(SocketBase, SBTM_GETVAL(SBTC_HERRNO), &error))
            sock_store_herrno(ctx, ts, error);
        return 0;
    }
    if (!(b = sock_netdb(ctx, ts)))
        return 0;
    h = b + SOCK_NETDB_HOST;
    end = b + SOCK_NETDB_SERV;
    memset(ctx->mem + h, 0, SOCK_NETDB_SERV - SOCK_NETDB_HOST);
    o = h + 20;                                   /* h_name, h_aliases, h_addrtype, h_length, h_addr_list */
    while (he->h_addr_list && n < 8 && he->h_addr_list[n])
        n++;
    al = o;                                       /* addresses first: they are what the program needs */
    o += 4 * (n + 1);
    for (int i = 0; i < n; i++)
    {
        memcpy(ctx->mem + o, he->h_addr_list[i], 4);
        m68k_write32(ctx, al + 4 * i, o);
        o += 4;
    }
    m68k_write32(ctx, h + 16, al);
    m68k_write32(ctx, h + 0, sock_put_str(ctx, &o, end, he->h_name ? he->h_name : name));
    m68k_write32(ctx, h + 4, sock_put_strv(ctx, &o, end, he->h_aliases));
    m68k_write32(ctx, h + 8, M68K_AF_INET);
    m68k_write32(ctx, h + 12, 4);
    m68k_engine_invalidate(ctx);
    return h;
}

/* -210: gethostbyname(A0=name) */
static IPTR thunk_socket_gethostbyname(struct M68KEmuContext *ctx, void *cpu)
{
    char name[SOCK_NAME_MAX];
    struct hostent *he;
    struct M68KTaskState *ts = m68k_ts(ctx);
    struct Library *SocketBase = sock_base(ts);

    if (!SocketBase || sock_str_in(ctx, THUNK_A(0), name, sizeof(name)))
        return 0;
    m68k_gil_release(ctx);
    he = gethostbyname(name);
    m68k_gil_obtain(ctx);
    return sock_hostent(ctx, ts, SocketBase, he, name);
}

/* -216: gethostbyaddr(A0=addr, D0=len, D1=type) */
static IPTR thunk_socket_gethostbyaddr(struct M68KEmuContext *ctx, void *cpu)
{
    struct in_addr addr;
    struct hostent *he;
    ULONG input = THUNK_A(0);
    struct M68KTaskState *ts = m68k_ts(ctx);
    struct Library *SocketBase = sock_base(ts);

    if (!SocketBase || THUNK_D(1) != M68K_AF_INET || THUNK_D(0) != sizeof(addr) ||
        !m68k_in_mem(ctx, input, sizeof(addr)))
        return 0;
    memcpy(&addr, ctx->mem + input, sizeof(addr));
    m68k_gil_release(ctx);
    he = gethostbyaddr(&addr, sizeof(addr), AF_INET);
    m68k_gil_obtain(ctx);
    return sock_hostent(ctx, ts, SocketBase, he, "");
}

static ULONG sock_servent(struct M68KEmuContext *ctx, struct M68KTaskState *ts,
                          const struct servent *se, const char *name)
{
    ULONG b, h, o, end;
    UWORD port;
    UBYTE pb[2];

    if (!se || !(b = sock_netdb(ctx, ts)))
        return 0;
    h = b + SOCK_NETDB_SERV;
    end = b + SOCK_NETDB_NTOA;
    memset(ctx->mem + h, 0, SOCK_NETDB_NTOA - SOCK_NETDB_SERV);
    o = h + 16;                                   /* s_name, s_aliases, s_port, s_proto */
    port = (UWORD)se->s_port;                     /* network order in memory, as native int */
    memcpy(pb, &port, 2);
    m68k_write32(ctx, h + 0, sock_put_str(ctx, &o, end, se->s_name ? se->s_name : name));
    m68k_write32(ctx, h + 8, ((ULONG)pb[0] << 8) | pb[1]);
    m68k_write32(ctx, h + 12, se->s_proto ? sock_put_str(ctx, &o, end, se->s_proto) : 0);
    m68k_write32(ctx, h + 4, sock_put_strv(ctx, &o, end, se->s_aliases));
    m68k_engine_invalidate(ctx);
    return h;
}

/* -234: getservbyname(A0=name, A1=proto) */
static IPTR thunk_socket_getservbyname(struct M68KEmuContext *ctx, void *cpu)
{
    char name[SOCK_NAME_MAX], proto[32];
    ULONG mp = THUNK_A(1);
    struct M68KTaskState *ts = m68k_ts(ctx);
    struct Library *SocketBase = sock_base(ts);

    (void)SocketBase;
    if (!SocketBase || sock_str_in(ctx, THUNK_A(0), name, sizeof(name)) ||
        (mp && sock_str_in(ctx, mp, proto, sizeof(proto))))
        return 0;
    return sock_servent(ctx, ts, getservbyname(name, mp ? proto : NULL), name);
}

/* -240: getservbyport(D0=port, A0=proto) */
static IPTR thunk_socket_getservbyport(struct M68KEmuContext *ctx, void *cpu)
{
    char proto[32];
    ULONG p = THUNK_D(0), mp = THUNK_A(0);
    UBYTE pb[2] = { (UBYTE)(p >> 8), (UBYTE)p };
    UWORD port;
    struct M68KTaskState *ts = m68k_ts(ctx);
    struct Library *SocketBase = sock_base(ts);

    (void)SocketBase;
    if (!SocketBase || p > 0xffff || (mp && sock_str_in(ctx, mp, proto, sizeof(proto))))
        return 0;
    memcpy(&port, pb, sizeof(port));
    return sock_servent(ctx, ts, getservbyport(port, mp ? proto : NULL), "");
}

static ULONG sock_protoent(struct M68KEmuContext *ctx, struct M68KTaskState *ts,
                           const struct protoent *pe)
{
    ULONG b, h, o, end, name, aliases;

    if (!pe || !pe->p_name || !(b = sock_netdb(ctx, ts)))
        return 0;
    h = b + SOCK_NETDB_PROTO;
    end = b + SOCK_NETDB_SIZE;
    o = h + 16;   /* p_name, p_aliases, p_proto, empty alias list */
    name = sock_put_str(ctx, &o, end, pe->p_name);
    if (!name)
        return 0;
    aliases = sock_put_strv(ctx, &o, end, pe->p_aliases);
    m68k_write32(ctx, h, name);
    m68k_write32(ctx, h + 4, aliases ? aliases : h + 12);
    m68k_write32(ctx, h + 8, (ULONG)pe->p_proto);
    m68k_write32(ctx, h + 12, 0);
    m68k_engine_invalidate(ctx);
    return h;
}

/* -246: getprotobyname(A0=name) */
static IPTR thunk_socket_getprotobyname(struct M68KEmuContext *ctx, void *cpu)
{
    char name[SOCK_NAME_MAX];
    struct M68KTaskState *ts = m68k_ts(ctx);
    struct Library *SocketBase = sock_base(ts);

    (void)SocketBase;
    if (!SocketBase || sock_str_in(ctx, THUNK_A(0), name, sizeof(name)))
        return 0;
    return sock_protoent(ctx, ts, getprotobyname(name));
}

/* -252: getprotobynumber(D0=proto) */
static IPTR thunk_socket_getprotobynumber(struct M68KEmuContext *ctx, void *cpu)
{
    struct M68KTaskState *ts = m68k_ts(ctx);
    struct Library *SocketBase = sock_base(ts);

    (void)SocketBase;
    if (!SocketBase)
        return 0;
    return sock_protoent(ctx, ts, getprotobynumber((LONG)THUNK_D(0)));
}

/* -264: Dup2Socket(D0=fd1, D1=fd2), including -1 in either register */
static IPTR thunk_socket_Dup2Socket(struct M68KEmuContext *ctx, void *cpu)
{
    SOCK_PROLOGUE;
    return sock_result(ctx, ts, SocketBase, Dup2Socket((LONG)THUNK_D(0), (LONG)THUNK_D(1)));
}

/* -270: sendmsg; -276: recvmsg. The guest msghdr is not marshalled. */
static IPTR thunk_socket_msg_unsupported(struct M68KEmuContext *ctx, void *cpu)
{
    (void)cpu;
    return sock_fail(ctx, m68k_ts(ctx), EOPNOTSUPP);
}

/* -300: GetSocketEvents(A0=eventsp) */
static IPTR thunk_socket_GetSocketEvents(struct M68KEmuContext *ctx, void *cpu)
{
    ULONG cell = THUNK_A(0), events;
    LONG fd;
    SOCK_PROLOGUE;
    if (!sock_buffer(ctx, cell, 4, TRUE) || !m68k_write_allowed(ctx, cell))
        return sock_fail(ctx, ts, EFAULT);
    events = m68k_read32(ctx, cell);
    fd = GetSocketEvents(&events);
    m68k_write32(ctx, cell, events);
    /* Native -1 means no descriptor was reported and does not set errno. */
    return (IPTR)(ULONG)fd;
}

/* -282: gethostname(A0=name, D0=namelen) */
static IPTR thunk_socket_gethostname(struct M68KEmuContext *ctx, void *cpu)
{
    char name[SOCK_NAME_MAX];
    ULONG m = THUNK_A(0), len = THUNK_D(0), n;
    LONG r;
    SOCK_PROLOGUE;
    if ((LONG)len <= 0)
        return sock_fail(ctx, ts, EINVAL);
    if (!sock_buffer(ctx, m, len, TRUE))
        return sock_fail(ctx, ts, EFAULT);
    memset(name, 0, sizeof(name));
    if ((r = gethostname(name, sizeof(name) - 1)) != 0)
        return sock_result(ctx, ts, SocketBase, r);
    n = strnlen(name, sizeof(name) - 1) + 1;
    if (n > len)
        n = len;
    memcpy(ctx->mem + m, name, n);
    ctx->mem[m + n - 1] = 0;
    m68k_engine_invalidate(ctx);
    return 0;
}

/* -294: SocketBaseTagList(A0=tagList). TagItems and REF cells are 32-bit
   big-endian guest values. Limit the walk even if TAG_MORE forms a cycle. */
static IPTR thunk_socket_SocketBaseTagList(struct M68KEmuContext *ctx, void *cpu)
{
    struct M68KTaskState *ts = m68k_ts(ctx);
    ULONG p = THUNK_A(0), index = 1;

    while (p && index <= ctx->mem_size / 8 + 1)
    {
        ULONG tag, data;

        if (!m68k_in_mem(ctx, p, 4))
            return index;
        tag = m68k_read32(ctx, p);
        if (tag == TAG_DONE)
            return 0;
        if (!m68k_in_mem(ctx, p, 8))
            return index;
        data = m68k_read32(ctx, p + 4);
        p += 8;
        if (tag == TAG_MORE)
            p = data;
        else if (tag == TAG_SKIP)
        {
            if (data > (ctx->mem_size - p) / 8)
                return index;
            p += data * 8;
            index += data;
        }
        else if (tag != TAG_IGNORE)
        {
            if (!(tag & TAG_USER))
                return index;
            BOOL set = (tag & SBTF_SET) != 0;
            ULONG code = SBTM_CODE(tag);
            ULONG cell = (tag & SBTF_REF) ? data : p - 4;
            IPTR value = 0;

            if (!sock_buffer(ctx, cell, 4, !set))
                return index;
            if (set)
                value = m68k_read32(ctx, cell);
            switch (code)
            {
                case SBTC_ERRNO:
                    if (set)
                        sock_store_errno(ctx, ts, (LONG)value);
                    else
                        m68k_write32(ctx, cell, (ULONG)ts->sock_errno);
                    break;
                case SBTC_ERRNOSTRPTR:
                case SBTC_HERRNOSTRPTR:
                {
                    ULONG text;

                    if (set || !m68k_write_allowed(ctx, cell))
                        return index;
                    text = sock_error_text(ctx, ts, code, m68k_read32(ctx, cell));
                    /* Callers such as net.lib's strerror ignore the tag status. */
                    m68k_write32(ctx, cell, text);
                    if (!text)
                        return index;
                    break;
                }
                case SBTC_ERRNOBYTEPTR:
                case SBTC_ERRNOWORDPTR:
                case SBTC_ERRNOLONGPTR:
                {
                    ULONG size = code == SBTC_ERRNOBYTEPTR ? 1 : code == SBTC_ERRNOWORDPTR ? 2 : 4;

                    if (!set)
                        m68k_write32(ctx, cell, ts->sock_errno_size == size ? ts->sock_errno_ptr : 0);
                    else if (!value)
                    {
                        ts->sock_errno_ptr = 0;
                        ts->sock_errno_size = 0;
                    }
                    else if (sock_set_errno_ptr(ctx, ts, value, size))
                        return index;
                    break;
                }
                case SBTC_HERRNOLONGPTR:
                    if (!set)
                        m68k_write32(ctx, cell, ts->sock_herrno_ptr);
                    else if (value && !sock_buffer(ctx, value, 4, TRUE))
                        return index;
                    else
                        ts->sock_herrno_ptr = value;
                    break;
                case SBTC_BREAKMASK:
                case SBTC_SIGIOMASK:
                case SBTC_SIGURGMASK:
                case SBTC_SIGEVENTMASK:
                case SBTC_HERRNO:
                case SBTC_DTABLESIZE:
                {
                    struct Library *SocketBase = sock_base(ts);

                    if (code == SBTC_DTABLESIZE && set && value > SOCK_FD_NATIVE)
                        value = (LONG)value < 0 ? 0 : SOCK_FD_NATIVE;
                    if (!SocketBase || !sock_native_tag(SocketBase, tag & ~SBTF_REF, &value))
                        return index;
                    if (!set)
                    {
                        if (code == SBTC_DTABLESIZE && value > SOCK_FD_NATIVE)
                            value = SOCK_FD_NATIVE;
                        m68k_write32(ctx, cell, value);
                    }
                    else if (code == SBTC_HERRNO)
                        sock_store_herrno(ctx, ts, value);
                    break;
                }
                case SBTC_LOGTAGPTR:
                    if (!set)
                        return index;
                    /* Keep accepting the startup tag without passing a guest pointer. */
                    break;
                default:
                    return index;
            }
        }
        index++;
    }
    return p ? index : 0;
}

/* ---------------------------------------------------------------------- */
/* the library                                                             */

static const struct M68KThunkEntry m68kemu_socket_thunks[] = {
    { 30,  thunk_socket_socket },
    { 36,  thunk_socket_bind },
    { 42,  thunk_socket_listen },
    { 48,  thunk_socket_accept },
    { 54,  thunk_socket_connect },
    { 60,  thunk_socket_sendto },
    { 66,  thunk_socket_send },
    { 72,  thunk_socket_recvfrom },
    { 78,  thunk_socket_recv },
    { 84,  thunk_socket_shutdown },
    { 90,  thunk_socket_setsockopt },
    { 96,  thunk_socket_getsockopt },
    { 102, thunk_socket_getsockname },
    { 108, thunk_socket_getpeername },
    { 114, thunk_socket_IoctlSocket },
    { 120, thunk_socket_CloseSocket },
    { 126, thunk_socket_WaitSelect },
    { 132, thunk_socket_SetSocketSignals },
    { 138, thunk_socket_getdtablesize },
    { 144, thunk_socket_ObtainSocket },
    { 150, thunk_socket_ReleaseSocket },
    { 156, thunk_socket_ReleaseCopyOfSocket },
    { 162, thunk_socket_Errno },
    { 168, thunk_socket_SetErrnoPtr },
    { 174, thunk_socket_Inet_NtoA },
    { 180, thunk_socket_inet_addr },
    { 186, thunk_socket_Inet_LnaOf },
    { 210, thunk_socket_gethostbyname },
    { 216, thunk_socket_gethostbyaddr },
    { 234, thunk_socket_getservbyname },
    { 240, thunk_socket_getservbyport },
    { 246, thunk_socket_getprotobyname },
    { 252, thunk_socket_getprotobynumber },
    { 264, thunk_socket_Dup2Socket },
    { 270, thunk_socket_msg_unsupported },
    { 276, thunk_socket_msg_unsupported },
    { 282, thunk_socket_gethostname },
    { 294, thunk_socket_SocketBaseTagList },
    { 300, thunk_socket_GetSocketEvents },
};

/* OpenLibrary("bsdsocket.library") from 68k code: a base only while a native
   stack is there; its version and revision are the native library's */
ULONG m68k_socket_open(struct M68KEmuContext *ctx, const char *name)
{
    struct Library *native = OpenLibrary((CONST_STRPTR)"bsdsocket.library", 4);

    if (!native)
        return 0;
    CloseLibrary(native);
    return M68KEmu_SetupLibBase(ctx, ctx->num_libs, name, SOCK_VECTORS, m68kemu_socket_thunks,
                                sizeof(m68kemu_socket_thunks) / sizeof(m68kemu_socket_thunks[0]), NULL, 0);
}
