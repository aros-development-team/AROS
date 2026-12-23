# AROSTCP `bsdsocket` Implementation Notes

Technical reference for the AROSTCP network stack — the `bsdsocket.library` implementation under
`AROS/workbench/network/stacks/AROSTCP/bsdsocket`. It describes the architecture, the protocol
engines, and how to build and test the stack.

- **Component:** `bsdsocket.library` (with a compatibility `miami.library`)
- **Version:** 5.5 — kernel v0.40
- **Lineage:** AmiTCP/IP → AROSTCP, derived from 4.3BSD-Net/2 with a KAME-derived IPv6 stack;
  presents the Amiga `bsdsocket.library`/Roadshow API surface.
- **IPv6:** compiled in unconditionally (`conf/conf.h` defines `INET6 1`).

---

## 1. Overview

AROSTCP is a monolithic BSD TCP/IP stack ported to AROS. The protocol machinery (sockets, mbufs,
the routing radix tree, the TCP/UDP/IP engines) follows its Net/2 and KAME origins; the
AROS-specific layer presents the stack as an Amiga shared library, maps the BSD kernel primitives
(`spl`, `tsleep`/`wakeup`, `malloc`, timeouts) onto Exec facilities, and drives network hardware
through SANA-II device drivers.

The stack runs as a single AROS process (the AROSTCP daemon) that owns the protocol state and the
periodic timers, plus one `bsdsocket.library` base per opening task. Applications link against the
library and use the Berkeley socket API (`socket`/`bind`/`connect`/`send`/`recv`/…).

---

## 2. Source layout

| Directory   | Contents |
|-------------|----------|
| `api/`      | The `bsdsocket.library` API surface: syscall layer (`amiga_syscalls.c`, `amiga_sendrecv.c`), library open/close/dispatch (`amiga_api.c`, `amiga_libcalls.c`, `amiga_generic*.c`), the resolver (`res_*.c`, `gethostnamadr.c`, `getxbyy.c`), address/interface helpers (`getifaddrs.c`, `if_name*`, `inet_*`), and the Roadshow/Miami compatibility APIs (`amiga_roadshow.c`, `miami_api.c`). |
| `kern/`     | Kernel glue and the socket layer: `uipc_socket*.c` (socket layer), `uipc_mbuf.c` (mbufs), `kern_malloc.c` (pooled allocator), `kern_synch.c` (`spl`/`tsleep`/`wakeup`), `subr_prf.c` (kernel `printf`/`log`), `amiga_main.c` (daemon init), configuration/ARexx/GUI/DHCP integration (`amiga_config.c`, `amiga_rexx.c`, `amiga_gui.c`, `amiga_dhcp.c`), name database (`amiga_netdb.c`), access control (`accesscontrol.c`). |
| `net/`      | Link and routing layer: routing (`route.c`, `radix.c`, `rtsock.c`), interfaces (`if.c`, `if_loop.c`), the SANA-II driver interface (`if_sana.c`, `sana2arp.c`, `sana2*.c`), the 6in4 IPv6-in-IPv4 tunnel pseudo-interface (`if_stf.c`), BPF (`bpf*.c`), packet filter hooks (`pfil.c`, `ipfilter.c`), and the software-interrupt queue (`netisr.c`). |
| `netinet/`  | IPv4 and the (dual-stack) TCP engine: `ip_input.c`/`ip_output.c`/`ip_icmp.c`, `in.c`/`in_pcb.c`/`in_proto.c`, IGMPv2 host membership (`igmp.c`), the TCP engine (`tcp_input.c`, `tcp_output.c`, `tcp_subr.c`, `tcp_usrreq.c`, `tcp_timer.c`), the SYN cache (`tcp_syncache.c`), congestion control (`tcp_cc_newreno.c`, `tcp_cc_cubic.c`, `tcp_cc.h`), UDP (`udp_usrreq.c`), raw IP (`raw_ip.c`), and the Internet checksum (`in_cksum.c` / `in_cksum_sse2.c` / `in_cksum_neon.c`). |
| `netinet6/` | IPv6 (KAME-derived): `ip6_input.c`/`ip6_output.c`, `icmp6.c`, neighbour discovery (`nd6.c`, `nd6_nbr.c`, `nd6_rtr.c`), MLD (`mld6.c`), `in6.c`/`in6_pcb.c`/`in6_proto.c`, UDP6 (`udp6_usrreq.c`), raw IPv6 sockets (`raw_ip6.c`), and the IPv6 checksum (`in6_cksum.c` / `in6_cksum_sse2.c` / `in6_cksum_neon.c`). |
| `sys/`, `conf/` | Local system headers and the `conf.h` build configuration (`INET6`, debug gates, compiler macros). Shared protocol headers live in `AROS/workbench/network/common/include`. |

---

## 3. Runtime architecture

### 3.1 Library and API model

Each task that opens `bsdsocket.library` receives its own library base (`struct SocketBase`), a
per-opener structure holding that task's descriptor table (`dTable`), signal masks, `errno`
pointer, resolver state, and a private timer. A single `MasterSocketBase` tracks the aggregate
open count for expunge. Closing a base closes all sockets it still owns (`__CloseSocket`), which
may block for `SO_LINGER`.

Descriptors are also reachable through **`fd.library`**: `api/amiga_fdhooks.c` registers
`read`/`write`/`close`/`dup` hooks for `FD_OWNER_BSDSOCKET`, so a `posixc` program (or any other
`fd.library` consumer) can operate on a socket descriptor without knowing it is a socket. Each
descriptor's `fd.library` data is the `struct socket *`, and `so->so_pgid` records the owning
`SocketBase`. The caller reads that data without a lock, so every hook also gets the descriptor
and first checks, under `api_semaphore`, that it still leads to the socket; a descriptor holds
a socket reference, so one that does keeps the socket alive. A blocking hook invoked by a task
that has **no** base of its own — e.g. a `posixc` worker thread using a socket descriptor another
task created — gives that task a minimal base for the call (`api_hookbase_open`: sleep state and
timer, no descriptor table) and uses it as the sleep context, so the operation sleeps on the
**caller's** base rather than the socket owner's. §3.2 explains why that is required.

A base can ask to be signalled of changes, each with a signal mask of its own (`SocketBaseTags()`):
`SBTC_SIG_ADDRESS_CHANGE_MASK` (Roadshow's) when an interface address is added, removed or ends its
duplicate address detection, `SBTC_SIG_HOSTNAME_CHANGE_MASK` (74) when the host name changes
(`sethostname()`: `Miami_sethostname()`, the `HOSTNAME` variable, the name first learnt from the
host's address; setting the same name again is no change), and `SBTC_SIG_RECONFIG_MASK` at an
in-place reload. A signal says only "read it again": it is not tied to one address or one change,
changes made before the consumer runs come as one, and what it reads then (`SIOCGIFCONF`,
`SIOCGIFAFLAG_IN6`, `gethostname()`) is the state as it is. The stack task does not wait for the
list of bases to send one; a signal it cannot send yet goes from the next slow tick of the core.

The API layer (`amiga_syscalls.c`) implements the Berkeley calls: each builds the necessary
`mbuf`s (for example, an address `mbuf` with `m_len = addrlen` and `sa_len` set) and invokes the
socket-layer entry points (`sobind`, `soconnect`, `sosend`, `soreceive`, …), which in turn dispatch
to the protocol via `so->so_proto->pr_usrreq(so, PRU_*, …)`.
A send or receive that would block returns `EWOULDBLOCK` when the socket is non-blocking
(`FIONBIO`, `SS_NBIO`) or the call has `MSG_DONTWAIT`, which applies to that call only.
That holds as well for a socket buffer held by another task's call on a shared socket - a receive
with `MSG_WAITALL` sleeps holding it - as FreeBSD's `SBLOCKWAIT()`; a blocking call waits for it.

Name lookup (`gethostnamadr.c`) is what `gethostbyname()`, `gethostbyname_r()`, Miami's
`gethostbyname2()` and both `getaddrinfo()`s (Roadshow's and Miami's) share. An address literal is
taken as it is, and a localhost name (RFC 6761 section 6.3: `localhost` and the names within
`.localhost`, any case, with or without the final dot) is the loopback address - 127.0.0.1, or
`::1` for AF_INET6 - without the host table or the DNS; `getaddrinfo()` with AF_UNSPEC gives both.
Anything else goes to the host table and the resolver in the configured order.
A name in `.local` (any case, the final dot optional) is the links': it goes to multicast DNS in
place of the DNS, never to a name server nor the resolver's cache (RFC 6762 section 3;
`api/res_mdns.c`). The resolver asks mdnsd through `dnssd.library`, which it opens for the look-up
and closes after it, in the calling task; nothing links against it. A look-up waits at most 3 s in
all, and ends a quarter of a second after the first address. `getaddrinfo()` asks once for both
families and gives an IPv6 link-local address with its zone, the interface it was learned on
(`sin6_scope_id`, section 6.6), after the addresses that need none; `gethostbyname2()` leaves
link-local addresses out, as a `hostent` has no room for their zone (`NO_DATA` when they are all
there is). A name no host on the links has is `HOST_NOT_FOUND` (`EAI_NONAME`); with no mdnsd
running it is `TRY_AGAIN` (`EAI_AGAIN`) at once, and a look-up broken off with Ctrl-C is
`TRY_AGAIN` with `errno` `EINTR`, as for the DNS. Without `dnssd.library` a `.local` name is not
found, and nothing else changes. Names made `.local` by the search list are not affected.
The resolver (`res_search()`) searches as BIND 4.9's and resolv.conf(5) say, with `ndots` 1: a name
with a dot is first tried as it is, and one not found that way, or one without a dot, is tried in
each domain of the search list in turn (`RES_DNSRCH` is in `RES_DEFAULT`) - the static `DOMAIN`
entries first, then the dynamic ones (DHCP, Router Advertisements); a final dot means only as it is.
A `NAMESERVER` line in the NetDB takes an IPv4 or an IPv6 address; a link-local IPv6 server needs a
zone, which the line has no room for, and goes with its interface instead (`DNS6=`, or learned from
a Router Advertisement).
The resolver's cache (`api/dns_cache.c`) keeps an answer for its smallest TTL, at most a day, on the
monotonic clock (`GetUpTime()`): setting the system time neither drops answers early nor keeps them
past their TTL.
The networks table (`db/networks`) holds each network's number in host order, as
`getnetent(3)` and the autodoc say, read with `inet_network()`'s rules (`__inet_network()`: "10.1"
is 0x0a01), so `getnetbyaddr(127, AF_INET)` finds `loop 127`.

`MiamiSysCtl()` accepts a NULL `oldlenp`, including when setting a value without requesting
its previous value. Each MIB handler receives a valid local length, initialized to zero when
the caller supplies none. An output buffer without a length returns `ENOMEM` and remains
untouched. The caller's length is updated only when `oldlenp` is non-NULL; MIB values retain
their native ABI representation.

### 3.2 Concurrency and synchronization

The AmiTCP model had **two serialising locks**: one that every API call held for its whole
length, and the `spl` mutex below. Both are still there, but they cover less (`api/amiga_api.h`
has the full description):

- **`syscall_semaphore`** is the fence between the callers and whoever changes the stack under
  them (a reload of the configuration; a module started, stopped or unloaded). Every API call
  holds it **shared**, so callers no longer exclude each other with it. The stack's side takes it
  exclusively (`syscall_fence_obtain()`, `kern/syscall_fence.h`) and then has no caller inside.
- **`api_semaphore`** guards what the calls share outside the protocols: descriptor tables, the
  bases and their lists, `so_refcnt`, a socket's being there. A call that changes any of it holds
  the lock alone (`ObtainSyscallSemaphore()`). The calls that move data (`send`, `sendto`,
  `sendmsg`, `recv`, `recvfrom`, `recvmsg`) hold it shared (`ObtainSyscallSemaphoreShared()`): a
  reader and a writer, or two tasks on different sockets, are inside at the same time, and only a
  `CloseSocket`, an ioctl and the like wait for them.
- **`spl`** serialises the protocols, as before. The daemon task (SANA-II input, protocol timers)
  takes neither of the two above: it is serialized against the API only by `spl`. So anything the
  daemon also touches — `so_state`, `so_error`, `so_pgid`, pcb options, address and ARP lists,
  `if_flags` — must be changed at `splnet`/`splimp` whatever else is held. On SMP the daemon runs
  on another CPU at the same time, so a missing `spl` there is a real race.
- **A socket buffer's lock** (`SOCKBUF_LOCK()`, `sb_sem` in `struct sockbuf`) guards the buffer's
  mbuf queue, its counts, flags and limits, and for the receive buffer `so_oobmark` and the
  at-mark state (`SB_RCVATMARK`; `SS_RCVATMARK` of `so_state` is no longer set). The routines of
  `uipc_socket2.c` take it themselves. With it `soreceive()` takes mbufs off the queue and copies
  them out without `spl` (the lock is let go for the copy) and takes `spl` once per call, for
  `PRU_RCVD`. `sosend()` waits for room under the send buffer's lock, builds everything the
  buffer has room for as one chain with no lock held and takes `spl` once per pass, for
  `PRU_SEND`. Per megabyte of a loopback transfer `spl` was taken about 2400 times before and is
  taken about 80 times now.
