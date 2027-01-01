/*
    Copyright (C) 2026, The AROS Development Team. All rights reserved.

    Desc: ARDA - AROS Remote Debug Agent
*/

/******************************************************************************

    NAME

        ARDA

    SYNOPSIS

        PORT/N, ADDRESS/K, IDLE/N, QUIET/S, CONTROL/S

    LOCATION

        SYS:Developer/Debug

    FUNCTION

        ARDA lets a development host inspect, and optionally control, a
        running AROS system over TCP/IP, from scripts or other tools,
        without using the system's own GUI or shell.

        The agent opens bsdsocket.library, listens on one TCP port and
        answers a line-oriented text protocol. A request is a single line,
        "<COMMAND> [<arguments>]", the command word in any case. The reply
        is either one line, "OK <text>" or "ERR <code> <text>", or a bare
        "OK" line followed by body lines and a closing "END" line ("END
        TRUNCATED" when the reply did not fit the 64 KiB reply buffer).
        Body lines are KEY=VALUE pairs, or one record per line made of
        space separated KEY=VALUE fields. The wire format, every command
        and every error code are described in host/PROTOCOL.md next to the
        sources. host/aros_debug.py is a client for the development host
        that needs only the Python standard library.

        These commands only read the system and are always available:

            PING, VERSION, HELP, STATUS, QUIT
                            liveness, versions, the command list, the
                            agent's own counters, close the connection
            SYSINFO         OS version, build, architecture, CPUs, uptime
            MEMORY          free and total memory, the memory headers
            TASKS [<name>]  every task: state, priority, signals, stack
                            use, CPU time, and where it waits (symbol)
            LOG STATUS | READ [<n>] [SINCE=<seq>] [SRC=<src>] | CLEAR
                            the trace ring (see NOTES)
            NET STATUS | INTERFACES | ROUTES | ARP | STATS [IP|TCP|UDP]
                            the TCP/IP stack's state and counters
            SYMBOL <addr>...
                            the module, segment and symbol an address
                            falls in
            ADDRESS <symbol|prefix*> [<module>]
                            where a symbol is
            MODULES [<filter>]
                            the modules debug.library knows, with their
                            address ranges
            LIBS, DEVICES, RESOURCES
                            exec's lists: name, version, open count, base
            PORTS, SEMAPHORES
                            public message ports and semaphores, with
                            their owners and waiters

        These commands change the system or read arbitrary memory, and are
        only available when the agent was started with CONTROL; otherwise
        they answer ERR 501:

            PUT <path> <size>
                            write the <size> raw bytes that follow the
                            request to a file
            GET <path>      "OK SIZE <n>", then the file's raw bytes
            DIR [<path>], DELETE <path>, MKDIR <path>
            SETENV <name> [<value>], GETENV <name>
                            global environment variables (ENV:)
            RUN <output-file> <command line>
                            start a shell command in the background with
                            its output in <output-file>; "OK JOB <n>"
            JOBS, JOB <n>, WAIT <n> [<secs>]
                            the jobs, one job, wait for one: "OK RC <rc>"
            PEEK <addr> [<len>] [Q]
                            hex dump; Q shows 64-bit words with symbols
            STACK <task|0xaddr> [FROM=<addr>] [MAX=<bytes>] [ALL]
                            the code pointers on a task's stack
            BACKTRACE <task|0xaddr> [MAX=<bytes>]
                            a waiting task's saved PC and link register,
                            then the return addresses on its stack
            BREAK <task|0xaddr|JOB=<n>> [C|D|E|F]
                            send a break signal (default C)
            REBOOT          cold reboot once the reply has been sent

        A task is named by its name or by the address of its struct Task.
        Paths and names that contain spaces are given in double quotes.
        HELP lists the commands of the running agent.

    INPUTS

        PORT     --  TCP port to listen on, 1 to 65535. Default 7777.
        ADDRESS  --  local IPv4 address to listen on. The default,
                     127.0.0.1, accepts connections from this system only;
                     give an interface address, or 0.0.0.0 for all of them,
                     to accept connections from the network.
        IDLE     --  seconds after which a client that sends nothing is
                     sent "ERR 408" and disconnected. Default 60; 0 keeps
                     idle clients connected.
        QUIET    --  do not print the agent's events (start, connections,
                     errors) to its output. They still go to the trace ring.
        CONTROL  --  enable the commands that change the system or read
                     arbitrary memory (see FUNCTION).

    RESULT

        RETURN_OK when stopped with Ctrl-C; RETURN_ERROR for invalid
        arguments; RETURN_FAIL when bsdsocket.library version 4 is not
        available (no TCP/IP stack running) or the port cannot be opened.

    NOTES

        The protocol has no authentication and no encryption. Listen on a
        network address, and above all use CONTROL, only on a trusted
        development network: with CONTROL, anyone who can connect can
        write files, run commands and reboot the system.

        Where the TCP/IP stack lets the tasks of a program share a library
        base (AROSTCP does), up to four clients are served at the same
        time, each by a thread of its own, so a command that waits (WAIT,
        a GET body) holds up only its own client. Otherwise one client is
        served at a time. A connection beyond the limit is answered with
        "ERR 503" and closed.

        Requests may be up to 256 bytes of printable ASCII. Requests may be
        sent without waiting for each reply; the replies come back in
        order.

        PUT and GET move files of up to 3 GiB as raw bytes inside the
        line protocol. After a PUT, the volume's handler is told to write
        its buffers out (ACTION_FLUSH), and REBOOT does the same for SYS:
        first, so that a file written just before a reboot is complete on
        the medium.

        A job started with RUN runs through the user shell with its input
        from NIL:. Its return code is collected about once a second, so
        WAIT returns up to a second after the job ended. Eight jobs can be
        held at a time; WAIT blocks for at most 600 seconds.

        The memory commands cannot crash the system: a range is read only
        when all of it lies in RAM known to exec (TypeOfMem()) or in a
        segment debug.library knows. Anything else is answered with
        "ERR 403". exec's lists are copied under Forbid() and formatted
        afterwards.

        The trace ring that LOG reads holds the last 1024 events. It is
        created by the first program that uses it, the agent or an
        instrumented program, and is never freed, so events are kept while
        no agent runs. It receives the agent's own events, the events of
        instrumented programs and, where log.resource exists, the system log
        entries.

        A program records events by including <arda/ardatrace.h> and linking
        with libardatrace (uselibs="ardatrace" in its mmakefile):

            ArdaTraceEvent(name, value, text)
            ArdaTraceEventF(name, value, format, ...)

        name is a short event name (up to 31 characters kept), value any
        number, and text free text (up to 95 characters kept); the F form
        formats the text like printf(). The calls work from any task or
        process, but not from interrupts, as they take the ring's semaphore.
        They never wait for the network and need no agent to be running.
        ArdaTraceClose() releases the timer they use for timestamps when the
        program is done. The tracetest program emits test events this way.

        Stop the agent with Ctrl-C (or Break <process> C). It closes every
        connection, the listening socket and every library it opened.

    EXAMPLE

        In a startup script, once the TCP/IP stack runs, to reach the
        system from the network with control enabled:

            WaitForPort AROSTCP
            Run >NIL: SYS:Developer/Debug/ARDA ADDRESS=0.0.0.0 CONTROL

        From the development host:

            python3 aros_debug.py --host 10.0.0.2 tasks
            python3 aros_debug.py --host 10.0.0.2 put mydriver.hidd \
                SYS:Devs/Drivers/mydriver.hidd
            python3 aros_debug.py --host 10.0.0.2 run RAM:out.txt \
                SYS:Utilities/MyTest
            python3 aros_debug.py --host 10.0.0.2 wait 1 60
            python3 aros_debug.py --host 10.0.0.2 get RAM:out.txt out.txt
            python3 aros_debug.py --host 10.0.0.2 backtrace MyTest
            python3 aros_debug.py --host 10.0.0.2 reboot

        Or by hand, with any line-based TCP client:

            $ nc 10.0.0.2 7777
            PING
            OK PONG

        In an instrumented program:

            #include <arda/ardatrace.h>

            ArdaTraceEvent("fs.mount", unit, "mounting");
            ArdaTraceEventF("fs.mount", rc, "mount failed, error %ld",
                            (long)err);

    BUGS

        Debug output from bug() and kprintf() is not captured by LOG: there
        is no supported way to receive it. It goes to the serial port or
        the debug memory buffer as usual.

        NET SOCKETS is not implemented: the TCP/IP stack offers no
        supported way to list its sockets.

        On hosted builds a waiting task's saved PC is inside the host's
        signal handling, so TASKS cannot name where the task waits.

        Stopping the agent while a RUN job is still running is not safe:
        the job's wrapper process runs code inside the agent and records
        the result in the agent's data, both of which go away when the
        agent exits.

    SEE ALSO

        host/PROTOCOL.md, host/README.md, host/aros_debug.py,
        <arda/ardatrace.h>, tracetest

    INTERNALS

        arda.c          arguments, the main loop, client threads, shutdown
        arda_net.c      listening socket, accept, line input, sending
        arda_cmd.c      command table, dispatch, reply construction
        arda_sys.c      SYSINFO, MEMORY, TASKS
        arda_log.c      LOG, and the log.resource listener
        arda_netdiag.c  NET
        arda_mem.c      SYMBOL, PEEK, STACK
        arda_dbg.c      BREAK, BACKTRACE, ADDRESS, MODULES, LIBS,
                        DEVICES, RESOURCES, PORTS, SEMAPHORES
        arda_ctl.c      PUT, GET, DIR, DELETE, MKDIR, SETENV, GETENV,
                        RUN, JOBS, JOB, WAIT, REBOOT
        ardatrace.c     the trace ring (libardatrace, also used by
                        instrumented programs)

        The main process waits in WaitSelect() on the listening socket,
        Ctrl-C and the log.resource listener's signal, with a one second
        timeout. Each time round it forwards new system log entries to the
        trace ring, collects the results of finished jobs and checks for a
        pending reboot. The listening socket is non-blocking, so accept()
        never stalls, and every send is bounded (a client that does not
        read for 10 seconds is dropped).

        At start the agent asks the stack to let its threads share the
        library base (SBTC_CAN_SHARE_LIBRARY_BASES) and installs an error
        hook (SBTC_ERROR_HOOK), so each thread gets its own socket errno.
        When that succeeds, each accepted connection gets a pthread with a
        context of its own (struct Arda, which holds the 64 KiB reply
        buffer). Otherwise the main loop serves the one connection itself.

        Input is collected into a line buffer; overlong lines are dropped
        up to their newline. arda_dispatch() upper-cases the command word,
        looks it up in the command table and calls its handler, which
        builds the reply in the connection's buffer with arda_resp_ok(),
        arda_resp_err() or arda_resp_begin()/arda_resp_line(). The reply
        is then sent. GET sends its raw body itself; a PUT body is fed to
        the file straight from the input path until <size> bytes arrived.
        Commands run one at a time under a semaphore shared by all
        connections, because they share scratch buffers; WAIT and a GET
        body release it while they block.

        RUN starts a small wrapper process that runs the command with
        SystemTags() synchronously and stores the return code in the job's
        slot. dos.library offers no notification when a process ends, so
        the main loop looks at the slots once a second.

        REBOOT only sets a flag: the main loop sends nothing more, closes
        the connections, waits briefly for the threads to finish and calls
        ColdReboot().

        The trace ring is a struct ArdaTraceRing in public memory whose
        first member is a public semaphore named "ARDA.trace", so any
        program finds it with FindSemaphore(). See <arda/ardatrace.h>.

******************************************************************************/


