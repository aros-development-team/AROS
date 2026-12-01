/*
    Copyright (C) 2026, The AROS Development Team. All rights reserved.

    bsdsocket.library for 68k programs: the TCP subset.

    The program gets one 68k library base; each of its tasks gets its own
    native SocketBase, opened the first time that task calls the library and
    closed when the task leaves the program, as a native program opens one
    per task. Descriptors are the native ones of that SocketBase.

    Every structure the program passes is read from its memory in the 68k
    layout and converted: struct sockaddr_in (sin_len may be 0, as old
    headers leave it), fd_set as big-endian 32-bit words, struct timeval
    as two big-endian ULONGs, option and ioctl values as big-endian LONGs.
    Buffers are bounded by the program's memory and passed to native code
    in place. Calls that can block (connect, send, recv, WaitSelect) let go
    of the program lock while they wait.

    Provided: socket, connect, send, recv, setsockopt, getsockopt,
    IoctlSocket (FIONBIO, FIONREAD), CloseSocket, WaitSelect, Errno and
    SetErrnoPtr. The jump table reaches -300, so a vector this file does not
    provide ends in the emulator's unimplemented-call path, not past the
    table.
*/

#include <exec/types.h>
#include <proto/exec.h>
#define __BSDSOCKET_NOLIBBASE__   /* each thunk has its own SocketBase, the task's */
#include <sys/socket.h>           /* the socket types before the bsdsocket prototypes name them */
#include <sys/ioctl.h>
#include <sys/errno.h>
#include <sys/time.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <proto/bsdsocket.h>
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
#define M68K_IPPROTO_TCP    6
#define M68K_TCP_NODELAY    1
#define M68K_FIONBIO        0x8004667eUL
#define M68K_FIONREAD       0x4004667fUL

#define SOCK_IO_MAX         (1024 * 1024)   /* bytes one send or recv moves */
#define SOCK_FD_MAX         1024            /* highest nfds WaitSelect takes */
#define SOCK_FD_NATIVE      FD_SETSIZE      /* descriptors a native fd_set holds (64 on AROS) */
#define SOCK_VECTORS        (300 / 6 + 4)   /* the jump table reaches -300 */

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
    if (us >= 1000000)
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

/* a native sockaddr length cell the program passes (A-register LONG): checked
   before any native call, as accept would otherwise leave a socket behind.
   0, or EFAULT / EINVAL */
static LONG sock_addr_out_check(struct M68KEmuContext *ctx, ULONG m, ULONG ml)
{
    ULONG len;

    if (!ml || !m)
        return 0;     /* no address or no length: the address is not wanted */
    if (!m68k_in_mem(ctx, ml, 4) || m68k_guest_write_guarded(ctx, ml, 4))
        return EFAULT;
    len = m68k_read32(ctx, ml);
    if ((LONG)len < 0)
        return EINVAL;
    if (len > 16)
        len = 16;
    if (!sock_buffer(ctx, m, len, TRUE))
        return EFAULT;
    return 0;
}

/* *in -> the program's struct sockaddr_in at m, cut to its *ml; *ml becomes
   the whole length, as BSD does (checked by sock_addr_out_check) */
static void sock_addr_out(struct M68KEmuContext *ctx, ULONG m, ULONG ml, const struct sockaddr_in *in)
{
    UBYTE b[16];
    ULONG len;

    if (!ml || !m)
        return;
    len = m68k_read32(ctx, ml);
    memset(b, 0, sizeof(b));
    b[0] = 16;
    b[1] = M68K_AF_INET;
    memcpy(b + 2, &in->sin_port, 2);
    memcpy(b + 4, &in->sin_addr, 4);
    if (len > 16)
        len = 16;
    if (len)
        memcpy(ctx->mem + m, b, len);
    m68k_write32(ctx, ml, 16);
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

/* a failed call: errno for Errno() and the program's errno cell, -1 */
static IPTR sock_fail(struct M68KEmuContext *ctx, struct M68KTaskState *ts, LONG err)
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

/* the task is leaving the program: its native SocketBase goes, with every
   socket still open on it (called from m68k_ts_drop in that task) */
void m68k_socket_task_end(struct M68KEmuContext *ctx, struct M68KTaskState *ts)
{
    (void)ctx;
    if (ts->sock_base)
        CloseLibrary(ts->sock_base);
    ts->sock_base = NULL;
    ts->sock_errno_ptr = 0;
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
    ULONG mask = 0;
    SOCK_PROLOGUE;
    if (nfds < 0 || nfds > SOCK_FD_MAX)
        return sock_fail(ctx, ts, EINVAL);
    if ((err = sock_fdset_in(ctx, mr, nfds, &rs)) || (err = sock_fdset_in(ctx, mw, nfds, &ws)) || (err = sock_fdset_in(ctx, me, nfds, &es)))
        return sock_fail(ctx, ts, err);
    if (mt && (err = sock_timeval_in(ctx, mt, &tv)))
        return sock_fail(ctx, ts, err);
    if (mm)
    {
        if (!m68k_in_mem(ctx, mm, 4) || m68k_guest_write_guarded(ctx, mm, 4))
            return sock_fail(ctx, ts, EFAULT);
        mask = m68k_read32(ctx, mm);
    }
    m68k_gil_release(ctx);
    r = WaitSelect(nfds > SOCK_FD_NATIVE ? SOCK_FD_NATIVE : nfds, mr ? &rs : NULL, mw ? &ws : NULL, me ? &es : NULL, mt ? &tv : NULL, mm ? &mask : NULL);
    m68k_gil_obtain(ctx);
    if (r >= 0)
    {
        sock_fdset_out(ctx, mr, nfds, &rs);
        sock_fdset_out(ctx, mw, nfds, &ws);
        sock_fdset_out(ctx, me, nfds, &es);
    }
    if (mm)
        m68k_write32(ctx, mm, mask);
    return sock_result(ctx, ts, SocketBase, r);
}

/* -162: Errno() */
static IPTR thunk_socket_Errno(struct M68KEmuContext *ctx, void *cpu)
{
    (void)cpu;
    return (IPTR)(ULONG)m68k_ts(ctx)->sock_errno;
}

/* -168: SetErrnoPtr(A0=errno_p, D0=size): where the program wants errno, 1, 2, 4 or 8 bytes */
static IPTR thunk_socket_SetErrnoPtr(struct M68KEmuContext *ctx, void *cpu)
{
    struct M68KTaskState *ts = m68k_ts(ctx);
    ULONG p = THUNK_A(0), size = THUNK_D(0);

    if ((size != 1 && size != 2 && size != 4 && size != 8) || !p)
        return sock_fail(ctx, ts, EINVAL);
    if (!m68k_in_mem(ctx, p, size) || m68k_guest_write_guarded(ctx, p, size))
        return sock_fail(ctx, ts, EFAULT);
    ts->sock_errno_ptr = p;
    ts->sock_errno_size = (UBYTE)size;
    return 0;
}

/* ---------------------------------------------------------------------- */
/* the library                                                             */

static const struct M68KThunkEntry m68kemu_socket_thunks[] = {
    { 30,  thunk_socket_socket },
    { 54,  thunk_socket_connect },
    { 66,  thunk_socket_send },
    { 78,  thunk_socket_recv },
    { 90,  thunk_socket_setsockopt },
    { 96,  thunk_socket_getsockopt },
    { 114, thunk_socket_IoctlSocket },
    { 120, thunk_socket_CloseSocket },
    { 126, thunk_socket_WaitSelect },
    { 162, thunk_socket_Errno },
    { 168, thunk_socket_SetErrnoPtr },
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