- **The mbuf pool's lock** (`MBUF_LOCK()`, `mb_semaphore`) guards the free lists, the clusters'
  reference counts and the pool's statistics, so that allocating or freeing an mbuf needs no
  `spl`. `m_reclaim()`, which asks the protocols to drain, takes `spl` only if it can have it
  without waiting (`spl_attempt()`): its caller may hold a socket buffer's lock. It runs when
  mbufs run out (`m_retry()`) and, at the next slow timeout, after clusters did (`m_clalloc()`,
  which holds the pool's lock); TCP's drain gives back the reassembly queues (`tcp_drain()`).

exec grants a shared request whenever a semaphore is held shared, whoever waits for it alone.
`syscall_semaphore` and `api_semaphore` therefore each have a gate (`syscall_gate`, `api_gate`)
that takers pass through first and that an exclusive taker holds while it waits, so that a stream
of data calls cannot keep a reload or a `CloseSocket` out.

How often each lock is taken, and how often its taker had to wait, is counted in `netdiag`
(`kern/netdiag.h`, the `lk_` fields): `spl` takes, waits and changes of side between the daemon
and the callers; takes and waits of the fence and of `api_semaphore`.

A caller runs at the daemon's priority while it is inside a call. The priority it had is kept in
a local of the call (declared by the entry macro), not in the base: the threads of a shared base
are inside at the same time.

`Forbid()` gives no exclusion on SMP (it only holds off the local CPU), so no shared state relies
on it:

- `socketBaseList` and the master bases' `lib_OpenCnt` — Exec calls `Open`/`Close` under
  `Forbid()` only — are guarded by `baselist_semaphore` (`FindSocketBase` takes it shared).
- `releasedSocketList`, the `ReleaseSocket` ids, `so_refcnt` and every base's descriptor table
  (`dTable` and its bitmask) are guarded by `api_semaphore`: changed with it held alone, read with
  it held at least shared. A table can be resized by another task's `dup` through the
  `fd.library` hooks, so it is never read without the semaphore.
- `SysBase->LibList` is changed under `execlock.resource`'s lock, as `OpenLibrary` does.

Lock order, outermost first: `syscall_semaphore` → `api_semaphore` → `spl` → a socket buffer's
lock → `ARPTAB_LOCK`, `select_semaphore`, `sleep_semaphore`, `EventLock`, `mb_semaphore` →
`baselist_semaphore`, `malloc_semaphore`. `baselist_semaphore` is a leaf. Code running under `spl`
must not take `syscall_semaphore` or `api_semaphore`, and code holding a socket buffer's lock must
not wait for `spl`: it lets the buffer go before it calls into a protocol (`tsleep` takes them all
again in this order). A task that holds `api_semaphore` alone may enter another call. Internal
paths that already hold it use the `*Locked` helpers (`closeSocketLocked`); a hook that runs on
another task's behalf and needs no priority change uses `api_lock()`/`api_unlock()`.

A socket's `so_pgid` names the base that receives its signals and events. It is changed at
`splnet` through `setSocketOwner`, which also drops the old owner's queued events for the socket,
so events only ever sit on the current owner's list; the last reference clears it before
`soclose`. `ObtainSocket` hands it to the new owner. `UL_Close` marks the base `closing` (no
`FIOSETOWN` or `dup` into it from then on), closes its table and clears every socket's reference
to it (walking `tcb`, `udb`, `rawcb`, every descriptor table and `releasedSocketList`) before the
base is freed.

BSD interrupt-priority levels are emulated in `kern_synch.c`: `splnet`/`splimp`/`splx` manipulate a
single `spl_semaphore` mutex and a `spl_level` counter, so raising to any level effectively waits
for the current holder. There is exactly one held mutex whenever `spl_level > 0`, regardless of
nesting depth.

`tsleep`/`wakeup` implement blocking waits on a channel:

- Sleepers are enqueued on a hashed `sleep_queue` (keyed by wait channel) **before** the `spl`
  mutex is dropped, so there is no lost-wakeup window. A caller that tested its condition under a
  socket buffer's lock instead (`sbwait()`, `sb_lock()`) sleeps with `tsleep_sem()`, which lets
  that lock go only once the caller is on the queue; `sowakeup()` takes the lock before it looks
  at `SB_WAIT`.
- `tsleep(p, chan, …)` takes the caller's `SocketBase p`, whose private `timerPort`/`tsleep_timer`
  provide the timeout. It must be called from inside an API call; it releases the `spl` level,
  `api_semaphore` and `syscall_semaphore` around the actual wait and reacquires them on return.
- The sleep state — `p_wchan`, the `p_sleep_link` queue node, and the wakeup signal — lives **in the
  base**, so a base may hold at most **one sleeper at a time**. Two tasks sleeping on the same base
  concurrently would enter it on the `sleep_queue` twice and corrupt the queue (a later `wakeup`
  then walks a bad link). A task therefore always sleeps on **its own** base, never one it merely
  borrowed: in particular the `fd.library` hooks (§3.1) use the caller's base for a blocking
  operation, not the socket owner's (`so->so_pgid`), so that `wakeup` also signals the task that is
  actually waiting. A caller without a base gets a temporary one for that call only, and the hook
  holds a socket reference while it sleeps, so the owner closing it meanwhile cannot free it.
- The daemon task itself never `tsleep`s (a `DIAGNOSTIC` guard enforces this).

### 3.3 Memory management

**mbufs** (`uipc_mbuf.c`) back all packet and address storage. Allocation is bounded by a
configuration (`mbconf`): a base memory cap of **4 MB** (1 MB on m68k) and a **2 KB** cluster size,
with mbufs and clusters allocated in chunks. Free lists are protected by the pool's own lock (`MBUF_LOCK()`). When an interface
comes up advertising a large MTU, `mb_autosize` raises the cluster cap in proportion to the clusters
a frame of that MTU needs — grow-only, and clamped to a fraction of free memory — so a jumbo
interface has enough clusters to keep the pipe full. `m_valid` (a slot-alignment check against the
pool chunks) and the length bounds on `m_prepend`/`m_adj` guard against malformed mbuf chains.
`mbinit` starts the pool even on a memory-tight or fragmented machine: rather than demanding the
whole initial pool (~512 KB) as one block, it halves the initial mbuf and cluster requests on
failure down to a small floor (64 mbufs / 4 clusters), logging a one-line notice when the pool
starts smaller than configured. The pool still grows on demand once running, a normal-memory boot is
unchanged (the full pool succeeds first try), and a genuine allocation failure is still returned so
the stack aborts cleanly instead of running with no mbufs.

> **`M_WAIT` semantics.** The port does not honour the blocking `M_WAIT`/`M_WAITOK` flag —
> allocation returns `NULL` once the mbuf cap or the general pool is exhausted, unlike stock BSD
> where `M_WAIT` never fails. Socket-layer and protocol call sites therefore NULL-check every
> allocation and fail the operation with `ENOBUFS` rather than dereferencing `NULL` under memory
> pressure. This invariant must be maintained by new code.

**Socket buffers** keep their last record and the last mbuf of it (`sb_lastrecord`, `sb_mbtail`, as
FreeBSD's), so that appending costs the same whatever the buffer holds: `sbappend()` once walked
the whole queue for its end, and a receive buffer twice the size took twice as long for every
segment. Each routine of `uipc_socket2.c` that adds or removes data keeps the two, and so does
`soreceive()`, which takes mbufs off the queue itself (`SB_EMPTY_FIXUP()`). A stack built with
`SOCKBUF_DEBUG` checks them against a walk of the queue at each of those places.

They default to 128 KB for TCP (`tcp_sendspace`/`tcp_recvspace`; 16 KB on m68k) and
grow as a connection needs them, as in FreeBSD, unless the application sized them with `SO_SNDBUF`/
`SO_RCVBUF` (`SB_AUTOSIZE`, inherited by accepted sockets): the send buffer by 16 KB when it is 7/8
full, the windows would take all of it and the peer's window is larger (`tcp_output()`); the
receive buffer doubles when more than 3/8 of it arrives in order in half an RTT, and never in less
than 2 ms: the clock counts whole milliseconds, so on a local network or the loopback a shorter
period ended with every segment and the buffer never grew (`tcp_input()`),
and the window scale asked for at the handshake covers the ceiling (`tcp_rscale()`; with autosizing
off, what the buffer alone needs). `SO_SNDBUF`/`SO_RCVBUF` stay bounded by `sb_max` (512 KB, 64 KB
on m68k); autosizing has its own bound, its ceilings, `net.inet.tcp.sendbuf_max` and `recvbuf_max`
(`sbreserve_max()`).

Autosizing follows the memory the machine has, since the mbuf pool takes memory from the system as
it needs it and keeps it while the stack runs, up to `mbconf.maxmem` (never below 4 MB, however
little memory there is), so a buffer that grows is a lasting claim on system memory:
- the ceilings are set when the stack starts from the memory free then (`AvailMem()`): **off (0)
  below 16 MB free**, else 1/64 of it, at most 1 MB (`TCP_AUTOBUF_MINFREE`, `TCP_AUTOBUF_DIV`,
  `TCP_AUTOBUF_MAX` in `tcp_subr.c`) and what the budget below gives one buffer (768 KB with the
  4 MB pool); a ceiling no larger than the default buffer grows nothing;
- what the pool may use is what it holds plus what it may still take without leaving less than
  16 MB free, within `mbconf.maxmem`, with free memory read each time a buffer is to grow
  (`tcp_autobuf_pool()`);
- what autosizing has given all live connections stays within 3/8 of that, a byte of buffer
  counting as two of the pool (`sb_mbmax`; a 1448-byte segment sits in a 2 KB cluster and an mbuf),
  and goes back at `tcp_close()` or when the connection enters TIME_WAIT (`tcp_autobuf_release()`); a buffer grows by what is left, if less than asked, and nothing
  grows while half of what the pool may use is in clusters in use (`tcp_autobuf_grow()`). Without
  such a budget, eight connections receiving at 100 ms grew while their buffers were empty, filled
  them together and ran the pool out.

The sysctls take 0 (off) up to what the budget gives one buffer (`tcp_autobuf_one()`). With the default buffers a connection moved
128 KB per round trip (10 Mbit/s at 100 ms).

**General allocations** (`kern_malloc.c`, the `MALLOC`/`bsd_malloc` family) come from a single Exec
memory pool (`CreatePool(MEMF_PUBLIC, …)`) serialized by `malloc_semaphore`; these can also return
`NULL` and are checked accordingly.

---

## 4. Protocol control blocks (PCB model)

A single `struct inpcb` (`common/include/netinet/in_pcb.h`) carries **both** address families:

- **IPv4:** `inp_laddr`/`inp_faddr` (`in_addr`), `inp_lport`/`inp_fport`, `inp_route`, `inp_ip`.
- **IPv6** (`#if INET6`): `inp_laddr6`/`inp_faddr6` (`in6_addr`), `in6p_hops`, `in6p_v6only`,
  `in6p_tclass`, `in6p_flags`, `in6p_moptions`. The IPv6 fields are placed at the **end** of the
  structure.

There is no `inp_vflag`; the family is derived from context (the socket's protocol domain, or the
IP version nibble of an inbound packet). `inp_pcbinfo` references the per-protocol table
`{ listhead, hashbase, hashsize, lastport }`. **TCP4 and TCP6 share** the `tcbinfo`/`tcb` table;
UDP shares `udb`.

### protosw wiring

- **IPv4** (`netinet/in_proto.c`, `inetsw`): TCP (`SOCK_STREAM`) → `tcp_input`/`tcp_usrreq`;
  UDP → `udp_input`/`udp_usrreq`.
- **IPv6** (`netinet6/in6_proto.c`, `inet6sw`): TCP6 (`SOCK_STREAM`) → the shared dual-stack
  `tcp_input`/`tcp_usrreq`; UDP6 → `udp6_input`/`udp6_usrreq` (a separate path); raw IPv6
  (`SOCK_RAW`, ICMPv6 or any other protocol) → `rip6_usrreq`, with `icmp6_input` and `rip6_input`
  handing packets to the raw sockets.
- `ip6_input` demuxes with `pr = &inet6sw[ip6_protox[nxt]]; pr->pr_input(m, off = 40, nxt)` — the
  same vararg convention as IPv4, where the header offset is the first vararg.

---

## 5. TCP engine (dual-stack)

`tcp_input`/`tcp_output`/`tcp_subr`/`tcp_syncache` are built around `struct tcpiphdr`
(`ipovly[20]` + `tcphdr[20]` = 40 bytes). The engine is address-family aware: all header building
and the TCP state machine are shared, and only the family-specific edges branch on `isipv6`
(see §6).

- **`tcp_input(void *arg, …)`** detects the family from the IP version nibble. IPv4 performs the
  `ipovly` pseudo-header `in_cksum`; IPv6 verifies `in6_cksum` and normalises the packet to the
  `tcpiphdr` layout. The shared path then computes `off = ti_off << 2`, parses options, advances
  `m_data` past IP+TCP+options, and locates the PCB.
- **`tcp_output`** copies `tp->t_template` into the mbuf, fills the TCP fields/options, then calls
  IPv4 `ip_output` or IPv6 `tcp_v6output`. It panics if `tp->t_template == 0`, so `tcp_connect` and
  `syncache_socket` build the template before the first send. `sosend()` hands TCP all of a
  write that the send buffer has room for as one chain, so a write leaves in full-sized segments
  even with `TCP_NODELAY` (10000 bytes: 7 segments, not 10).
- **`tcp_subr`** provides `tcp_template` (per-connection `tcpiphdr` template), `tcp_respond`
  (RST/ACK/keep-alive; dual-stack), `tcp_v6output` (shared IPv6 sender), `tcp_newtcpcb`/`tcp_close`,
  and the SYN-cookie generate/validate helpers.
- **`tcp_usrreq`** dispatches PRU_BIND/LISTEN/CONNECT/SOCKADDR/PEERADDR to the `in_*` (IPv4) or
  `in6_*` (IPv6) PCB helpers based on `tcp_isipv6(inp)`; `tcp_connect` has an IPv6 branch.

### 5.1 Congestion control

`tcp_cc.h` defines a pluggable congestion-control framework: a `struct tcp_cc_algo` vtable
(`on_ack`, `on_loss`, `on_rto`, `on_ecn`, …), a registry `tcp_cc_algos[TCP_CC_MAX]`, and a default
selector `tcp_cc_default`. Two algorithms are built in:

- **NewReno** (`tcp_cc_newreno.c`) — the RFC 5681/6582 baseline.
- **CUBIC** (`tcp_cc_cubic.c`) — RFC 8312, the **default** (`tcp_cc_default = TCP_CC_CUBIC`).

Each `tcpcb` selects an algorithm via `t_cc_algo`; `CC_ALGO(tp)` resolves it and falls back to
NewReno if unset. The initial congestion window follows **RFC 6928 IW10**
(`snd_cwnd = MIN(10 · mss, MAX(2 · mss, 14600))`), for every destination (4.4BSD left one on a
local network without slow start, at 1 GB). In slow start an ACK grows cwnd by the bytes it
acknowledges, at most `net.inet.tcp.abc_l` segments (`tcp_ss_incr()`, RFC 3465): 1 by default,
RFC 5681's `min(N, SMSS)` (4.4BSD added a segment whatever the ACK acknowledged). A larger L grows
faster behind delayed ACKs; on the bottleneck bench L = 2 overshot more (30-50% more drops at the
end of slow start) for the same throughput.

The first slow start of a connection ends by **HyStart++** (RFC 9406, `tcp_ss.c`; sysctl
`net.inet.tcp.hystart`, on by default): it keeps the minimum RTT of each round (rounds by sequence
number) and, when it grows by max(4 ms, min(RTT/8, 16 ms)) over the last round's, goes on in
Conservative Slow Start - a quarter of the growth - for 5 rounds, then into congestion avoidance
with `ssthresh = cwnd`; an RTT back below the CSS baseline resumes slow start. It applies only while
`ssthresh` has its initial value; any loss, ECN or the end of CSS sets it. Not paced, an ACK grows
cwnd by at most 8 segments (the RFC's L). Behind a 20 Mbit bottleneck (`ss_probe.py` in aros-matter)
it halves the drops at the end of slow start (100 KB queue: 78-82 against 164-165; 256 KB:
62-64 against 144-163), with no early exit when there is no bottleneck, and with a 1 MB queue the
first slow start ends without any loss. When a slow start ends without a loss - by HyStart++, or at an `ssthresh`
from the route (`RTV_SSTHRESH`) - there is no W_max yet: CUBIC's first epoch starts with K = 0 and
W_max = cwnd (RFC 9438 section 4.10), so the cubic curve, not only the Reno-friendly one, grows
cwnd from there. cwnd grows only while the connection uses it (RFC 7661, as Linux's
`tcp_is_cwnd_limited()`): not above the peer's window, and not past twice what was in flight - an
application that sends little, or a send buffer that holds the window back, would otherwise grow
it by ACKs that never tested it (a 128 KB send buffer: cwnd 616 KB, now 255 KB, same throughput).

Loss recovery on a connection with SACK follows RFC 6675, as in FreeBSD and Linux. An ACK that
SACKs data not SACKed before is a duplicate whatever window it offers (a receiver that grows its
window as it reads changes it in every ACK). The scoreboard (`t_sack_blks`, `TCP_SACK_BOARD`
ranges, the highest dropped when full) gives `IsLost()` (`tcp_sack_lostbound()`), `SetPipe()`
(`tcp_compute_pipe()`) and `NextSeg()` (`tcp_sack_nextseg()`): on each ACK in recovery
`tcp_sack_recover()` sends lost holes, each once (`snd_highrxt`, HighRxt), then new data, then
other holes, within `ssthresh` - pipe, or what PRR (RFC 6937) allows from the data each ACK
delivers when `tcp_do_prr` (sysctl `net.inet.tcp.prr`) is set. PRR is off by default: on the loss
bench (random, several holes in a window, a lost retransmission, reordering) it made no
difference either way. A partial ACK is one more ACK in recovery. `snd_cwnd` stays at
what is in flight until the recovery ends, at `ssthresh`.

With SACK, what is lost is decided by time, by **RACK** (RFC 8985 section 6, `tcp_rack.c`; sysctl
`net.inet.tcp.rack`, on), not by DupThresh: a segment is lost when one sent after it has been
delivered and more than RACK.rtt + reo_wnd has passed since it was sent. reo_wnd, the reordering
tolerated, is min_RTT / 4 (at most SRTT), times a multiplier each D-SACK grows; 0 before any
reordering is seen, in recovery or with DupThresh segments SACKed. The send buffer is a byte stream,
so the send times are kept in a map of their own (`t_xmap`: ranges of sequence space, the time each
was last sent and whether as a retransmission), filled by `tcp_output()` and split at the
cumulative ACK and the scoreboard's edges. The map is allocated when a connection negotiates SACK
(`tcp_rack_attach()`, freed by `tcp_close()`), so connections without SACK do not carry it; its
length is chosen when the stack starts from the memory free then, the same for every CPU: one
12-byte entry per 256 KB free, 16 to 64 (16 with 4 MB free or less, 64 from 16 MB); a full map
merges its oldest entries. A connection whose map cannot be allocated, or set up while RACK was
off, runs with DupThresh. RACK.xmit_ts takes a retransmission only when the
timestamp echoed is its own (Karn). Its result is the bound below which holes are lost, which
`IsLost()`/`NextSeg()`/`SetPipe()` use, and recovery starts on any ACK that finds one, not only the
third duplicate; a retransmission found lost is sent again. A loss is found on the next ACK: there
is no reordering timer (section 6.2.6) - the tail loss probe or the RTO acts when no ACK comes. The
clock is in milliseconds, so a segment counts as lost only once more than RACK.rtt + reo_wnd has
passed: the RTT and the elapsed time are each truncated.

A recovery that D-SACKs show was needless is undone (RFC 3708 with D-SACK, as Linux's
`tcp_try_undo_dsack()`): when every byte it retransmitted has come back reported as a duplicate,
nothing was lost - segments were reordered or delayed - and `cwnd` and `ssthresh` return to their
values before it; a recovery still running ends. An RTO is not undone this way.

On the loss bench (`tests/tcp/loss_probe.py` in aros-matter, 1 MB, median of 5 runs, against the
tail loss probe alone): random losses 1.29 -> 0.52 s, several holes in a window 0.72 -> 0.38 s, a
lost retransmission 0.37 -> 0.19 s, reordering (a tenth of the segments 5 ms ahead) 0.58 -> 0.29 s
with 27 -> 11 needless retransmissions.

As a receiver, the SACK blocks of an ACK (`tcp_sack_rcvblocks()`, from the reassembly queue once
`rcv_nxt` has moved) begin with the one that holds the segment just received, as RFC 2018
section 4 requires, then the ones sent before, most recent first, as many as fit. None lies below
the cumulative ACK, where a sender would take it for a D-SACK (RFC 2883).

Segments that arrive out of order wait on the reassembly queue (`tcp_reass()`), not charged to the
socket buffer: up to a receive buffer's worth of full-sized segments, at least 100, a window the
peer may send - counted in segments of at least the default MSS (`tcp_mssdflt`), so that a peer that
offers a tiny MSS cannot have thousands queued, each holding a 2 KB cluster. The segment at `rcv_nxt` is always taken, as in FreeBSD: refused once the queue was
full, it left the queue never to drain and the connection stalled for good. All the queues
together hold at most a sixteenth of the clusters the pool may have (FreeBSD's
`net.inet.tcp.reass.maxsegments`, `nmbclusters / 16`), with one entry kept for a segment at
`rcv_nxt`: many connections with a hole each would otherwise hold the whole pool between them, the
interfaces' receive buffers included.

Without SACK, loss recovery is NewReno (RFC 6582). A partial ACK in fast recovery resends the
first unacknowledged segment with `cwnd` covering the bytes it acknowledges plus that segment
(snd_una has not advanced yet), deflates `cwnd`, and is then processed like any ACK, so `snd_una`
advances and the retransmit timer runs again, as in FreeBSD's `tcp_newreno_partial_ack()`.

A loss at the end of a flight - the last segments of a reply - brings no duplicate ACKs. With SACK,
a **tail loss probe** (RFC 8985 section 7, `tcp_tlp_arm()`/`tcp_tlp_send()` in `tcp_timer.c`)
finds it before the RTO: a connection with data in flight, not in loss recovery and with no probe
out arms a probe timeout when the RTO is armed, 2 * SRTT (plus 200 ms, the worst delayed ACK, with
one segment in flight), never later than the RTO, whose first expiry it then takes. The last
segment goes again whatever cwnd says. An ACK beyond the probe with no D-SACK for it means the
probe repaired a loss, and cwnd is reduced once, as for an ECN echo; a D-SACK or a duplicate ACK
means both copies arrived (`tcp_tlp_ack()`, as Linux's `tcp_process_tlp_ack()`). An RTO ends the
episode. Sysctl `net.inet.tcp.tlp` (on). On the bench (`tests/tcp/tail_probe.py` in aros-matter,
bursts of 10 KB losing their last segment, 20 ms RTT) a tail comes back after 134 ms instead of
208 ms (the RTO), and the connection does not fall back to one segment.

### 5.2 SYN cache and SYN cookies

`tcp_syncache.c` holds half-open connections in a hash table rather than as real sockets on the
listen queue, with **stateless SYN cookies** as the overflow fallback, so a SYN flood cannot
exhaust socket/accept-queue resources.

- `syncache_add` (inbound SYN) → `syncache_respond` (SYN-ACK).
- `syncache_expand` (final ACK) → `syncache_socket` builds the `ESTABLISHED` socket. An ACK
  that completes nothing - no entry and no valid cookie, or an entry whose SYN-ACK it does not
  acknowledge - gets a reset (RFC 9293 section 3.10.7.2): a peer that goes on with a connection
  this side has dropped learns at once, instead of retransmitting until it times out. One out of
  sequence for its entry, or one no socket can be made for, is dropped quietly.
- `syncache_chkrst` (RST); entries time out via `tcp_slowtimo`; the table is purged in `tcp_close`.

The SYN cache is fully dual-stack (see §6).

The ISNs' clock ticks every 4 microseconds (RFC 9293 section 3.4.1), on the monotonic clock
(`tcp_isn_clock()`); its resolution is the system clock's. Before, it stood still for 500 ms, and a
connection opened again within that got the ISN it had.

The ISN (RFC 6528), the cookies, the cache's buckets and the timestamp offsets (§5.3) come from one
keyed hash of the connection, `tcp_conn_hash()` (`tcp_subr.c`): SipHash-2-4 over both addresses -
the whole 128 bits for IPv6 - both ports, a word of the caller's (the cookie's counter) and a byte
for the use, so that no two uses give the same value. RFC 6528 asks for a function that cannot be
computed without the key; Linux uses SipHash for the same values.

### 5.3 Timers

`tcp_timer.c` runs the fast (`PR_FASTHZ`, 50 ms) and slow (500 ms) timers driven from the daemon,
on timer.device's `UNIT_MICROHZ` (`UNIT_VBLANK` rounded the fast one to 60 ms on a 50 Hz display): retransmit (with exponential backoff),
persist, keepalive, 2MSL/TIME-WAIT, and delayed-ACK. An ACK waits for a second in-order full-sized segment, never a
third (`TCP_DELAY_ACK()`, RFC 1122 section 4.2.3.2, RFC 5681 section 4.2, as FreeBSD's
`DELAY_ACK()`); 4.4BSD delayed every segment, and on the tap a bulk transfer got one ACK every
11-15 segments. `tcp_slowtimo` also expires SYN-cache
entries, and advances the cookies' counter (`tcp_iss`) and `tcp_now` every tick, whether or not
there are connections: `tcp_now` paces the IPv4 ICMP error rate limit (§7), PAWS's idle age and the
SYN cache. Each connection's slow timers are counted down every slow tick, and its idle and
duration clocks advanced; `tcp_timers()` hands the connection back, or NULL once a timer has closed
it.

Round-trip times and the retransmission timeout are in milliseconds, on `tcp_ms()` (timer.device's
`GetUpTime()`, monotonic). It is the timestamp clock (RFC 7323, 1 ms a tick, as FreeBSD's and
Linux's): a connection's TSval is `tcp_ms()` plus an offset of its own (`t_ts_offset`, RFC 7323
section 5.4), a keyed hash of its addresses and ports with a key that is not the ISN's, so that a
TSval tells neither the time since the stack started nor how two connections relate; the SYN cache
keeps it (`sc_tsoff`) for the connection it makes. An ACK that takes `snd_una` forward gives an RTT
sample from the timestamp it echoes, or else from the segment being timed (`t_rtttime`, its send
time; never a retransmitted one: Karn), the SYN's included. A connection the SYN cache makes takes its
first sample from the final ACK of the handshake, which echoes its SYN-ACK's timestamp (as FreeBSD):
one that only receives would otherwise have none. `tcp_xmit_timer()` keeps SRTT and RTTVAR
as RFC 6298 section 2 and FreeBSD do (scaled by 32 and 16), and the RTO is `SRTT + max(G, 4 *
RTTVAR)`, G the fast tick, between `net.inet.tcp.rexmit_min` (200 ms; RFC 6298 section 2.4 says it
SHOULD be 1 s, FreeBSD and Linux use about 200 ms, and so does this stack) and 64 s, doubled on
each timeout. The minimum is applied before the backoff multiplier. When the measured RTO is
at the minimum, the backoff factors total 511, with each interval capped at 64 s. At the default
200 ms minimum, this allows about 102 s, in line with the 100 s recommended by RFC 1122
section 4.2.3.5. Lowering the minimum shortens this lifetime: at 100 ms it is about 51 s.
`cunit-net-rtobackoff` checks that data still arrives after 32 s without a path. Before the first sample it is `net.inet.tcp.rttdflt`, 1 s (section 2.1; 4.4BSD had
6 s), and 3 s once a connection is established with no sample after its SYN or SYN-ACK was
retransmitted (section 5.7); the SYN cache resends a SYN-ACK after 1, 2, 4 and 8 s. The
retransmission timer is a deadline (`t_rexmt_at`, also the loss probe's): a timer.device request
of its own waits for the earliest deadline of all connections (`tcp_timer_want()`,
`kern/amiga_time.c`, brought forward when a sooner one is set) and runs the due ones
(`tcp_rexmt_due()`), so it fires on time, not on the next 50 ms tick; the fast tick checks them too. On the bench (`tests/tcp/rto_probe.py` in aros-matter) the RTO
after a lost tail is 0.200 s at an RTT of 0.4 ms and at 50 ms, 0.25 s at 200 ms and 0.55 s at 500 ms, where
the 500 ms clock gave 1.2-2.4 s.

The retransmission timer also detects a path MTU black hole (RFC 2923 section 2.1): a path that
drops large packets without saying so, because the ICMP that would say so is filtered. After the 2nd
timeout in a row with a full-sized segment unacknowledged, `tcp_pmtud_blackhole()` (`tcp_subr.c`)
tries segments that fit the IPv6 minimum MTU (1280), or 1240 bytes for IPv4; after the 4th, an IPv4
connection stops setting DF (`TF_PMTUD_NODF`), so routers fragment again; after the 6th it was not
the path, and the MSS and DF come back. A lowered MSS that gets through is kept, as a learned path
MTU is. The steps are FreeBSD's (`tcp_timer_rexmt()`); detection is on by default, as in XNU
(sysctl `net.inet.tcp.pmtud_blackhole`).

Keepalive is per connection, with FreeBSD's options: `TCP_KEEPIDLE` (idle time before the first
probe), `TCP_KEEPINTVL` (between probes) and `TCP_KEEPINIT` (to establish the connection) in
seconds, `TCP_KEEPCNT` in probes; 0 gives back the system value (2 hours, 75 s, 75 s, 8), and
`getsockopt()` reads what the connection uses (`TP_KEEPIDLE()` and the rest, `tcp_var.h`). A
change re-arms the timer it concerns; a connection accepted by a listening socket has its values.
The slow-tick timers are 16-bit, so a time is at most 16383 s (`TCP_KEEP_MAXSECS`); the idle
counter saturates rather than wrapping.

`TCP_USER_TIMEOUT` (RFC 5482; Linux's option and number, FreeBSD has none) is how long, in ms,
data may wait - sent and unacknowledged, or held back by a shut window - before the connection is
dropped with `ETIMEDOUT`; 0 (the default) is off. The wait starts when the retransmission or the
persist timer is armed for it and restarts whenever an ACK takes `snd_una` forward (`t_acktime`);
`tcp_slowtimo()` checks it for every connection, every 500 ms, whichever timer is running. With
it the retransmission count no longer ends the connection (it goes on at the longest interval).
With keepalive it replaces the probe count, as in Linux: a connection that has sent a probe and
heard nothing for that long is dropped. Accepted connections inherit it.

`TCP_INFO` (Linux's option, FreeBSD's `struct tcp_info` and `tcp_fill_info()`) gives a connection's
state, the options it negotiated (`TCPI_OPT_*`), its segment size, windows and sequence numbers,
`snd_cwnd` and `snd_ssthresh`, and its round-trip estimate, variance and retransmission timeout
in microseconds; what the stack does not keep stays 0. The structure is larger than an mbuf, so
the answer goes in a cluster; a shorter buffer gets its start.

### 5.4 Options in the SYN

A connection asks for the MSS (§6, segment size, for IPv6), window scale and timestamps
(RFC 7323, `tcp_do_rfc1323`) and SACK (RFC 2018, `tcp_do_sack`). The MSS a connection uses is never
below `tcp_minmss` (`TCP_MINMSS`, 216 bytes, FreeBSD's; sysctl `net.inet.tcp.minmss`, 0 leaves the
old floor of 64), whatever the peer's MSS option, a route's MTU or an ICMP "too big" says
(`tcp_mss()`, `tcp_setmtu()`); over IPv4 the segments then go without DF. A peer offering a tiny MSS
could otherwise have a connection send, and queue for reassembly, thousands of tiny segments. ECN (RFC 3168, `tcp_do_ecn`,
sysctl `net.inet.tcp.ecn`) has three modes: 0 off, 1 ask for it in the SYN and accept it, 2 accept
it when the peer asks (the default, as Linux, FreeBSD and Windows). In mode 1 a SYN resent twice
goes without ECE and CWR (section 6.1.1.1), and only a SYN-ACK to a SYN that asked turns it on
(`TF_ECN_SYN`). The ECN field of a segment is TCP's: ECT(0) on new data of a connection that agreed,
over IPv4 and IPv6 (`tcp_v6output()` takes the traffic class), the rest of the byte from `IP_TOS` or
`IPV6_TCLASS`. T/TCP (RFC 1644: the CC, CC.NEW and CC.ECHO options, the TAO cache, the shortened
TIME-WAIT) is off by default too: RFC 6247 moved it to Historic, as it lets a SYN with a guessed
CC skip the three-way handshake. It is still in the source, and `tcp_do_rfc1644` (sysctl
`net.inet.tcp.rfc1644`) turns it back on.

### 5.5 Resets, SYNs and ACKs out of place

A connection checks the segments that could end it or put data in it (RFC 5961, as FreeBSD and
Linux). A reset outside the receive window is dropped, and so is one before it, which the 4.4BSD
code took for one in it. Only a reset at exactly the next expected sequence number ends the
connection; any other in the window gets a challenge ACK, which a peer that has lost the
connection answers with a reset at that number. A SYN on a synchronized connection gets a
challenge ACK too, not a reset, whatever its sequence number (section 4.2; in TIME_WAIT some open a
new connection, below). So does a segment whose ACK is
older than SND.UNA by more than the peer's largest window (section 5.2), whose data is dropped. Challenge ACKs are limited to 5 a
second on each connection (section 7), not for all of them together.

A segment that is not acceptable leaves the connection's options as they are. Those of a SYN - MSS,
window scale, SACK, timestamps - count only where a SYN may open the connection (RFC 9293 section
3.7.1). A segment
that ends before the last ACK sent, which is kept for its ACK or RST alone, does not change TS.Recent
(RFC 7323 section 5.3, as FreeBSD): taken from any segment, a newer timestamp made PAWS drop what
the peer sent next. `cunit-net-tcpsynopt`.

A connection request in TIME_WAIT opens a new connection if its timestamp is newer than the old
connection's last one, whatever its sequence number; without timestamps on both, or with equal ones,
if it begins at or beyond RCV.NXT; and if only the new one has timestamps (RFC 6191, RFC 9293 section
3.10.7.4). The SYN cache then chooses an ISN above what the old connection sent (RFC 9293 section
3.6.1, MAY-2). A SYN cookie cannot: while only cookies are made, the TIME_WAIT stays. Any other
request gets a challenge ACK, which lets a peer that has no connection end the TIME_WAIT with a reset.
An old duplicate SYN that opens one does not bring the TIME_WAIT back (MAY-2's second condition), nor
does it in FreeBSD and Linux. `cunit-net-tcpreopen`.

The ACK that answers a dropped segment - an ACK of data not yet sent, a segment outside the window
or failing PAWS, one in TIME_WAIT - is limited the same way, 5 a second on each connection, with a
count of its own (`tcp_ackwar_ok()`, as FreeBSD's `ack_war_cnt`): two ends out of step, one
acknowledging data the other never sent and the other's ACKs below its window, otherwise answered
each other at once and kept the stack busy for good (an ACK war).

---

## 6. Dual-stack IPv6 (TCP6 / UDP6)

TCP6 and UDP6 operate end-to-end over `::1` and over any interface. TCP6 performs active and passive
open (handshake via the SYN cache), data transfer (including large transfers with window scaling),
orderly teardown, and connect-refused RST; UDP6 round-trips datagrams.

The TCP send/receive buffer is always assembled around `struct tcpiphdr` (the IPv4 `ipovly`+`tcphdr`
overlay), so header building and the state machine are shared; only the family edges branch on
`isipv6`.

- **Family detection.** For PCB operations, `tcp_isipv6(inp)` tests whether the socket's protocol
  domain is `AF_INET6` (correct for `sonewconn` children and syncache sockets). For an inbound
  segment, `tcp_input` reads the IP version nibble of the first header byte.
- **Shared v6 sender** `tcp_v6output(m, laddr6, faddr6, hlim, tlen, inp)` (`tcp_subr.c`): the mbuf
  must start at the TCP header. It `M_PREPEND`s and fills the `ip6_hdr` (writing `ip6_flow = 0`
  **before** `ip6_vfc`, which overlap in a union, so the version nibble survives), `m_pullup`s
  `ip6_hdr`+`tcphdr` contiguous so the checksum store lands in the real TCP header, computes
  `in6_cksum`, and calls `ip6_output`. Shared by `tcp_output`, `tcp_respond`, and
  `syncache_respond`.
- **`tcp_output` (v6)** slides the mbuf forward over the 20-byte `ipovly` so it starts at the TCP
  header, skips the IPv4 `in_cksum` (`ti_sum = 0`), then calls `tcp_v6output`.
- **`tcp_input` (v6)** pulls up `ip6_hdr`+`tcphdr`, saves `src6`/`dst6`, verifies `in6_cksum`, then
  normalises to the `tcpiphdr` layout (strips the 40-byte `ip6_hdr`, leaving a 20-byte `ipovly`
  overlay → net `m_data += 20`) so the rest of the routine runs unchanged. Family edges: PCB lookup
  (`in6_pcblookup(&tcb, …)`, one pass handles exact + wildcard), the access-control hook (IPv4
  only), the multicast guard, and `dropwithreset`.
- **`tcp_respond`** takes extra `(isipv6, laddr6, faddr6)` args and auto-detects v6 from `tp` when
  the caller passes `isipv6 = 0` (the keep-alive timer). `laddr6`/`faddr6` are in *our* send
  orientation (`dropwithreset` passes `&dst6, &src6`; the shared code still swaps the ports).
- **SYN cache (dual-stack).** `struct syncache` carries `sc_isipv6` + `sc_faddr6`/`sc_laddr6`, and a
  `struct sc_key` (via `syncache_key`) abstracts the family for hash/lookup/fill.
  `syncache_respond` builds the v6 SYN-ACK via `tcp_v6output`. `syncache_socket` sets the v6
  four-tuple directly (`inp_laddr6`/`faddr6`/`lport`/`fport`) — v6 PCBs are found by a linear scan
  of `tcb`, so there is no `in_pcbrehash`/`in_pcbconnect`. The cookie, the ISN and the bucket hash
  take the whole 128-bit addresses (`tcp_conn_hash()`, §5.2). `syncache_add`/`expand`/`chkrst` take
  `(isipv6, src6, dst6)`.
- **Source address selection.** `in6_pcbconnect` selects a source via `rtalloc()` +
  `in6_ifawithifp()` (mirroring `udp6_output`); an unbound socket must not connect from the
  unspecified address (`::`), which `ip6_input` discards on receipt (RFC 4291 scope).
- **Segment size.** `tcp_mss()` and `tcp_mssopt()` work out the MSS from the family's headers: 60
  bytes in front of the data on IPv6 (RFC 6691), 40 on IPv4. `inp_route` cannot hold an IPv6
  destination, so for IPv6 `tcp_rtlookup6()` looks the route up each time and the caller releases it;
  the link is the connection's zone for a link-local peer. The MSS is the route's path MTU, else the
  link MTU, less the headers, at most `tcp_v6mssdflt` (1220) towards a destination off the link with
  no path MTU known, and never more than the peer's MSS option, also when no route is found. It is
not rounded down to a multiple of the mbuf cluster, as 4.4BSD did (FreeBSD has dropped that, Linux
never did it): a 9000-byte link carries 8948-byte segments, not 8192. The
  syncache's SYN-ACK advertises the same for IPv6 (`tcp_mssopt6()`), and a peer that sends no MSS is
  taken to accept 1220 (RFC 9293 §3.7.1). `in6_localaddr()` counts an address on one of our prefixes
  as local, as `in_localaddr()` does for IPv4.
- **Port allocation.** `in6_pcballoclport` (IPPORT range + `in6_pcblookup` collision check) is used
  for both wildcard and explicit-address binds. An explicit `{addr, port}` bind that collides with
  an existing PCB is rejected with `EADDRINUSE` unless `SO_REUSEADDR`/`SO_REUSEPORT` is set.
- **UDP6** is a separate path (`udp6_usrreq`/`udp6_output`/`udp6_input`) reusing the shared `inpcb`.
  `if_loop.c loconfig()` configures `lo0` with `::1` (and `127.0.0.1`); `::1` is in `in6_ifaddr` so
  `ip6_input` treats it as "ours". `IPV6_V6ONLY` and `IPV6_UNICAST_HOPS` round-trip. A `sendto()`
on an unconnected socket chooses the source for that datagram only (an `IPV6_PKTINFO` source,
which wins over the bound address as RFC 3542 §6.1 says; the bound address; the asked-for
interface's address; or the route's; for a group with no interface named, the `IPV6_MULTICAST_IF`
one's), as `udp_output()` does for IPv4: the socket keeps its bound address, and only a missing port
is bound for good. An `IPV6_PKTINFO` source that is not a usable address of ours is refused with
`EADDRNOTAVAIL`; a connected socket keeps its connection's source. When the
  `IN6P_HOPLIMIT` (`IPV6_RECVHOPLIMIT`, or the RFC 2292 `IPV6_HOPLIMIT`) or `IN6P_PKTINFO`
  (`IPV6_RECVPKTINFO`) flag is set, `udp6_input` delivers the received hop limit and/or a
  `struct in6_pktinfo` (public in `<netinet/in.h>`: destination address + receiving interface index)
  as `IPPROTO_IPV6` ancillary `cmsg`s, chained via `m_next` and assembled before the headers are
  stripped (RFC 3542). `IPV6_RECVTCLASS` (`IN6P_TCLASS`) adds the traffic class (section 6.5), so
  an application sees the ECN field (QUIC, RFC 9000 section 13.4). `IPV6_TCLASS`, as a socket option
  or ancillary data on one datagram, is the traffic class UDP and raw sockets send with (-1 is 0).
- **Raw IPv6 sockets** (`raw_ip6.c`, after KAME's `raw_ip6.c`; RFC 3542 §3) have an `inpcb` on
  their own list (`rip6cb`), so the IPv6 options are the ones `ip6_ctloutput()` keeps for UDP6. The
  socket's protocol and its `ICMP6_FILTER` (level `IPPROTO_ICMPV6`, pass-all by default) live in a
  `struct rip6pcb` hung off `inp_ppcb`. `icmp6_input()` gives its handlers copies and, once they are
  done, hands every message to `rip6_input()`, which queues it to each socket of that protocol (or of
  protocol 0) whose bound and connected addresses match and whose filter passes the type. Protocols
  with no handler reach `rip6_input()` through the `IPPROTO_RAW` protosw entry. Data is queued
  without the IPv6 header or the extension headers before it, with `IPV6_PKTINFO`/`IPV6_HOPLIMIT`
  ancillary data when asked for. The Echo Request reply is written into headers of its own
  (`icmp6_echo_copy()`), because `m_copym()` shares clusters. On output the kernel computes the ICMPv6
  checksum; `IPV6_PKTINFO` and `IPV6_HOPLIMIT` may come as ancillary data, and the hop limit is
  `IPV6_HOPLIMIT`, else `IPV6_MULTICAST_HOPS` (default 1) or `IPV6_UNICAST_HOPS`, else the system
  default. For other protocols `IPV6_CHECKSUM` (RFC 3542 section 3.1; number 7, Linux's - it was 26,
`IPV6_V6ONLY`'s) gives the offset of a 16-bit checksum over the data and the pseudo-header that the
kernel fills in on output (`m_copyback()`) and checks on input, where a socket that set it does not
get a datagram whose checksum is wrong; -1 (default) is none, an odd offset is refused, and an
ICMPv6 socket cannot set it (it reads 2).
- **Control messages.** Protocols build each one with `sbcreatecontrol()` (`kern/uipc_socket2.c`,
  4.4BSD-Lite): one `cmsghdr` per mbuf, `cmsg_len` = `CMSG_LEN(size)` and the mbuf `CMSG_SPACE(size)`
  long. On LP64 `CMSG_DATA()` starts past padding after the 12-byte header, which a length of
  `sizeof(struct cmsghdr) + size` would cut from the data's end. `recvmsg()` copies the whole chain
  into the caller's buffer and reports what did not fit with `MSG_CTRUNC` in `msg_flags`. IPv4's
  `IP_RECVDSTADDR`, `IP_RECVTOS`, `IP_RECVTTL` and `IP_RECVIF` use the same helper.
- **Receive time.** A UDP socket with `SO_TIMESTAMP` gets, first in each datagram's ancillary data,
  the time the stack handed it to the socket - before it waits in the buffer, so a late
  `recvmsg()` does not move it (`sbcreatetimestamp()`, `kern/uipc_socket2.c`, from
  `udp_savecontrol()` and `udp6_append()`). `SO_TS_CLOCK` (FreeBSD's) chooses the clock, read once
  per datagram, and so the message: `SO_TS_REALTIME_MICRO`, the default, gives `SCM_TIMESTAMP`, a
  `struct timeval` from the C runtime's `timespec_get(TIME_UTC)` - the time posixc's
  `gettimeofday()` gives, the system time from 1970 in UTC by the locale's offset of that moment,
  so the stack keeps no conversion of its own; `SO_TS_MONOTONIC` gives `SCM_MONOTONIC`, a
  `struct timespec` from timer.device's `GetUpTime()`, which is posixc's `CLOCK_MONOTONIC`. A
  datagram keeps the kind it came in with. `SO_TS_REALTIME` and `SO_TS_BINTIME` are refused with
  `EOPNOTSUPP` (an AROS choice; FreeBSD has them), other values with `EINVAL`. Both options change
  at `splnet`, as the daemon reads them. `struct timeval` is two 32-bit fields on every target;
  `struct timespec` is a 32-bit `time_t` and a `long`, 8 bytes on 32-bit targets and 16 on 64-bit
  ones, so code that must read stamps across targets (an m68k program under emulation) should use
  `SCM_TIMESTAMP`.

### 6.1 Neighbour Discovery

The IPv6 ND engine (RFC 4861: NS/NA resolution, RS/RA, DAD, NUD) is multicast-based and runs over a
real link layer; it is not exercised by loopback. `nd6_nbr.c` handles NS/NA/DAD, `icmp6.c`
dispatches ICMPv6, and `in6.c` performs link-local autoconfiguration and joins the solicited-node
group via `in6_addmulti` → `S2_ADDMULTICASTADDRESS`, mapping `ff02::X` → `33:33:XX:XX:XX:XX`.
The neighbour cache (RFC 4861 section 5.1, `nd6.c`) is kept apart from the routing table, as
FreeBSD's `lltable` has kept it since 8.0: an entry (`struct llinfo_nd6`) per neighbour, and a
neighbour is an address on a link, so the key is (interface, address) - `fe80::1` on eth0 and
`fe80::1` on eth1 are two entries, each with its own link-layer address and state, and sending to
them by turns resolves neither again. The route gives the next hop and the interface; the next hop
is looked up on that interface (`nd6_nbr_lookup()`), and the prefix routes of a link are not cloned
per neighbour. The entries are in a 64-bucket hash table (chained: 256 neighbours average 3 comparisons a lookup, 1024 on four links
9) and one list the timer walks, at an `spl`
like everything in Neighbour Discovery; an entry is about 62 bytes on m68k (96 on x86_64), against
a cloned route and its state before (about 230 and 430). An interface holds `nd6_maxnbrs` (256) at
most (those past `ND6_MAXIFS`, with no ND state of their own, share one such count): when it is full, an entry not yet resolved (NOSTATE) or else the STALE one unused longest,
without packets waiting and not set by hand, is taken over; with none, the new neighbour fails with
`ENOBUFS` - an entry waiting for its address to be resolved (INCOMPLETE, with packets queued) is
never given up. One of the interface's own addresses is a neighbour reachable for good, at the
interface's link-layer address (FreeBSD's `LLE_IFADDR`; a router that is one of our addresses is
reachable), made when first looked up and deleted with the address. An entry set by hand or ours
keeps its address and state; a Neighbor Advertisement for it is heeded only for its Router flag.
An entry is deleted when resolution or unreachability detection fails (sections
7.2.2, 7.3.3), when it has been STALE and unused for a day, and with its interface - removed
(`nd6_ifdetach()`) or its link lost (`sana_linkdown()`: a new network when it comes back). The counts
are in `nd6stat` (`nd6s_nbr_reused`, `nd6s_nbr_full`, `nd6s_nbr_nomem`).

The cache is managed as on BSD: a routing socket message with `RTF_LLINFO` about an IPv6 address is
about the neighbour cache (FreeBSD's `lla_rt_output()`): `RTM_ADD` with a link-layer gateway sets a
neighbour by hand (`ndp -s`: static, REACHABLE for good, left alone by Neighbour Discovery),
`RTM_DELETE` deletes an entry, `RTM_GET` reads it; the interface is the gateway's `sdl_index`, else
`rtm_index`, else the address's zone. Without `RTF_LLINFO` a message is about routes, as before.
`GetRouteInfo(AF_INET6, RTF_LLINFO)` lists the entries as the rows of cloned neighbour routes were
(`RTF_UP | RTF_HOST | RTF_LLINFO`, the link-layer address as a `sockaddr_dl` naming the interface,
the interface index, the expiry time; a link-local address with its zone), one row per (interface,
address), so `ip -6 neigh` reads them as before; the route listing (`netstat -r`) has no neighbour
clones any more, as on FreeBSD (`cunit-net-nd6cache`).
Neighbor Solicitations follow RFC 4861 §7.2.2 and §7.3.3 (`nd6_solicit()`): to resolve an address
they go to its solicited-node group, to probe a neighbour in PROBE to the neighbour itself, at the
link-layer address cached; at most three, a RetransTimer apart (the interface's, from Router
Advertisements, 1 s by default), counted in `nd6_timer()`'s half-second ticks (`ln_ntick`). The
packets waiting meanwhile are queued, not answered with solicitations of their own.

A route through a router (`RTF_GATEWAY`) is not a neighbour: `nd6_rtrequest()` leaves it alone and
its gateway stays the router's IPv6 address. When a packet follows it, `nd6_resolve()` resolves the
router through the router's own neighbour entry on the route's interface (`nd6_nbr_lookup()`), as
KAME's `nd6_output()` does, so one entry serves every route through that router and its Neighbor
Advertisements update the state in use. The default router learned from Router Advertisements is
installed as `::/0` with an all-zero netmask, like a `GW6` default from the interface database; a
route to `::` without a netmask would be a host route, which the routing table refuses.

Router Advertisements are processed as by an RFC 4191 type C host. Each default router keeps its
preference (high, medium, low; the reserved value counts as medium) and the default route goes
through the most preferred of those that have not expired and are reachable or probably reachable -
their neighbour entry past INCOMPLETE (RFC 4861 §6.3.6, RFC 4191 §3.2) - the one heard first among
equals (`defrouter_choose()`). With none known reachable, the one in use stays, or the most preferred
is taken; when neighbour unreachability detection gives up on the one in use, the next one in the
list is (round robin, `defrouter_unreachable()`). A more preferred router passed over is probed with
a Neighbor Solicitation once a minute at most (RFC 4191 §3.5, `nd6_probe()`), and its answer
(`defrouter_reachable()`) brings the default route back to it. A router whose Neighbor Advertisement clears the
Router flag leaves the list, with the routes through it, its Route Information routes among them
(RFC 4861 §7.2.5, `defrouter_notrouter()`, as FreeBSD's `defrouter_del()` flushes them). A Route
Information Option installs a route to its prefix through the advertising router, on the interface
it was heard on, one entry per (prefix, router) with its own lifetime and preference: the most
preferred router for a prefix gets the route, and between prefixes the routing table's longest match
decides. An option with the reserved preference, a length that does not fit its prefix length, or a
link-local or multicast prefix is ignored; a `::/0` option overrides the router lifetime and
preference of its RA. This is how a host learns the route to a Thread mesh behind a border router
that is not its default router.

Every new unicast address, not only the link-local, is tentative until duplicate address detection
finishes (RFC 4862 §5.4): `in6_if_up()` starts it for the link-local and `in6_control()` for an
address added with `SIOCAIFADDR_IN6` - SLAAC, temporary or configured by hand - on an interface that
can multicast. The first Router Solicitation follows the link-local's DAD; later addresses do not
send another. `net.inet6.ip6.dad_count` (KAME's; RFC 4862 DupAddrDetectTransmits) is the number
of Neighbor Solicitations DAD sends, 1, taken when an address's DAD starts; 0 to 10, and 0 turns DAD
off: a new address is usable at once and announced as one that passed (the link-local then followed
by the Router Solicitation). An address's `IN6_IFF_*` flags are kept in `ia6_ifaflags`, apart from the generic
`ifa_flags` (`ia6_flags`) where `IFA_ROUTE` records the prefix route `in6_ifscrub()` removes with
the address. Applications read them with `SIOCGIFAFLAG_IN6` (KAME; `ifru_flags6`, `EADDRNOTAVAIL` for
an address the interface does not have). When DAD ends, passed or duplicated, the address is
announced again as when it was added (`nd6_dad_announce()`: `RTM_NEWADDR` and the
`SBTC_SIG_ADDRESS_CHANGE_MASK` signal), after its flags have changed, so a program woken by it finds
it usable or `IN6_IFF_DUPLICATED`. The stack task does not wait to send that signal
(`api_sendaddrchange()`): a task opening or closing the library may hold the list it walks and wait
for the stack; the signal then goes from the next slow tick of the core (§3.1). A prefix gets one temporary address (RFC 4941) at a time: another is made when a Router
Advertisement repeats the prefix after the current one is deprecated.

A prefix is on-link on the link it is advertised on: the prefix list has an entry per (prefix,
interface) (`nd6_prefix_lookup()`), each with the lifetimes heard on its link, as in KAME. The
routing table holds one route for a prefix: it is put on its entry's interface (`nd6_prefix_onlink()`;
with a link-local gateway `rtrequest()` would take whichever interface registered fe80::/64 first),
and when that entry ends - expired, or its interface gone - another interface's entry for the
prefix gets it (`nd6_prefix_drop()`).

An address SLAAC makes lives by its prefix's lifetimes (RFC 4862 §5.5.3, §5.5.4): each Router
Advertisement for the prefix renews them (`nd6_slaac_lifetimes()`), but one that would cut the valid
lifetime below two hours brings it down to two hours at most, so a forged advertisement cannot take
the address away; a preferred lifetime of 0 deprecates it. `in6_tmpaddrtimer()` deprecates SLAAC and
temporary addresses at the end of their preferred lifetime and removes them at the end of the valid
one. An option whose preferred lifetime exceeds its valid one is ignored (§5.5.3 (c)). An address
deleted by hand comes back with the next advertisement.

The flags of a Neighbor Advertisement are used as they are on the wire: `ND_NA_FLAG_*` are in
network byte order (KAME's `<netinet/icmp6.h>`), so `nd6_na_input()` and `nd6_na_output()` neither
swap them nor need to.

A Redirect (`nd6_redirect_input()`) is taken only as RFC 4861 §8.1 says: from a link-local address
with hop limit 255, code 0, at least 40 octets, options that parse, a target that is link-local or
the destination itself - and from the router that is the first hop to the destination now, the
gateway of the route the table uses for it on that interface, so that another node on the link,
router or not, cannot draw the traffic away. It then routes the destination through the target
(a host route, replacing one an earlier Redirect made, `RTF_DYNAMIC`; a host route set by hand is left
as it is, as in FreeBSD). A router ignores Redirects.

The DNS options of a Router Advertisement (RFC 8106) give the resolver servers and search domains:
the addresses of an RDNSS option and the domains of a DNSSL option go into the dynamic database
(`ndb_ra_server()`, `ndb_ra_domain()`), tagged with the interface and with when they end. Each
advertisement renews them, a lifetime of 0 ends them at once, `ndb_ra_timer()` (from `nd6_timer()`)
drops them when it is up, and taking the interface down drops them with its DNS= servers
(`ifnet_clear_dns()`). At most three of each are kept per interface; a new one replaces the one that
ends soonest (§5.3.1). An option that does not parse is ignored whole. A link-local server is asked on
the interface it was heard on (its zone; see 6.6). The static `NAMESERVER` and `DOMAIN` entries are never
touched and come first; a DHCP client's update (`ClearDynNameServ()`, `ClearDynDomain()`) replaces
only what DHCP gave, not what an interface or a router did. The stack task only attempts the
database's lock for them (`AttemptSemaphore()`): an application may hold it from `ClearDynNameServ()`
to `EndDynNameServ()` for as long as it likes, and an option heard meanwhile is taken from the next
advertisement, as `ndb_ra_timer()` takes the expiries on its next tick. What the stack task must change in it
without the lock - an interface's `DNS=` servers, its entries as it goes down or away, everything
for a reload - is queued and applied in order by the next holder before its own change
(`ndb_ops_locked()`: the application's own next call, or `ndb_ra_timer()` within a tick). The
entries name their interface by index (`nsn_OwnerIndex`, `dn_OwnerIndex`), which is never reused,
so those of an interface already gone cannot dangle meanwhile.

Every time Neighbour Discovery keeps in seconds - when a neighbour's state ends, a default router's
and a prefix's lifetimes, a route from a Route Information Option, the lifetimes of SLAAC and
temporary addresses, the DAD and Router Solicitation timers, the servers and domains of RA options -
is on the monotonic clock, timer.device's `GetUpTime()` (posixc's `CLOCK_MONOTONIC`), as FreeBSD's
are on `time_uptime`. Setting the system time, by hand or from the network, ends none of them early
and stretches none: with `GetSysTime()` a clock set a day forward took every SLAAC address, RIO route
and RDNSS server away at the next tick, and one set back kept them a day too long
(`cunit-net-clockstep`).

An in-place reload deletes every address of every interface, the link-local included, and forgets
the routers and prefixes heard on it (`nd6_purge_routers()`, `nd6_purge_prefixes()`). For an
interface that stays up and running, `addifent()` then makes the link-local again with `in6_if_up()`,
as when the interface comes up: DAD, then a Router Solicitation, whose answer brings back the default
route and the SLAAC addresses.

While a neighbour's link-layer address is being resolved, the packets for it are queued on its
cache entry (`ln_hold`, chained through `m_nextpkt`): up to `ND6_MAXQUEUELEN` (16), the oldest
dropped first, all sent in order when the Neighbor Advertisement comes (RFC 4861 section 7.2.2). A
single slot would keep only the last fragment of a datagram fragmented on its way out. When the
resolution fails, each queued packet gets an ICMPv6 Destination Unreachable, address unreachable
(the section says MUST); it comes back to the socket that sent the packet, so a connected one
learns the neighbour is not there.

### 6.2 Multicast Listener Discovery (MLD)

`mld6.c` is the host side of MLD. `in6_addmulti`/`in6_delmulti` maintain the `in6_multihead` list
and drive the reports. **MLDv1** (RFC 2710) answers Listener Queries with delayed Listener Reports
and sends Done on leaving, with report suppression and the `ff02::1` exemption. **MLDv2** (RFC 3810)
is layered on top: a Query is recognised as v2 by its length (an MLDv1 Query is exactly
`struct mld_hdr`), the floating-point Maximum Response Code is decoded, and the pending response is
flagged so timer expiry emits an ICMPv6 type-143 Report — a single `MODE_IS_EXCLUDE` record with no
sources (equivalent to a plain membership) sent to `ff02::16`. A v1 querier still receives v1
Reports. Per-source filtering is not tracked. Every MLD message (v1 and v2) is emitted with a
Hop-by-Hop Options header carrying the Router Alert option (RFC 2711, `mld6_prepend_ra`) so that
on-link multicast routers intercept it. MLD reports and done messages carry the interface's
link-local address as their source (RFC 3810 section 5, RFC 2710 section 3), whatever the group's
scope.

Every `in6_multihead` entry is reference counted, and each reference has one owner that releases it:

- **The interface** owns its membership of the all-nodes group `ff02::1` (RFC 4291 §2.8), joined
  once by `in6_join_allnodes()` from `in6_if_up()` and released by `in6_ifdetach()`.
- **An address** owns its solicited-node group `ff02::1:ffXX:XXXX` (RFC 4861 §7.2.1), joined by
  `in6_ifinit()` for every address - link-local, SLAAC, temporary or configured by hand - and left by
  `in6_purgeaddr()`. The reference is kept in `struct in6_ifaddr_priv` (`netinet6/in6_var.h`), the
  stack's own record around the public `struct in6_ifaddr`. Addresses whose last 24 bits agree share
  the group.
- **A socket** owns what it joined with `IPV6_JOIN_GROUP`; `IPV6_LEAVE_GROUP` releases one, and
  `ip6_freemoptions()` releases the rest when the socket is detached (`in_pcbdetach()`).

Interfaces without `IFF_MULTICAST` join nothing. When an interface goes away for good (`if_detach()`),
`in6_ifdetach()` releases the all-nodes membership and cuts the sockets' entries loose from it; they
are freed when their sockets drop them, and `in6_delmulti()` tells nobody about an entry without an
interface. The IPv4 side follows the same rules (`in_join_allhosts()`, `ip_freemoptions()`,
`in_ifdetach()`).

A group datagram is delivered on the same terms as for IPv4. `ip6_input()` accepts it only if the
receiving interface is a member (`IN6_LOOKUP_MULTI()`), which covers the all-nodes and solicited-node
groups as well; this host does not forward multicast. `udp6_input()` then gives a copy to every IPv6
socket whose port, bound address, peer and `SO_BINDTODEVICE` interface match - it stops early at a
socket that does not share its port - without filtering by the socket's own memberships, as
`udp_input()` does. A datagram this host sends to a group it is a member of on the outgoing interface
is looped back to its local members by `ip6_mloopback()` unless the sender turned
`IPV6_MULTICAST_LOOP` off; the stack's own ND and MLD messages pass zeroed options and are never
looped back.

### 6.3 Path MTU Discovery (RFC 8201)

IPv6 routers never fragment, so an oversized datagram is dropped and reported with ICMPv6 Packet Too
Big. `icmp6_input` handles that type by reading the reported next-hop MTU and the quoted packet's
destination (copied out of the packed headers into aligned locals for strict-alignment targets) and
calling `icmp6_update_pmtu`, which records the MTU on the destination's route
(`rt_rmx.rmx_mtu`, clamped to `IPV6_MMTU`, lowered only). `ip6_output` caps each datagram at the
route's discovered PMTU (never above the link MTU), so subsequent traffic fits the bottleneck link
instead of being black-holed, and a new TCP connection takes its MSS from it (`tcp_mss`).

A TCP connection under way is told too (RFC 8201 section 5.2), so that it sends smaller segments
rather than fragments: `icmp6_notify_error()` passes the Packet Too Big to `tcp6_ctlinput()` as
`PRC_MSGSIZE`, with the MTU and the quoted segment's sequence number in the `ip6ctlparam`. When that
segment is still unacknowledged - anything else is old, or forged by someone who does not see the
connection (RFC 5927 section 7.2) - `tcp_mtudisc6()` lowers `t_maxopd`/`t_maxseg` as `tcp_mss`
would for that MTU and resends from `snd_una`, as FreeBSD's `tcp_mtudisc()`. A UDP datagram is
fragmented to the path MTU, unless the application does its own path MTU discovery (QUIC, RFC 9000
section 14; RFC 8899) with the RFC 3542 section 11 options, as KAME and FreeBSD have them:

- `IPV6_USE_MIN_MTU`: -1 (the default) sends multicast at 1280 bytes a packet and unicast at the
  path MTU, 0 everything at the path MTU, 1 everything at 1280. `IPV6_DONTFRAG`: never fragment.
  The datagram leaves whole even above the path MTU - an application probing for a larger one - and
  is refused with `EMSGSIZE` only above the link's MTU. Both are socket options and ancillary data
  on one datagram (UDP and raw sockets; `ip6_outflags()` turns them into `ip6_output()` flags).
- `IPV6_RECVPATHMTU`: a Packet Too Big about a datagram the socket sent (its port, and its address
  if bound, and its peer if connected), or a datagram refused with `IPV6_DONTFRAG`, gives the socket
  an `IPV6_PATHMTU` message: no data, a `struct ip6_mtuinfo` with the destination and the MTU
  (`ip6_notify_pmtu()`, from `udp6_ctlinput()`).
- `IPV6_PATHMTU` (get): the path MTU to a connected socket's peer, as `ip6_output()` would find it
  (`ip6_pathmtu()`).

An ICMPv6 error about a link-scope destination carries the interface it came in on as the
destination's zone (`sin6_scope_id`), so a socket bound to another interface is not told.

That route is the destination's own. The table only has a shared route for most destinations - the
router's (a prefix, or `::/0`) for one behind a router, the link's prefix for one on the link, whose
neighbour is in the neighbour cache, not a route (§6.1) - so, as KAME's `icmp6_mtudisc_clone()` does,
a host route is added for the destination (`RTF_HOST | RTF_DYNAMIC`, the shared route's metrics) and
the MTU put on that: through the same router (`RTF_GATEWAY`), or on the link's interface. The table
holds `fe80::/64` once and keys a host route by address alone, so a link-local destination's is put on
the interface the Packet Too Big came in by (its zone) and used only there (`ip6_output()`,
`ip6_pathmtu()`); a report about the same address from another link is not recorded meanwhile. A lowered MTU is kept 10 minutes (`rmx_expire`
says when), then the larger one is tried again (RFC 8201 section 4): `rt_pmtu_timer()` (from
`ip_slowtimo()`) deletes a host route added for it and gives any other route its previous MTU back.
The routes are held, with a reference, in a table of 32 (`pmtu_routes[]`, `net/route.c`, shared with
IPv4 - §7); when it is full the one closest to expiring gives way.

A route's `rmx_expire` is kept on the monotonic clock (`GetUpTime()`), as FreeBSD keeps it on
`time_uptime`, so setting the system time does not give a path MTU back early or keep it longer. The
routing socket (`RTM_GET`, the `NET_RT_DUMP` sysctl, `RTV_EXPIRE` in `RTM_ADD`/`RTM_CHANGE`) and
`GetRouteInfo()` give and take it as BSD does, as a time of day: seconds since 1970 in UTC, what
`time()` returns (`rt_expire_out()`, `rt_expire_in()`); `ip route` shows what is left of it.

The other ICMPv6 errors (Destination Unreachable, Time Exceeded, Parameter Problem) go to the
upper-layer protocol of the packet they quote, as in KAME: `icmp6_notify_error()` copies out the
quoted IPv6 header and ports and calls that protocol's `pr_ctlinput` (`udp6_ctlinput`,
`tcp6_ctlinput`) with the quoted destination as a `sockaddr_in6` and the source and ports in a
`struct ip6ctlparam`. `in6_pcbnotify()` then passes the error to the IPv6 sockets connected to that
destination from that port, as `in_pcbnotify()` does for IPv4: a connected UDP socket gets
`ECONNREFUSED` for a Port Unreachable, and TCP keeps it as a soft error. They were once passed to
`pfctlinput()` with no address, which reached the IPv4 handlers of every protocol, and
`in_pcbnotify()` dereferenced the missing address: any ICMPv6 error took the stack down.

On the sending side, a unicast UDP datagram for a port with no socket gets a Destination
Unreachable, port unreachable (RFC 4443 §3.1), as `udp_input()` gives the IPv4 one. `icmp6_error()`
sends no error about a packet to a group or from the unspecified or a multicast address (§2.4 (e)),
and sends it from the address the offending packet was sent to when that is one of ours (§2.2 (a);
for a link-local one, on the interface it came in on), else from an address on that interface.

### 6.4 Extension-header processing (RFC 8200)

The `ip6_input` header-skip loop enforces conformant handling of options and routing headers.
Hop-by-Hop and Destination Options headers are pulled up in full and their TLV options walked:
Pad1/PadN are recognised and skipped, and any unrecognised option is acted on by its two high-order
type bits — `00` skip, `01` discard, `10` discard and send ICMPv6 Parameter Problem, `11` as `10`
but suppressed when the destination is multicast. The Routing header is handled by Segments Left:
zero means skip to the next header, non-zero means the routing type is unrecognised, so the packet is
discarded with Parameter Problem pointing at the Routing Type field. Header lengths are validated
against the packet bounds before use, and the running header count remains capped.

### 6.5 6in4 (SIT) tunnel — IPv6 over IPv4

A `gif`/`stf`-style pseudo-interface (`net/if_stf.c`, `net/if_stf.h`) carries IPv6 over an IPv4 link
by RFC 4213 encapsulation (IPv6-in-IPv4, IP protocol 41) — e.g. a Hurricane Electric 6in4 tunnel. It
is **deviceless**: rather than binding a SANA-II device it reuses the existing IPv4 stack for the
outer transport (routing, ARP, source selection), so it works over whatever IPv4 interface reaches
the tunnel server.

- **Interface.** `stf_make()` allocates a `struct stf_softc` (a `struct ifnet` first, plus the outer
  IPv4 endpoints and TTL) and `if_attach`es it as an `IFF_POINTOPOINT` interface with
  `if_mtu = 1480` (1500 − 20), `if_type = IFT_TUNNEL`, `if_output = stf_output`. Interfaces are kept
  on a private list for input demux. It is created from the interfaces DB, not by `OpenDevice`.
- **Output (encapsulation).** `stf_output` receives the IPv6 datagram from `ip6_output` (routed to
  the tunnel via the `::/0` / peer route), `M_PREPEND`s a `struct ip` (`ip_p = IPPROTO_IPV6` (41),
  the tunnel endpoints, TTL, `ip_len` in host order), and calls `ip_output()` — which fills the
  remaining header fields, computes the checksum, and routes the outer packet over the real IPv4
  interface (mirrors `rip_output`). The outer source is the configured local endpoint, or, when left
  unset (`ip_src == INADDR_ANY`), auto-selected by `ip_output` from the egress interface — correct
  behind NAT and with DHCP. A per-softc re-entrancy guard drops the packet if the outer route would
  loop back into the tunnel.
- **Input (decapsulation).** A protocol-41 entry in `inetsw[]` (`netinet/in_proto.c`) makes `ipintr`
  dispatch an inbound IPv4 proto-41 packet to `stf_input`, which matches the tunnel by its **remote
  endpoint** (the outer source), strips the outer IPv4 header (`m_adj`), sets `rcvif`, and enqueues
  the inner datagram on `ip6intrq` + `schednetisr(NETISR_IPV6)` — the same input path a SANA-II IPv6
  read uses. Matching on the remote source only (not the local destination) keeps decapsulation
  working when the outer destination has been rewritten by NAT.
- **Addressing/routing.** The tunnel address and the peer (the gateway, typically `…::1`) are set via
  the normal `SIOCAIFADDR_IN6` path. `in6.c` was extended to honour the point-to-point destination
  (`ifra_dstaddr`) so `in6_ifinit` installs the peer host route — a POINTOPOINT interface previously
  got no route at all — and `addifent()` writes the `::/0` default with a proper `::/0` netmask.
- **Configuration.** One interfaces-DB line, e.g.
  `sit0 TUNNEL TDST=<remote-v4> TTL=255 IP6=<local-v6> PREFIXLEN=64 GW6=<peer-v6> UP`
  (`TSRC=<local-v4>` optional — omit to auto-source). The `TUNNEL` keyword makes `DEVICE` optional;
  `addifent()` (`kern/amiga_netdb.c`) then creates the pseudo-interface instead of opening a device.
  Behind NAT the router must forward inbound protocol 41 to the AROS host (double-NAT cannot work).

### 6.6 Scoped link-local and multicast output

With more than one interface, link-local (`fe80::/64`) and multicast IPv6 output no longer follow the
single shared `fe80::/64` route: the egress link is taken from the one the caller names — a
`sin6_scope_id` on the destination, an `IPV6_PKTINFO` ancillary interface index, or the interface the
chosen source address lives on — so a link-local send leaves the correct link on a multi-homed host.
`HOST` database entries may also carry an IPv6 address. A route through a link-local router takes
the interface the router's zone names (`ifa_ifwithroute()`: `route add -inet6 2001:db8::/64
fe80::1%eth1` goes by eth1), not the one whose `fe80::/64` the address matches first; with no zone,
that one is still taken.

A link-scope address (`fe80::/10`, `ff01::/16`, `ff02::/16`) names a link only together with its zone
(RFC 4007), the interface index in `sin6_scope_id`; the zone is never embedded in the address. A
socket's zone is `inp_boundif`, the interface `SO_BINDTODEVICE` also sets (on IPv6 sockets as on
IPv4 ones; `ENXIO` for an interface no one has, an empty name removes it). A `sendto()` to a
link-scope destination with no zone goes to the socket's zone, and one with another zone is refused
with `EINVAL`, as for `connect()`. A socket bound to an interface only hears what arrives there,
unicast (`in6_pcblookup()` given the receiving interface) as multicast, a TCP listener of either
family as UDP (`tcp_input()`: for IPv4, `tcp_boundif_pcb()` when the lookup found one bound
elsewhere). When an interface goes
away (`if_detach()`), no socket goes on naming its `struct ifnet`: one bound to it, either family,
is left bound to it gone (`INP_BOUNDGONE`, `in_pcbifgone()`) - what it sends fails with `ENXIO`, it
hears nothing, until it is bound again - a TCP connection on it is closed with `ENXIO`, without a
reset (`tcp_ifgone()`), and an `IP_MULTICAST_IF`/`IPV6_MULTICAST_IF` naming it is forgotten. `in6_pcbbind()` accepts
only one of our addresses (or a group, or `::`), a link-scope one only in its zone, and sets the
socket's zone; `in6_pcbconnect()` takes the zone from the peer's `sin6_scope_id` (`ENXIO` if no
interface has that index, `EINVAL` if the socket is in another zone) and picks the source on that
link. A group with no zone is reached by the `IPV6_MULTICAST_IF` interface, as each datagram to it
is, so a socket connected to it takes its source there (without being bound to it). Otherwise,
without a zone, the routing table picks the link, as RFC 4007 section 6 allows for a default zone;
for a group datagram with neither a zone nor `IPV6_MULTICAST_IF`, `ip6_output()` takes the link its
source address is on, or else the first interface that is up.
`getsockname()`/`getpeername()`/`accept()` report the zone of link-scope addresses (for an
accepted connection, the link its link-local address is on), and `recvfrom()` the link a link-scope
source arrived on. A packet sent to one of our own link-local addresses is looped back through
`lo0` but received on the interface the address belongs to, as KAME's `origifp` does, so the zone
and `IPV6_PKTINFO` name that link.

Among an interface's usable addresses (not tentative or duplicated), `in6_ifawithifp()` picks the
source by RFC 6724 section 5 rules 1, 2, 3, 6, 7 and 8: the destination itself, if it is one of
them; the smaller of two scopes unless it is smaller than the destination's (a link-scope
destination gets the link-local, a global one a global address); a preferred address over a
deprecated one; one whose label in the default policy table (section 2.1) is the destination's (a
ULA destination gets the ULA, a global one a global address rather than the ULA); a temporary
address over a public one; then the one with the longest prefix in common with the destination,
counted no further than the source's own prefix. Without rules 6 and 8, of two global-scope
addresses the first on the list won, whatever the destination.

---

## 7. IPv4, ICMP, and UDP

- **IPv4** (`ip_input.c`/`ip_output.c`) provides input demux, forwarding, fragmentation and
  reassembly, and options handling. Incoming fragments are held on a reassembly queue
  (`struct ipq`, bounded by `maxnipq`) and linked through separately allocated `struct ipqent`
  nodes — the fragment chain is kept out of the packet rather than overlaid on the IP header, so it
  is correct on 64-bit targets and a received fragment can no longer crash the stack (§10).
- **Roadshow interface calls.** `ObtainInterfaceList()` gives one node per interface, its name
  (`eth0`, `lo0`) in `ln_Name`, freed with `ReleaseInterfaceList()`. `QueryInterfaceTagList()` fills
  `IFQ_Address`, `IFQ_DestinationAddress`, `IFQ_BroadcastAddress` and `IFQ_NetMask` with a
  `struct sockaddr_in` from the interface's first IPv4 address, as the `SIOCGIF*` ioctls give them.
- **Forwarding** (`in_canforward()`, `netinet/in.c`, also Roadshow's `In_CanForward()`): network 0,
  the loopback network 127, multicast and class E (224/3) and link-local 169.254/16 (RFC 3927
  section 2.7) are never forwarded or redirected to; any other unicast destination may be.
- **ICMP** (`ip_icmp.c`) generates and processes error and informational messages. Error generation
  is rate-limited by a token bucket (`icmp_ratelimit`): a burst of 10 tokens refills at 5 tokens per
  500 ms slow-tick, keyed off the `tcp_now` clock; suppressed errors are counted in
  `icmpstat.icps_ratelimit`, bounding ICMP error amplification.
- **Path MTU discovery** (RFC 1191). TCP sends with DF set (`tcp_do_pmtud`, in `tcp_output` and the
  syncache's SYN-ACK). An ICMP "fragmentation needed" gives the next hop's MTU; an older router gives
  0, and the next plateau below the quoted datagram's length is taken (section 7). It is never below
  552 (`IP_PMTU_MIN`, as Linux), so a forged message cannot shrink packets further. `icmp_mtudisc()`
  puts it on the destination's own route through `rt_pmtu_update()`, as for IPv6 (§6.3: a host route
  through the router, given back after 10 minutes), and `ip_output` sizes packets by the route's MTU.
  `tcp_ctlinput` (`PRC_MSGSIZE`) lowers the MSS of the connection the quoted segment belongs to,
  when that segment is still unacknowledged (RFC 5927 section 7.2), with `tcp_mtudisc()`, shared with
  IPv6; and when `ip_output` refuses a segment larger than the route's MTU (`EMSGSIZE`),
  `tcp_output` does the same from the route. UDP ignores `PRC_MSGSIZE`; a socket with `IP_DONTFRAG`
  (FreeBSD's number) sends with DF, so `ip_output` refuses a datagram above the path MTU with
  `EMSGSIZE` instead of fragmenting it.
  Where the ICMP never comes, the retransmission timer finds the black hole (§5.3). Sysctl
  `net.inet.tcp.pmtud` turns DF off.
- **UDP** (`udp_usrreq.c`) is the standard datagram path over the shared `udb` table. The default
  UDP receive buffer (`udp_recvspace`, 256 datagrams) and the IP input queue depth
  (`ipqmaxlen = 4·IFQ_MAXLEN`, `ip_input.c`) are sized to absorb short high-rate receive bursts
  before the owning task drains them, rather than dropping at the ~40-datagram default. The stack task
runs the protocols after every 32 replies it takes from the interfaces (`sana_poll()`, as Linux
NAPI's budget): each read reply posts its request again at once, so while a device kept answering
the loop would only queue packets, and a burst overflowed the IP input queue. Run in batches the
protocols keep up, and a device with no read request posted holds what follows. `SO_BINDTODEVICE`
  pins a UDP socket to one interface, so a limited broadcast (`255.255.255.255`) or a reply can be
  directed out a chosen link even on a multi-homed host with no default route. A datagram carries
  the ancillary data its socket asked for - `IP_RECVDSTADDR`, `IP_RECVTOS` (FreeBSD's: the TOS
  byte, so the ECN field) and `IP_RECVTTL` (FreeBSD's: `cmsg_type` `IP_RECVTTL`, the TTL the
  datagram arrived with in one byte - not Linux's `IP_TTL` and int; an mDNS responder checks it is
  255, RFC 6762 section 11) - whether it was sent to one address or to a group or broadcast address
  (`udp_savecontrol()`, from the header as it arrived) - and `IP_RECVIF` (FreeBSD's: the interface
  it came in by, as that interface's `sockaddr_dl` - index, name and hardware address - so that one
  socket bound to `INADDR_ANY` serves every link, as `IPV6_PKTINFO` lets an IPv6 one; raw sockets
  too). `IP_PKTINFO` (Linux's `struct in_pktinfo`, with an AROS number, 100: Linux's 8 is
  `IP_RETOPTS` here and NetBSD's 25/26 are the source-specific multicast options;
  `IP_RECVPKTINFO` is the same option) gives the same facts as Linux does: the interface index,
  the header's destination (`ipi_addr`: a group, a broadcast, or ours) and the address a reply
  would come from (`ipi_spec_dst`: that destination when it is ours, else a ready address of the
  interface it came in by) - `in_savecontrol()` writes all three messages from the same
  information. Sent as ancillary data on a UDP or raw datagram, `IP_PKTINFO` names the interface
  it leaves by - the packet leaves there, as for a socket bound to it (`IP_BOUNDIF`), whatever the
  routing table or `IP_MULTICAST_IF` say - and its source, which must be an address of ours that
  is ready (else `EADDRNOTAVAIL`) and wins over the bound address as `IPV6_PKTINFO`'s does; a
  connected socket keeps its connection's source; with no source named, the interface's ready
  address on the destination's network is taken. An interface that does not exist is `ENXIO`,
  another than the one the socket is bound to `EINVAL`. With it one socket bound to `INADDR_ANY`
  answers on the link a question came in by, from the address asked about, as a multi-link mDNS
  responder must (RFC 6762 section 15.2; with two IPv4 link-local links, 169.254/16 is routed by
  one of them only, RFC 3927 section 3.2). `IP_TOS` as ancillary data (a byte, or an int as
  Linux takes it) sets the TOS byte of one datagram.
- **IPv4 multicast** (built under `-DENABLE_MULTICAST`) provides host-side group membership,
  mirroring the IPv6 path. `in_addmulti`/`in_delmulti` (`in.c`) maintain the reference-counted
  `in_multihead` list and program the NIC hardware filter over SANA-II (RFC 1112 class-D →
  `01:00:5e:XX:XX:XX`, `S2_ADD/DELMULTICASTADDRESS`). `igmp.c` is the IGMPv2 host (RFC 2236):
  unsolicited Reports on join, jittered responses to general/group-specific Queries, report
  suppression, Leave on last-reporter drop, and a Router Alert (RFC 2113) option on output; it is
  wired into `inetsw` as `IPPROTO_IGMP` with fast/slow timers. There is no querier/router role and
  no multicast routing.

---

## 8. Checksums

The Internet checksum has two implementations selected by CPU at build time (mmakefile `ifeq` on
`AROS_TARGET_CPU`):

- **x86_64:** SSE2-optimised (`in_cksum_sse2.c`, `in6_cksum_sse2.c`) — a vectorised ones-complement
  sum with explicit inter-mbuf odd-byte handling. On x86_64 this is the only implementation built.
- **aarch64:** NEON-optimised (`in_cksum_neon.c`, `in6_cksum_neon.c`).
- **All other architectures** (including m68k): the portable `in_cksum.c` / `in6_cksum.c`.

Both variants produce identical results across even, odd-length, odd-start-address, and multi-mbuf
inputs. Because `struct ip6_hdr` is packed, `in6_cksum` copies `ip6_src`/`ip6_dst` into aligned
locals before summing rather than reading them through a `u_int16_t *` taken from the header.

---

## 9. Routing and link layer

- **Routing** uses the classic BSD radix tree (`radix.c`) with `route.c` (`rtalloc`/`rtrequest`/
  `rtfree` reference counting) and the `PF_ROUTE` socket interface (`rtsock.c`).
- **Interfaces** are managed in `if.c`; `if_loop.c` provides the loopback `lo0`. Its MTU follows the
  memory free when the stack starts: 16384, as on the BSDs, with 16 MB or more free (the amount TCP's
  buffer autosizing asks for), else 1536, where a segment fits one cluster. `SIOCSIFMTU` sets it
  from 1280 up to that value.
- **The MSS a connection request is answered with** is what the MTU of the route to the peer leaves
  behind the headers (RFC 6691), for IPv4 as for IPv6 and as a connection this side opens announces
  it (`in_synmtu()`, `tcp_mssopt()`). IPv4 once answered with its default (1460) whatever the
  route: on a link of a larger MTU - a jumbo network, the loopback - the peer then sent 1460-byte
  segments while this side sent full-sized ones, and with the two ends apart like that the reader's
  window updates, timed by its own segment size, no longer released the writer's last short segment.
- **Link layer** is SANA-II. `if_sana.c` binds each configured interface to a SANA-II device
  (`OpenDevice`, `S2_DEVICEQUERY`/`S2_GETSTATIONADDRESS`, buffer-management callbacks), maps
  SANA-II wire types to RFC 1573 interface types, and drives TX/RX. The interface MTU is taken from
  the device's `S2_DEVICEQUERY` rather than assumed to be 1500, so a jumbo-capable driver (tested to
  9000) is used at its advertised size. It can be changed at runtime with `SIOCSIFMTU`
  (`sana_ioctl`, bounded below by 1280 and above by that device maximum, since the driver's frame
  buffers were sized at init). Oversize sends are rejected with `S2ERR_MTU_EXCEEDED`, and
  the mbuf cap is grown for the MTU (§3.3). Transmit is **decoupled** from the caller: instead of
  issuing a SANA-II write inline, `sana_output` enqueues the packet on `if_snd` and `sana_start`
  feeds queued packets into the pool of write requests as earlier ones complete, so a burst of sends
  cannot drain the request or cluster pool and wedge the interface. Receive keeps its requests
  through a memory shortage: a read that comes back when no new buffer can be had gives the packet's
  own buffer back to the driver and drops the packet (`if_iqdrops`), as a BSD driver recycles a
  receive buffer rather than lose the slot, and a request that still cannot be sent is sent again
  from the interface's watchdog every second (`if_slowtimo()`), as OpenBSD's `rx_refill` does. An
  interface that lost its reads would otherwise stay deaf, even to the packets that would end the
  shortage. `sana2arp.c` implements IPv4
  ARP with a **per-interface** ARP table (each `sana_softc` has its own `ss_arp_table` under
  `ARPTAB_LOCK`). While an address is resolved, up to `ARP_MAXHOLD` (16) packets are queued on its
  entry (`at_hold`, chained through `m_nextpkt`, oldest dropped first) and all are sent when the reply
  comes, so the fragments of a datagram all leave; the request is sent again at most once a second
  (RFC 1122 section 2.3.2.1), not for every packet queued.
  An entry's reachability is checked as IPv6's neighbour unreachability detection does (RFC 4861
  section 7.3; RFC 1122's unicast poll): confirmed by an ARP reply to us, it is reachable for 30 s,
  then stale; used while stale it waits 5 s for a confirmation, then is asked
  with up to 3 ARP requests sent to its hardware address, a second apart; unanswered, the entry goes
  and the next packet resolves the address again by broadcast. An entry not used is never probed.
  Before, a used entry never aged: a neighbour that changed its hardware address without
  announcing it was sent to at the old one for as long as traffic went to it. The times run on ARP's
  monotonic clock (`arp_ticks`, fast ticks), as conflict detection's.
- **IPv4 address conflict detection** (RFC 5227, as NetBSD; `sana2arp.c` `arp_dad_*`). An address
  added to an ARP interface - by hand, from `db/interfaces`, by DHCP or by autoip - is tentative
  (`IN_IFF_TENTATIVE` in `ia4_flags`) until `net.inet.ip.dad_count` (3) ARP probes from 0.0.0.0,
  after a random wait below 1 s and 1-2 s apart, and 2 s more, have gone unanswered: 3 to 7 s, while
  the interface is up. Meanwhile it is not a source (`ip_output()` drops the packet: a TCP SYN goes
  again once it is ready), not a destination (`ip_input()`), not answered for in ARP, and
  `arpwhohas()` asks from a ready address of the interface (0.0.0.0 if none); it can be bound. Then
  it is announced twice, 2 s apart. A host that answers a probe, or probes for the address at the
  same time, makes it `IN_IFF_DUPLICATED`: not used, `bind()` gives `EADDRNOTAVAIL`, a send from it
  too. An address that is not ready is not this host's: a socket with no address of its own takes
  a ready address of the outgoing interface as its source instead (`in_readyia()`, as NetBSD's
  `in_selectsrc()`), `arpresolve()` sends what is addressed to it out on the link, to its owner,
  and the owner's ARP packets make its entry as any neighbour's. (A host address, /32, or one of a
  /31 pair has no network or broadcast address of its own - `in_broadcast()` - so what goes to such
  an alias is not taken for a broadcast.)
  An address in use that another host claims is defended once in 10 s with an announcement; what a
  second claim within them does depends on where the address came from (RFC 5227 section 2.4),
  which each address keeps (`ia_origin`, `IN_ORIGIN_*` in `<netinet/in_var.h>`): one added with
  `SIOCAIFADDR` or `SIOCSIFADDR` is configured by hand, and `SIOCAIFADDR_ORIGIN` (a
  `struct in_originreq`: the `in_aliasreq` and the origin) adds one saying it is a DHCP lease or an
  IPv4LL address. One configured by hand is kept - defended again once 10 s are past, never given
  up once in use, so that no host on the link can take it away (2.4 (c)), on a DHCP interface too;
  a DHCP lease is duplicated, and `dhclient` - woken by the `SBTC_SIG_ADDRESS_CHANGE_MASK` signal
  in its `WaitSelect()`, reading the lease's flags with `SIOCGIFAFLAG_IN`, with no routing socket
  - declines it and asks for another (2.4 (b)); an IPv4LL one goes back to autoip for another. A duplicated address is probed
  again every minute and is ready once no one answers. An in-place reload deletes and adds the
  addresses again: one that was in use and comes back within 30 s keeps its state and is not
  probed again (`arp_dad_forget()`/`arp_dad_kept()`; the window covers `dhclient` applying its
  lease again after the reload). Each change is an `RTM_NEWADDR` and the
  `SBTC_SIG_ADDRESS_CHANGE_MASK` signal, as IPv6's DAD; `SIOCGIFAFLAG_IN` (NetBSD,
  `ifr_addrflags`) reads the flags, and `ifconfig` shows `tentative` or `duplicated`.
  `net.inet.ip.dad_count` 0 turns the probes off: an address is ready at once, announced, and a
  conflict only logged. The timer is IP's `pr_fasttimo` (50 ms ticks).
- **IPv4 link-local addresses** (RFC 3927, `IP=AUTO`): autoip picks a 169.254/16 address (seeded by
  the hardware address, so the same one again after a restart) and adds it; conflict detection
  probes, announces and defends it as any other - always, whatever `dad_count` says - and when it
  is duplicated autoip takes it off and picks another; after 10 conflicts, one a minute. The link
  coming back starts autoip again (`ss_autoip.wanted`). With two interfaces on `IP=AUTO` each gets
  its address, probed, but the routing table holds 169.254/16 once: link-local peers are reached by
  the interface that has the route (RFC 3927 section 3.2), as IPv6's `fe80::/64` before scopes.
- **Two interfaces on one network** (a cable and a wireless link to the same LAN, or two links on
  169.254/16) share one connected route (`netinet/in.c`). The first address on the prefix installs
  it; an address of another interface on the same prefix and mask is configured without a route of
  its own, and adding it succeeds rather than failing with `EEXIST` (`in_prefixowner()`). When the
  address that holds the route is removed (`SIOCDIFADDR`: the lease ends, the link goes, or by hand)
  or moves to another prefix or mask, the route passes to another ready address on the prefix of an
  interface that is up (`in_adoptprefix()`, as FreeBSD's `in_scrubprefix()`); an address still
  being probed (see conflict detection above) takes it once its probes end
  (`in_prefix_address_ready()`). Setting an address again on the same prefix, as `dhclient` does on
  each renewal, leaves the route where it is, so it does not move between the interfaces. Once moved,
  the route stays: the first interface getting its address back does not take it back, as there are
  no route metrics to prefer one interface over the other.
- **Tunnel pseudo-interface.** `if_stf.c` provides a deviceless 6in4 (SIT) interface that
  encapsulates IPv6 in IPv4 (protocol 41) over the existing IPv4 stack — no SANA-II device is bound.
  See §6.5.
- **Interface bring-up is resilient.** An interface whose SANA-II device fails to open no longer
  brings the whole stack down: with the `DEFER` keyword the open is retried in the background;
  otherwise a requester offers retry / skip / shutdown. Once an interface is online
  (`sana_restore()`) the stack requests `S2EVENT_CONNECT`, `S2EVENT_DISCONNECT` and
  `S2EVENT_OFFLINE` and, when the link drops, tears down the addresses and routes that belonged to
  the old network. It asks only then because a driver answers `S2EVENT_OFFLINE` at once while the
  unit is offline (SANA-II `S2_ONEVENT`). `sana_unrun` aborts the parked `S2_ONEVENT` before waiting
  on it, so another opener keeping the device online can no longer hang shutdown. When the driver
  has no more events for it - it does not do `S2_ONEVENT`, or the link went offline - `sana_connect`
  frees the request there and then: `sana_poll()` has taken it off the port, and a later `WaitIO()`
  on it would `Remove()` it from the port again, through stale links. The request is made again
  when the interface is next online; one the driver answered "offline" just before, still waiting
  on the port when the interface is put down and up again, is taken back and sent again.
- **DHCP across several interfaces.** The DHCP client (`kern/amiga_dhcp.c` launching `dhclient`) runs
  one socket per interface, each bound to its link, so a second interface (e.g. a Bluetooth PAN
  alongside ethernet) also gets an address; the default route, name servers and search domain follow
  the first bound interface rather than whichever lease arrived last. The unspecified DHCP
  placeholder address installs no network route.

---

## 10. Robustness and security properties

Properties the implementation provides:

- **SYN-flood resistance** via the SYN cache plus stateless cookies (§5.2).
- **ICMP error rate limiting** via a token bucket (§7).
- **No silent data loss on close.** Closing a TCP connection whose received data is still unread
  resets it instead of sending a FIN (`tcp_disconnect`), and data that arrives after the close is
  answered with a reset (`tcp_input`), so the peer learns the data was lost (RFC 9293 §3.6.1,
  RFC 1122 §4.2.2.13).
- **Random values from the system CSPRNG.** The ISN key (RFC 6528, also the SYN cookies'), the
  ephemeral ports, the IPv4 IDs and IPv6 fragment identifications (RFC 7739) and the interface
  identifiers of temporary addresses (RFC 8981) come from `kern_random()` (`kern/kern_random.c`).
  It takes them from the C runtime's `arc4random_buf()`, 256 bytes at a time into a pool it hands
  out and wipes, to avoid a call for every packet.
- **Unpredictable ephemeral ports.** A port the stack picks for a TCP or UDP socket, IPv4 or IPv6
  (bind to port 0, or the implicit bind of `connect()`/`sendto()`), is a random one from the IANA
  dynamic range 49152-65535, else the next free one after it (RFC 6056 algorithm 1,
  `in_pcbpickport()`), so an off-path attacker cannot guess it - nor the source port of a DNS
  query (RFC 5452). With every port in use, the bind fails with `EADDRNOTAVAIL`.
- **Memory-pressure safety.** Because `M_WAIT` can fail (§3.3), socket-layer and protocol
  allocation sites NULL-check and return `ENOBUFS` rather than dereferencing `NULL`.
- **Input bounds validation.** Header and length fields are validated against the actual packet
  bounds before use: the IPv6 extension-header walk bounds the running offset, validates each
  option/header length against the packet, and caps the header count, rejecting or reporting
  malformed options per RFC 8200 (§6.4, `ip6_input.c`), UDP6 validates `uh_ulen` before using it as
  the checksum span
  (`udp6_usrreq.c`), TCP option parsing bounds each option length against the remaining bytes
  (`tcp_dooptions`), and the resolver bounds DNS answer parsing (`getanswer`: `MAXADDRS`/`eom`
  guards) and query construction (`res_mkquery`).
- **IPv6 fragmentation** builds each output fragment as a header mbuf with the fragment payload
  chained on via `m_copy`, so a fragment is not limited to one cluster and jumbo-MTU IPv6 fragments
  are emitted correctly; payload is never copied into a bare `MHLEN` mbuf. Each fragment carries the next
  `(MTU - 48) & ~7` bytes of what follows the IPv6 header, at its offset and with the M flag on every
  fragment but the last (RFC 8200 §4.5); `IP6F_MORE_FRAG` is a network-order constant, so it is set
  after the offset is converted. A group datagram, which has no route, is fragmented like any other.
- **IPv4 reassembly** links held fragments through separately allocated `struct ipqent` nodes
  (`ip_input.c`) rather than overlaying list pointers on the IP header as 4.3BSD did. Two 8-byte
  pointers do not fit in the header's address fields on a 64-bit target, so the old overlay ran past
  the header into the payload and mismatched `struct ipq` — one received fragment (e.g. a ping
  larger than the MTU) crashed the stack, a remote one-packet denial of service on every 64-bit
  AROS. The queue is bounded by `maxnipq` and each fragment's offset+length is range-checked against
  `IP_MAXPACKET` (read unsigned), so a flood of distinct ids or a crafted overlap cannot exhaust
  memory or wrap the trim arithmetic. 32-bit layout was unaffected.
- **mbuf pool starts under memory pressure.** `mbinit` scales the initial pool down to a floor
  rather than refusing to start when the full ~512 KB block will not fit on a tight or fragmented
  machine (§3.3), so a low-memory boot still brings the stack up.

> **Single-lock dependency.** Several data structures are safe only under the serialising locks
> (§3.2) — for example `radix.c`'s shared `maskedKey` scratch, reached only at `splnet`. Finer-grained
> locking would have to revisit these.

---

## 11. Current limitations

- **Little parallelism.** Protocol processing serializes on `spl`, and the API calls other than
  send and receive on `api_semaphore` (§3.2). Data calls copy to and from the socket buffers side
  by side; everything a protocol does is still single-threaded. `developer/debug/test/smp/SMP-Net` exercises
  the SMP paths.
- **Non-blocking allocation.** `M_WAIT`/`M_WAITOK` do not block (§3.3); allocations fail with
  `ENOBUFS` once the mbuf cap (4 MB; 1 MB on m68k) or the general pool is exhausted rather than
  waiting for memory to be freed.
- **x86_64 checksum requires SSE2.** Only the SSE2 checksum is compiled on x86_64, with no scalar
  fallback. SSE2 is baseline on all x86_64 CPUs, so this is not a practical restriction.
- **Multicast is host-only.** IGMP (IPv4) and MLD (IPv6) implement the group-member role only —
  there is no querier/router role and no multicast routing (mrouted). Both carry a Router Alert
  option on their reports, and receive-side `IPV6_HOPLIMIT`/`IPV6_PKTINFO` ancillary data is
  delivered; per-source multicast filtering (MLDv2 INCLUDE/EXCLUDE source lists) is not tracked.
- **Unimplemented API surface.** Several Roadshow interface-management entrypoints
  (`AddInterfaceTagList`, `ConfigureInterfaceTagList`, …) and Miami calls
  (`MiamiGetHardwareLen`, `sockatmark`, …) are stubs that log "not implemented". `MiamiSysCtl()`
  serves the `net.inet.{ip,tcp,udp}` MIB only (`kern/kern_sysctl.c`).

---

## 12. Include-ordering constraints

`struct inpcb`'s IPv6 members are under `#if INET6`, defined only via `conf/conf.h` (pulled in by
the `<conf.h>` wrapper, which then includes `in_pcb.h` with `INET6` set). Therefore any TCP file
that touches the v6 `inpcb` fields must include `<conf.h>` **before** `<netinet/in_pcb.h>`.

In `tcp_output.c`, `<conf.h>` also transitively includes `<netinet/tcp_fsm.h>`, so
`#define TCPOUTFLAGS` must appear **before** `#include <conf.h>` or `tcp_outflags[]` is left
undeclared. `tcp_input.c` and `tcp_subr.c` do not use `tcp_outflags`, so they simply include
`conf.h` first.

`tcp_iss` is typed `tcp_seq` (unsigned); its definition and the `extern` in `tcp_compat.h` are kept
in lockstep.

### Public vs. local headers

Some `netinet` headers exist both as a **public** copy in `common/include/netinet/` (staged into the
build's `Developer/include` and resolved by the compiler's `<...>` sysroot path) and as a **local**
copy in the stack's own `netinet/`. The public copy holds definitions visible outside the stack; the
local copy `#include <netinet/foo.h>` to pull those in and then adds kernel-internal additions
(private structs, prototypes, macros). Because the sysroot copy always wins for an angle include,
stack sources that need the kernel additions include the local copy by its **unprefixed** quoted
name — e.g. `#include "in_var.h"` (a bare `"netinet/in_var.h"` would misresolve to the public copy).
The local copy must use an **include guard distinct from the public header's** (e.g.
`AROSTCP_NETINET_IN_VAR_H` vs `IN_VAR_H`), otherwise its `#include` of the public header is
suppressed. `netinet/in_var.h` follows this pattern to carry the IPv4 multicast machinery
(`struct in_multi`, `struct ip_moptions`, the membership macros, `in_addmulti`/`in_delmulti`).

---

## 13. Building and testing

### Build

- Stack only, from the build directory (e.g. `build-linux-x86_64-gcc16`):
  `make workbench-network-stacks-arostcp-bsdsocket-quick`.
- After editing shared headers (`common/include/…`) run `make network-includes-copy` first.
- Debug tracing: `D(bug(...))` is gated by a per-file `DEBUG` that `conf.h` forces to 0. For
  ad-hoc tracing use an unconditional `bug("...")`, which reaches the hosted `AROSBootstrap`
  stderr.

### Test

- **cunit socket tests:** `developer/debug/test/net/socket/` (`socktest.h` helpers;
  `cunit-net-{socket,tcp,udp,inet6}.c`; `tapecho.c` echo server; `v6diag.c` diagnostic). Build with
  `make test-socket-cunit` (the non-cunit `test-socket` builds only `v6diag`/`tapecho`).
- **Skipped tests:** CUnit has no line in its log for a test left out, so the test prints one,
  `SKIP <test>: <reason>`, or `SKIP part of <test>: <reason>` when some of it was done; look for
  them (`^SKIP `) before calling a run complete. In a test function use `ST_SKIP("reason")` or
  `ST_SKIP_PART("reason")`, then clean up and return; `st_add_test()` and `st_skip_program()` say
  it for what needs a missing address family. Never a bare `return` or `CU_PASS("skipping")`. Skip
  only for what the machine or its set-up lacks; what the stack has to do is asserted.
- **Hosted run:** the AROSTCP daemon must be running (it provides `bsdsocket.library` and
  auto-configures `lo0`/`127.0.0.1`/`::1`). Install a focused `S/User-Startup` that `Run`s
  `SYS:System/Network/AROSTCP/C/AROSTCP`, `WaitForPort AROSTCP`, runs the test, then `Shutdown`;
  launch with `timeout N ./boot/linux/AROSBootstrap` from `bin/linux-x86_64/AROS/` (with `DISPLAY`
  set). Restore the original `User-Startup` afterwards.
- **External networking / ND:** requires a pre-created persistent user-owned TAP (`sudo`); the tap
  device's `TUNSETIFF` needs `CAP_NET_ADMIN`. ND can be exercised by running AROS inside an
  unprivileged user+net namespace (`unshare -Urn`) attached to a TAP, with an `AF_PACKET` sniffer.