#include <proto/exec.h>
#include <proto/dos.h>
#include <proto/bsdsocket.h>
#include <libraries/bsdsocket.h>
#include <utility/hooks.h>
#include <aros/asmcall.h>

#include <pthread.h>

#include <sys/types.h>
#include <sys/socket.h>

#include <errno.h>
#include <stdarg.h>
#include <stdio.h>
#include <string.h>

#include "arda.h"

struct Library *SocketBase = NULL;

const char version[] = "$VER: ARDA " ARDA_AGENT_VERSION " (25.10.2026) AROS Remote Debug Agent";

static const char arg_template[] = "PORT/N,ADDRESS/K,IDLE/N,QUIET/S,CONTROL/S";
enum { ARG_PORT, ARG_ADDRESS, ARG_IDLE, ARG_QUIET, ARG_CONTROL, ARG_COUNT };

/* Kept static: the response buffer is 64 KiB and must not live on the stack. */
static struct Arda arda;
static struct ArdaShared shared;

/* The context of each thread that makes socket calls, for the error hook */
static struct
{
    struct Task *task;
    struct Arda *ctx;
} threads[ARDA_MAX_CLIENTS + 1];

static void thread_register(struct Arda *a)
{
    ULONG i;

    Forbid();
    for (i = 0; i <= ARDA_MAX_CLIENTS; i++)
        if (!threads[i].task)
        {
            threads[i].ctx = a;
            threads[i].task = FindTask(NULL);
            break;
        }
    Permit();
}

static void thread_unregister(void)
{
    struct Task *me = FindTask(NULL);
    ULONG i;

    Forbid();
    for (i = 0; i <= ARDA_MAX_CLIENTS; i++)
        if (threads[i].task == me)
            threads[i].task = NULL;
    Permit();
}

static struct Arda *thread_ctx(void)
{
    struct Task *me = FindTask(NULL);
    ULONG i;

    for (i = 0; i <= ARDA_MAX_CLIENTS; i++)
        if (threads[i].task == me)
            return threads[i].ctx;
    return NULL;
}

/* The stack reports each error to the calling thread through this hook */
AROS_UFH3(ULONG, error_hook_func,
    AROS_UFHA(struct Hook *, hook, A0),
    AROS_UFHA(APTR, obj, A2),
    AROS_UFHA(struct ErrorHookMsg *, msg, A1))
{
    AROS_USERFUNC_INIT

    struct Arda *a = thread_ctx();

    if (a && msg->ehm_Action == EHMA_Set_errno)
        a->sockerr = msg->ehm_Code;
    return 0;

    AROS_USERFUNC_EXIT
}

static struct Hook error_hook = { { NULL, NULL }, (HOOKFUNC)error_hook_func, NULL, NULL };

LONG arda_errno(void)
{
    struct Arda *a;

    if (shared.shared_base && (a = thread_ctx()))
        return a->sockerr;
    return Errno();
}

void arda_lock(struct Arda *a)
{
    ObtainSemaphore(&a->sh->lock);
}

void arda_unlock(struct Arda *a)
{
    ReleaseSemaphore(&a->sh->lock);
}

void arda_log(struct Arda *a, const char *fmt, ...)
{
    char msg[256];
    va_list ap;

    va_start(ap, fmt);
    vsnprintf(msg, sizeof(msg), fmt, ap);
    va_end(ap);
    arda_lock(a);
    arda_log_event(msg);
    if (!a->quiet)
    {
        puts(msg);
        fflush(stdout);
    }
    arda_unlock(a);
}

/* Share the base between the agent's threads, errors reported per thread */
static BOOL share_base(void)
{
    struct TagItem tags[] =
    {
        { SBTM_SETVAL(SBTC_ERROR_HOOK),              (IPTR)&error_hook },
        { SBTM_SETVAL(SBTC_CAN_SHARE_LIBRARY_BASES), TRUE },
        { TAG_DONE,                                  0 }
    };

    return SocketBaseTagList(tags) == 0;
}

/* ---- one connection, served by a thread of its own --------------------- */

static void *client_thread(void *arg)
{
    struct Arda *a = arg;

    thread_register(a);
    arda_log(a, "ARDA: client %s connected", a->client.peer);

    while (a->client.fd >= 0 && a->running && !a->sh->reboot)
    {
        fd_set rf;
        struct timeval tv;
        ULONG sigs = SIGBREAKF_CTRL_C;
        int n;

        FD_ZERO(&rf);
        FD_SET(a->client.fd, &rf);
        tv.tv_sec  = 1;
        tv.tv_usec = 0;
        n = WaitSelect(a->client.fd + 1, &rf, NULL, NULL, &tv, &sigs);
        if (sigs & SIGBREAKF_CTRL_C)
            break;
        if (n < 0)
        {
            if (arda_errno() == EINTR)
                continue;
            break;
        }
        if (n == 0)
        {
            if (a->idle_limit && ++a->client.idle >= a->idle_limit)
            {
                static const char msg[] = "ERR 408 idle timeout, closing\n";
                arda_net_send(a, a->client.fd, msg, sizeof(msg) - 1);
                arda_net_close_client(a, "idle timeout");
            }
            continue;
        }
        arda_net_input(a);
    }
    arda_net_close_client(a, a->sh->reboot ? "reboot" : "agent shutdown");
    thread_unregister();

    arda_lock(a);
    a->sh->clients--;
    arda_unlock(a);
    if (a->ctlbuf)
        FreeMem(a->ctlbuf, ARDA_CTL_CHUNK);
    FreeVec(a);
    return NULL;
}

BOOL arda_client_start(struct Arda *m, int fd, const char *peer)
{
    struct Arda *a = AllocVec(sizeof(*a), MEMF_PUBLIC | MEMF_CLEAR);
    pthread_attr_t attr;
    pthread_t t;
    int err;

    if (!a)
        return FALSE;
    a->sh         = m->sh;
    a->ls         = -1;
    a->port       = m->port;
    a->idle_limit = m->idle_limit;
    a->quiet      = m->quiet;
    a->control    = m->control;
    a->running    = TRUE;
    a->resp.buf   = a->respbuf;
    a->resp.cap   = ARDA_MAX_RESP;
    a->client.fd  = fd;
    strncpy(a->client.peer, peer, sizeof(a->client.peer) - 1);
    if (a->control && !(a->ctlbuf = AllocMem(ARDA_CTL_CHUNK, MEMF_PUBLIC)))
    {
        FreeVec(a);
        return FALSE;
    }

    arda_lock(m);
    a->sh->clients++;
    arda_unlock(m);

    pthread_attr_init(&attr);
    pthread_attr_setdetachstate(&attr, PTHREAD_CREATE_DETACHED);
    pthread_attr_setstacksize(&attr, 128 * 1024);
    err = pthread_create(&t, &attr, client_thread, a);
    pthread_attr_destroy(&attr);
    if (err)
    {
        arda_lock(m);
        a->sh->clients--;
        arda_unlock(m);
        if (a->ctlbuf)
            FreeMem(a->ctlbuf, ARDA_CTL_CHUNK);
        FreeVec(a);
        return FALSE;
    }
    return TRUE;
}

/* Shutdown: every client thread gets a break and closes its connection */
static void stop_clients(void)
{
    ULONG i, wait;

    for (wait = 0; shared.clients && wait < 50; wait++)
    {
        Forbid();
        for (i = 0; i <= ARDA_MAX_CLIENTS; i++)
            if (threads[i].task && threads[i].ctx != &arda)
                Signal(threads[i].task, SIGBREAKF_CTRL_C);
        Permit();
        Delay(5);
    }
}

int main(void)
{
    IPTR args[ARG_COUNT] = { 0 };
    struct RDArgs *rda;
    const char *address = ARDA_DEFAULT_ADDRESS;
    LONG port = ARDA_DEFAULT_PORT;
    LONG idle = ARDA_DEFAULT_IDLE;
    int rc = RETURN_OK;

    rda = ReadArgs(arg_template, args, NULL);
    if (!rda)
    {
        PrintFault(IoErr(), "ARDA");
        return RETURN_ERROR;
    }
    if (args[ARG_PORT])
        port = *(LONG *)args[ARG_PORT];
    if (args[ARG_ADDRESS])
        address = (const char *)args[ARG_ADDRESS];
    if (args[ARG_IDLE])
        idle = *(LONG *)args[ARG_IDLE];

    if (port < 1 || port > 65535 || idle < 0)
    {
        printf("ARDA: PORT must be 1..65535 and IDLE >= 0\n");
        FreeArgs(rda);
        return RETURN_ERROR;
    }

    memset(&arda, 0, sizeof(arda));
    memset(&shared, 0, sizeof(shared));
    InitSemaphore(&shared.lock);
    shared.owner    = FindTask(NULL);
    arda.sh         = &shared;
    arda.ls         = -1;
    arda.client.fd  = -1;
    arda.quiet      = args[ARG_QUIET] ? TRUE : FALSE;
    arda.control    = args[ARG_CONTROL] ? TRUE : FALSE;
    arda.idle_limit = idle;
    arda.resp.buf   = arda.respbuf;
    arda.resp.cap   = ARDA_MAX_RESP;
    strcpy(arda.client.peer, "-");

    SocketBase = OpenLibrary("bsdsocket.library", 4);
    if (!SocketBase)
    {
        printf("ARDA: bsdsocket.library v4 not available (is the TCP/IP stack running?)\n");
        FreeArgs(rda);
        return RETURN_FAIL;
    }

    thread_register(&arda);
    shared.shared_base = share_base();

    arda_logsrc_init(&arda);
    arda_sys_init(&arda);
    arda_ctl_init(&arda);

    if (!arda_net_listen(&arda, address, port))
    {
        rc = RETURN_FAIL;
        goto out;
    }

    arda_log(&arda, "ARDA %s listening on %s:%ld (protocol %s)%s, %s %lu, Ctrl-C to stop",
             ARDA_AGENT_VERSION, address, (long)port, ARDA_PROTOCOL,
             arda.control ? ", control mode (files, env, jobs, reboot)" : "",
             shared.shared_base ? "clients at a time" : "client at a time",
             (unsigned long)(shared.shared_base ? ARDA_MAX_CLIENTS : 1));

    arda.running = TRUE;
    while (arda.running)
    {
        fd_set rf;
        struct timeval tv;
        ULONG sigs = SIGBREAKF_CTRL_C | arda_logsrc_sigmask();
        int nfds = arda.ls + 1;
        int n;

        FD_ZERO(&rf);
        FD_SET(arda.ls, &rf);
        if (arda.client.fd >= 0)
        {
            FD_SET(arda.client.fd, &rf);
            if (arda.client.fd + 1 > nfds)
                nfds = arda.client.fd + 1;
        }
        tv.tv_sec  = 1;
        tv.tv_usec = 0;

        n = WaitSelect(nfds, &rf, NULL, NULL, &tv, &sigs);

        arda_logsrc_poll(&arda);
        arda_lock(&arda);
        arda_ctl_poll(&arda);
        arda_unlock(&arda);
        if (shared.reboot)
        {
            ULONG wait;

            arda_log(&arda, "ARDA: rebooting on request");
            arda_net_close_client(&arda, "reboot");
            /* the client threads see the flag, send nothing more and close */
            for (wait = 0; shared.clients && wait < 30; wait++)
                Delay(5);
            Delay(25);
            ColdReboot();
        }

        if (sigs & SIGBREAKF_CTRL_C)
        {
            arda_log(&arda, "ARDA: break received, shutting down");
            break;
        }
        if (n < 0)
        {
            if (arda_errno() == EINTR)
                continue;
            arda_log(&arda, "ARDA: WaitSelect() failed (errno %ld), shutting down", (long)arda_errno());
            rc = RETURN_FAIL;
            break;
        }

        shared.uptime++;            /* approximate: WaitSelect returns at least once a second */

        if (n == 0)
        {
            if (arda.client.fd >= 0 && arda.idle_limit && ++arda.client.idle >= arda.idle_limit)
            {
                static const char msg[] = "ERR 408 idle timeout, closing\n";
                arda_net_send(&arda, arda.client.fd, msg, sizeof(msg) - 1);
                arda_net_close_client(&arda, "idle timeout");
            }
            continue;
        }

        if (arda.client.fd >= 0 && FD_ISSET(arda.client.fd, &rf))
            arda_net_input(&arda);
        if (FD_ISSET(arda.ls, &rf))
            arda_net_accept(&arda);
    }

out:
    arda_net_close_client(&arda, "agent shutdown");
    stop_clients();
    if (arda.ls >= 0)
        CloseSocket(arda.ls);
    CloseLibrary(SocketBase);
    SocketBase = NULL;
    arda_ctl_exit(&arda);
    arda_sys_exit();
    arda_log(&arda, "ARDA: stopped");
    arda_logsrc_exit();
    FreeArgs(rda);
    return rc;
}
