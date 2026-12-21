/*
 * Copyright (C) 2026, The AROS Development Team. All rights reserved.
 *
 * AROS SSH server using libssh and mbedTLS
 *
 * Features:
 *   - Host key generation on first run (RSA 2048)
 *   - Public-key auth (ENVARC:SSH/authorized_keys, OpenSSH format)
 *   - Password auth (SHA-256 hash in ENVARC:SSH/password)
 *   - One program instance per session
 *   - Interactive shell: the session task is the new CLI's console
 *   - Remote commands with streamed standard I/O and exit status
 *   - CTRL-C signal to shutdown
 */

/* bsdsocket bases are per task: the main task and every session task open
 * their own, and all socket calls (ours and libssh's) resolve the base
 * through __libssh_SocketBase() below */
struct Library;
struct Library *__libssh_SocketBase(void);
#define SocketBase (__libssh_SocketBase())

#include <proto/exec.h>
#include <proto/dos.h>
#include <proto/socket.h>
#include <proto/netservice.h>
#include <proto/timer.h>
#include <libraries/bsdsocket.h>
#include <exec/ports.h>
#include <exec/execbase.h>
#include <exec/types.h>
#include <devices/timer.h>
#include <dos/dostags.h>
#include <dos/cliinit.h>     /* CLI_NEWCLI */
#include <dos/dos.h>
#include <libraries/netservice.h>
#include <utility/tagitem.h>
#include <sys/socket.h>
#include <errno.h>

#if defined(__AROSPLATFORM_SMP__)
#include <aros/types/spinlock_s.h>
#include <proto/execlock.h>
#include <resources/execlock.h>
#endif

/* libssh exposes the server-side SFTP lifetime API under this guard. */
#define WITH_SERVER 1
#include <libssh/libssh.h>
#include <libssh/server.h>
#include <libssh/callbacks.h>
#include <libssh/sftp.h>
#include <libssh/sftpserver.h>

#include <mbedtls/pk.h>
#include <mbedtls/rsa.h>
#include <mbedtls/entropy.h>
#include <mbedtls/ctr_drbg.h>
#include <mbedtls/sha256.h>
#include <mbedtls/error.h>
#include <mbedtls/version.h>

#include <string.h>
#include <stdio.h>
#include <stdlib.h>

#define SSHD_VERSION "0.2"
static const char __attribute__((used)) verstag[] = "\0$VER: sshd " SSHD_VERSION " (4.12.2026)\r\n";

#define SSHD_PORT           22

/* A session instance is started like a command, with a shell's default
 * stack; the key exchange and mbedTLS need far more. The startup code
 * swaps to a stack this large if it was given less. */
ULONG __stack = 131072;
#define SSHD_HOST_KEY       "ENVARC:SSH/host_key"
#define SSHD_AUTH_KEYS      "ENVARC:SSH/authorized_keys"
#define SSHD_PASSWORD_FILE  "ENVARC:SSH/password"
#define SSHD_CONFIG_DIR     "ENVARC:SSH"
#define SSHD_HOME_VAR       "SSH/Home"  /* ENV: variable: where sessions start */
#define SSHD_HOME_DEFAULT   "SYS:"
#define SSHD_SELF_DEFAULT   "SYS:System/Network/Services/sshd"
#define SSHD_MAX_UNAUTHENTICATED 4
#define SSHD_MIN_MEMORY_FLOOR    (2UL * 1024 * 1024)
#define SSHD_MEMORY_SHARE        8UL
#define SSHD_SESSION_MEMORY_EST  (512UL * 1024)
#define SSHD_HANDOFF_TIMEOUT     10UL
#define SSHD_KEX_TIMEOUT         60L
#define SSHD_PORT_NAME           "sshd.auth.%08lx"
#define SSHD_BANNER         "AROS SSH Server " SSHD_VERSION
#define RSA_KEY_BITS        2048
#define MAX_LINE            1024
#define BUF_SIZE            4096

/* The main task's base. Every other task of this program that touches a
 * socket keeps its own in tc_UserData; since sessions became program
 * instances of their own, none of them does. */
static struct Task *DaemonTask;
static struct Library *DaemonSocketBase;

/* Only the listener mutates slots. A worker first requests its socket,
 * then releases its slot on authentication or startup failure. */
struct AdmissionNotice {
    struct Message msg;
    ULONG token, worker_id;
    LONG socket_id;
    BOOL ready, obtained;
};

struct PendingAdmission {
    ULONG token, worker_id, since;
    LONG accepted_fd, socket_id;
};

static struct PendingAdmission PendingAdmissions[SSHD_MAX_UNAUTHENTICATED];
static struct MsgPort *AdmissionPort;
static char AdmissionPortName[32];
struct Device *TimerBase;
static struct timerequest AdmissionTimerReq;
static IPTR AdmissionMemoryFloor;
static ULONG NextAdmissionToken;

/* These globals belong to the independently loaded worker. */
static struct MsgPort *WorkerReply;
static ULONG WorkerToken;
static BOOL WorkerObtained;

static BOOL send_to_admission_port(CONST_STRPTR name, struct AdmissionNotice *notice)
{
    struct MsgPort *port;

#if defined(__AROSPLATFORM_SMP__)
    void *ExecLockBase = OpenResource("execlock.resource");
    if (ExecLockBase == NULL)
        return FALSE;
    ObtainSystemLock(&SysBase->PortList, SPINLOCK_MODE_READ, LOCKF_FORBID);
#else
    Forbid();
#endif
    port = (struct MsgPort *)FindName(&SysBase->PortList, name);
    if (port)
        PutMsg(port, &notice->msg);
#if defined(__AROSPLATFORM_SMP__)
    ReleaseSystemLock(&SysBase->PortList, LOCKF_FORBID);
#else
    Permit();
#endif
    return port != NULL;
}

/* netlib's strerror() asks bsdsocket.library through the global SocketBase,
 * which this daemon never sets (each task has its own base, above), so any
 * strerror() call - libssh logs with it - would jump through a NULL base.
 * The C library's table covers the same errno values. */
char *__posixc_strerror(int n);
char *strerror(int n)
{
    return __posixc_strerror(n);
}

struct Library *__libssh_SocketBase(void)
{
    struct Task *me = FindTask(NULL);

    if (me == DaemonTask)
        return DaemonSocketBase;
    return (struct Library *)me->tc_UserData;
}
struct Library *NetServicesBase;        /* optional: set when run as a managed service */
static volatile BOOL g_shutdown = FALSE;

static ULONG admission_now(void)
{
    struct timeval tv;

    GetUpTime(&tv);
    return (ULONG)tv.tv_secs;
}

static struct PendingAdmission *find_pending(ULONG token)
{
    for (unsigned i = 0; i < SSHD_MAX_UNAUTHENTICATED; i++)
        if (PendingAdmissions[i].token == token)
            return &PendingAdmissions[i];
    return NULL;
}

/* EWOULDBLOCK means the worker already took the unique ID. Other errors,
 * e.g. a temporarily full descriptor table, must leave the ID for retry. */
static void retire_admission(struct PendingAdmission *slot)
{
    if (slot->accepted_fd >= 0)
        CloseSocket(slot->accepted_fd);
    if (slot->socket_id >= 0)
    {
        LONG fd = ObtainSocket(slot->socket_id, 0, 0, 0);
        if (fd < 0 && Errno() != EWOULDBLOCK)
            return;
        if (fd >= 0)
            CloseSocket(fd);
    }
    slot->token = 0;
}

static BOOL create_admission_port(void)
{
    ULONG daemon_id = GetETaskID(DaemonTask);

#if defined(__AROSPLATFORM_SMP__)
    if (OpenResource("execlock.resource") == NULL)
        return FALSE;
#endif
    snprintf(AdmissionPortName, sizeof(AdmissionPortName),
             SSHD_PORT_NAME, (unsigned long)daemon_id);
    AdmissionPort = CreateMsgPort();
    if (AdmissionPort == NULL)
        return FALSE;

    AdmissionPort->mp_Node.ln_Name = (STRPTR)AdmissionPortName;
    AddPort(AdmissionPort);
    return TRUE;
}

/* Synchronous replies keep both the request and its reply port alive. */
static LONG worker_notice(BOOL ready)
{
    struct AdmissionNotice notice = {0};

    notice.msg.mn_Length = sizeof(notice);
    notice.msg.mn_ReplyPort = WorkerReply;
    notice.token = WorkerToken;
    notice.worker_id = GetETaskID(DaemonTask);
    notice.ready = ready;
    notice.obtained = WorkerObtained;
    notice.socket_id = -1;
    if (send_to_admission_port(AdmissionPortName, &notice))
    {
        WaitPort(WorkerReply);
        GetMsg(WorkerReply);
    }
    return notice.socket_id;
}

static void finish_admission(void)
{
    if (WorkerReply)
    {
        worker_notice(FALSE);
        DeleteMsgPort(WorkerReply);
        WorkerReply = NULL;
    }
}

static void service_admissions(void)
{
    struct AdmissionNotice *notice;
    ULONG now = admission_now();

    while ((notice = (struct AdmissionNotice *)GetMsg(AdmissionPort)))
    {
        struct PendingAdmission *slot = NULL;
        if (notice->msg.mn_Length == sizeof(*notice) && notice->token)
            slot = find_pending(notice->token);
        if (slot)
        {
            if (notice->ready && slot->accepted_fd >= 0 &&
                now - slot->since < SSHD_HANDOFF_TIMEOUT)
            {
                notice->socket_id = ReleaseSocket(slot->accepted_fd, UNIQUE_ID);
                if (notice->socket_id >= 0)
                {
                    slot->accepted_fd = -1;
                    slot->socket_id = notice->socket_id;
                    slot->worker_id = notice->worker_id;
                    slot->since = now;
                }
                else
                    retire_admission(slot);
            }
            else if (!notice->ready && slot->worker_id == notice->worker_id)
            {
                if (notice->obtained)
                    slot->socket_id = -1;
                retire_admission(slot);
            }
        }
        ReplyMsg(&notice->msg);
    }

    for (unsigned i = 0; i < SSHD_MAX_UNAUTHENTICATED; i++)
    {
        struct PendingAdmission *slot = &PendingAdmissions[i];
        if (!slot->token || now - slot->since < SSHD_HANDOFF_TIMEOUT)
            continue;
        if (slot->accepted_fd >= 0 || !FindTaskByPID(slot->worker_id))
            retire_admission(slot);
        else if (slot->socket_id >= 0)
        {
            LONG fd = ObtainSocket(slot->socket_id, 0, 0, 0);
            if (fd >= 0)
            {
                CloseSocket(fd);
                slot->token = 0;
            }
            else if (Errno() == EWOULDBLOCK)
                slot->socket_id = -1; /* still counts until auth or exit */
        }
    }
}

static void destroy_admission_port(void)
{
    if (AdmissionPort)
    {
        struct Message *msg;

        RemPort(AdmissionPort);
        while ((msg = GetMsg(AdmissionPort)))
            ReplyMsg(msg); /* READY requests start with a refused socket ID */
        DeleteMsgPort(AdmissionPort);
        for (unsigned i = 0; i < SSHD_MAX_UNAUTHENTICATED; i++)
            if (PendingAdmissions[i].token)
                retire_admission(&PendingAdmissions[i]);
        CloseDevice((struct IORequest *)&AdmissionTimerReq);
    }
}

/* --- Utility: SHA-256 hex digest --- */
static void sha256_hex(const char *input, char *output)
{
    unsigned char hash[32];
    mbedtls_sha256((const unsigned char *)input, strnlen(input, 1024), hash, 0);

    int i;
    for (i = 0; i < 32; i++)
        sprintf(output + (i * 2), "%02x", hash[i]);
    output[64] = '\0';
}

/*
 * Start libssh. ssh_init() fails when libssh cannot seed its random
 * generator; it counts a failed call too, so balance it.
 */
static BOOL start_libssh(void)
{
    if (ssh_init() < 0)
    {
        ssh_finalize();
        Printf("sshd: cannot initialise libssh; "
               "is a random source (entropy.resource) present?\n");
        return FALSE;
    }
    return TRUE;
}

/* --- Host key generation using mbedTLS --- */
static BOOL generate_host_key(void)
{
    mbedtls_pk_context pk;
    mbedtls_entropy_context entropy;
    mbedtls_ctr_drbg_context ctr_drbg;
    const char pers[] = "aros_sshd_keygen";
    unsigned char buf[16384];
    int ret;
    BPTR fh;
    size_t pem_len;

    Printf("sshd: Generating RSA %ld-bit host key...\n", (long)RSA_KEY_BITS);

    mbedtls_pk_init(&pk);
    mbedtls_entropy_init(&entropy);
    mbedtls_ctr_drbg_init(&ctr_drbg);

    ret = mbedtls_ctr_drbg_seed(&ctr_drbg, mbedtls_entropy_func, &entropy,
                                 (const unsigned char *)pers, sizeof(pers) - 1);
    if (ret != 0) goto fail;

    ret = mbedtls_pk_setup(&pk, mbedtls_pk_info_from_type(MBEDTLS_PK_RSA));
    if (ret != 0) goto fail;

    ret = mbedtls_rsa_gen_key(mbedtls_pk_rsa(pk), mbedtls_ctr_drbg_random,
                               &ctr_drbg, RSA_KEY_BITS, 65537);
    if (ret != 0) goto fail;

    /* Write PEM to buffer */
    memset(buf, 0, sizeof(buf));
    ret = mbedtls_pk_write_key_pem(&pk, buf, sizeof(buf));
    if (ret != 0) goto fail;

    /* Ensure config directory exists */
    BPTR lock = CreateDir(SSHD_CONFIG_DIR);
    if (lock) UnLock(lock);
    lock = Lock(SSHD_CONFIG_DIR, SHARED_LOCK);
    if (!lock)
    {
        ret = -1;
        goto fail;
    }
    UnLock(lock);

    /* Save to file */
    fh = Open(SSHD_HOST_KEY, MODE_NEWFILE);
    if (!fh)
    {
        ret = -1;
        goto fail;
    }

    pem_len = strnlen((char *)buf, sizeof(buf));
    if (!pem_len || Write(fh, buf, pem_len) != (LONG)pem_len)
    {
        Close(fh);
        DeleteFile(SSHD_HOST_KEY);
        ret = -1;
        goto fail;
    }
    if (!Close(fh))
    {
        DeleteFile(SSHD_HOST_KEY);
        ret = -1;
        goto fail;
    }

    Printf("sshd: Host key saved to %s\n", (IPTR)SSHD_HOST_KEY);

    mbedtls_pk_free(&pk);
    mbedtls_ctr_drbg_free(&ctr_drbg);
    mbedtls_entropy_free(&entropy);
    return TRUE;

fail:
    Printf("sshd: Failed to create host key (error %ld)\n", (long)ret);
    mbedtls_pk_free(&pk);
    mbedtls_ctr_drbg_free(&ctr_drbg);
    mbedtls_entropy_free(&entropy);
    return FALSE;
}

/* --- Ensure host key exists --- */
static BOOL ensure_host_key(void)
{
    BPTR lock = Lock(SSHD_HOST_KEY, SHARED_LOCK);
    if (lock)
    {
        UnLock(lock);
        return TRUE;
    }
    return generate_host_key();
}

/* Per-session state handed to the libssh callbacks as userdata; libssh has
 * no server-side "is authenticated" query.
 *
 * Once a session has server callbacks (ssh_set_server_callbacks()), libssh
 * answers every message that no callback takes with ssh_message_reply_default()
 * and never queues it for ssh_message_get(): a channel open would be refused
 * ("administratively prohibited"). So the channel and its requests are taken
 * by callbacks too, and recorded here. */
struct ShellCon;
static void con_break(struct ShellCon *con);

struct SessionCtx {
    int authenticated;
    ssh_channel channel;                /* the session channel, one per connection */
    struct ssh_channel_callbacks_struct chan_cb;
    int got_shell;                      /* a shell or exec request was accepted */
    char *exec_cmd;                     /* exec: the command, strdup()ed */
    int pty;                            /* a pty was asked for: a terminal is at the other end */
    int cols, rows;                     /* the terminal's size, from pty-req and window-change */
    sftp_session sftp;                  /* the sftp subsystem, when asked for */
    struct ShellCon *con;               /* the console of the shell or command */
};

static void mark_authenticated(struct SessionCtx *ctx)
{
    if (!ctx->authenticated)
    {
        ctx->authenticated = 1;
        finish_admission();
    }
}

/* --- Public key authentication callback --- */
static int auth_pubkey_cb(ssh_session session, const char *user,
                          struct ssh_key_struct *pubkey,
                          char signature_state, void *userdata)
{
    (void)session;

    if (strcmp(user, "root") != 0)
        return SSH_AUTH_DENIED;

    /* Probe phase: accept any key type for further verification */
    if (signature_state == SSH_PUBLICKEY_STATE_NONE)
        return SSH_AUTH_SUCCESS;

    if (signature_state != SSH_PUBLICKEY_STATE_VALID)
        return SSH_AUTH_DENIED;

    /* Verify key against authorized_keys */
    BPTR fh = Open(SSHD_AUTH_KEYS, MODE_OLDFILE);
    if (!fh)
        return SSH_AUTH_DENIED;

    char line[MAX_LINE];
    BOOL found = FALSE;

    while (FGets(fh, line, sizeof(line)))
    {
        /* Strip newline */
        int len = strnlen(line, sizeof(line));
        while (len > 0 && (line[len-1] == '\n' || line[len-1] == '\r'))
            line[--len] = '\0';

        /* Skip comments and empty lines */
        if (line[0] == '#' || line[0] == '\0')
            continue;

        /* OpenSSH format: "type base64 comment" - extract base64 part */
        char *space1 = strchr(line, ' ');
        if (!space1) continue;

        char *b64_start = space1 + 1;
        char *space2 = strchr(b64_start, ' ');
        if (space2) *space2 = '\0';

        /* Determine key type from prefix */
        enum ssh_keytypes_e ktype = SSH_KEYTYPE_UNKNOWN;
        if (strncmp(line, "ssh-rsa", 7) == 0)
            ktype = SSH_KEYTYPE_RSA;
        else if (strncmp(line, "ssh-ed25519", 11) == 0)
            ktype = SSH_KEYTYPE_ED25519;
        else if (strncmp(line, "ecdsa-sha2", 10) == 0)
            ktype = SSH_KEYTYPE_ECDSA_P256;

        ssh_key ref_key = NULL;
        if (ssh_pki_import_pubkey_base64(b64_start, ktype, &ref_key) == SSH_OK)
        {
            if (ssh_key_cmp(pubkey, ref_key, SSH_KEY_CMP_PUBLIC) == 0)
                found = TRUE;
            ssh_key_free(ref_key);
        }

        if (found) break;
    }

    Close(fh);
    if (found)
        mark_authenticated(userdata);
    return found ? SSH_AUTH_SUCCESS : SSH_AUTH_DENIED;
}

/* --- Password authentication callback --- */
static int auth_password_cb(ssh_session session, const char *user,
                            const char *password, void *userdata)
{
    (void)session;

    if (strcmp(user, "root") != 0)
        return SSH_AUTH_DENIED;

    /* Password auth only if password file exists */
    BPTR fh = Open(SSHD_PASSWORD_FILE, MODE_OLDFILE);
    if (!fh)
        return SSH_AUTH_DENIED;

    char stored_hash[65] = {0};
    Read(fh, stored_hash, 64);
    Close(fh);
    stored_hash[64] = '\0';

    /* Strip any trailing whitespace */
    int len = strnlen(stored_hash, sizeof(stored_hash));
    while (len > 0 && (stored_hash[len-1] == '\n' || stored_hash[len-1] == '\r' || stored_hash[len-1] == ' '))
        stored_hash[--len] = '\0';

    /* Hash the provided password and compare */
    char computed_hash[65];
    sha256_hex(password, computed_hash);

    /* In constant time: how far two hashes agree must not show in how
     * long the answer takes */
    {
        unsigned char diff = (len == 64) ? 0 : 1;
        int k;

        for (k = 0; k < 64; k++)
            diff |= (unsigned char)(computed_hash[k] ^ stored_hash[k]);
        if (diff == 0)
        {
            mark_authenticated(userdata);
            return SSH_AUTH_SUCCESS;
        }
    }

    return SSH_AUTH_DENIED;
}

/* --- Channel callbacks: pty-req, shell, exec, window-change --- */
static int chan_pty_cb(ssh_session session, ssh_channel channel, const char *term,
                       int width, int height, int pxwidth, int pxheight, void *userdata)
{
    struct SessionCtx *ctx = userdata;

    (void)session; (void)channel; (void)term; (void)pxwidth; (void)pxheight;
    ctx->pty = 1;
    ctx->cols = width;
    ctx->rows = height;
    return 0;
}

static int chan_shell_cb(ssh_session session, ssh_channel channel, void *userdata)
{
    struct SessionCtx *ctx = userdata;

    (void)session; (void)channel;
    if (ctx->got_shell)
        return -1;
    ctx->got_shell = 1;
    return 0;
}

static int chan_exec_cb(ssh_session session, ssh_channel channel, const char *command,
                        void *userdata)
{
    struct SessionCtx *ctx = userdata;

    (void)session; (void)channel;
    if (ctx->got_shell || command == NULL || (ctx->exec_cmd = strdup(command)) == NULL)
        return -1;
    ctx->got_shell = 1;
    return 0;
}

/* A "signal" request (RFC 4254 6.9): AmigaDOS has one break for all of
 * them, ^C, as a terminal's ^C would send. */
static void chan_signal_cb(ssh_session session, ssh_channel channel,
                           const char *signal, void *userdata)
{
    struct SessionCtx *ctx = userdata;

    (void)session; (void)channel; (void)signal;
    if (ctx->con)
        con_break(ctx->con);
}

static int chan_winch_cb(ssh_session session, ssh_channel channel,
                         int width, int height, int pxwidth, int pxheight, void *userdata)
{
    struct SessionCtx *ctx = userdata;

    (void)session; (void)channel; (void)pxwidth; (void)pxheight;
    ctx->cols = width;
    ctx->rows = height;
    return 0;
}

/* The sftp subsystem: libssh's own SFTP server, on POSIX file calls
 * (posixc), so clients see Unix paths such as /RAM/x or /SYS/Prefs. It
 * serves file transfer for sftp, WinSCP and OpenSSH's scp, which speaks
 * SFTP since OpenSSH 9. */
static int chan_subsystem_cb(ssh_session session, ssh_channel channel,
                             const char *subsystem, void *userdata)
{
    struct SessionCtx *ctx = userdata;

    if (ctx->got_shell ||
        sftp_channel_default_subsystem_request(session, channel, subsystem,
                                               &ctx->sftp) != SSH_OK)
        return SSH_ERROR;
    ctx->got_shell = 1;
    return SSH_OK;
}

/* Channel data: the sftp server's while it runs (libssh's default
 * callback, which waits for a packet to be complete; patched in this
 * tree's libssh, see workbench/libs/libssh). Otherwise none of it is
 * taken here, and it stays for ssh_channel_read(). */
static int chan_data_cb(ssh_session session, ssh_channel channel, void *data,
                        uint32_t len, int is_stderr, void *userdata)
{
    struct SessionCtx *ctx = userdata;

    if (ctx->sftp == NULL)
        return 0;
    return sftp_channel_default_data_callback(session, channel, data, len,
                                              is_stderr, &ctx->sftp);
}

/* A session channel, once the client is authenticated: one per connection. */
static ssh_channel chan_open_cb(ssh_session session, void *userdata)
{
    struct SessionCtx *ctx = userdata;

    if (!ctx->authenticated || ctx->channel != NULL)
        return NULL;
    if ((ctx->channel = ssh_channel_new(session)) == NULL)
        return NULL;
    memset(&ctx->chan_cb, 0, sizeof(ctx->chan_cb));
    ctx->chan_cb.userdata = ctx;
    ctx->chan_cb.channel_pty_request_function = chan_pty_cb;
    ctx->chan_cb.channel_shell_request_function = chan_shell_cb;
    ctx->chan_cb.channel_exec_request_function = chan_exec_cb;
    ctx->chan_cb.channel_pty_window_change_function = chan_winch_cb;
    ctx->chan_cb.channel_subsystem_request_function = chan_subsystem_cb;
    ctx->chan_cb.channel_signal_function = chan_signal_cb;
    ctx->chan_cb.channel_data_function = chan_data_cb;
    ssh_callbacks_init(&ctx->chan_cb);
    ssh_set_channel_callbacks(ctx->channel, &ctx->chan_cb);
    return ctx->channel;
}

/* --- The interactive shell's console ---
 * The shell's input and output are file handles whose handler is this
 * session task: their packets come to con->port, and are answered from the
 * SSH channel. A pipe would not do: a read from PIPE: returns only when it
 * has filled its whole buffer (or at the end), and the shell reads its
 * commands through a buffer of 208 bytes at least, so it would see no line
 * until the client closed its input. Here a read is answered with what has
 * been typed, the handles are interactive (the shell prompts), and ^C
 * breaks the shell's command. */

#define CON_INMAX   2048
/* DOS returns fh_Arg1 in dp_Arg1. Tag the original input handle so a
 * later CLI cannot be mistaken for this one after its input is closed. */
#define CON_STDERR  1
#define CON_STDIN   2
#define CON_READQ   8

struct ShellCon {
    struct MsgPort   *port;             /* the handler port of both handles */
    ssh_channel       channel;
    struct SessionCtx *ctx;
    char              in[CON_INMAX];    /* typed, not yet read by the shell */
    int               ilen;
    struct DosPacket *readq[CON_READQ]; /* reads waiting for input */
    int               nread;
    int               opens;            /* handles of ours still open */
    BOOL              eof;              /* no more input */
    LONG              exit_rc;          /* the shell's return code as it closed */
    BOOL              linewise;         /* a read gets one line at most */
    BPTR              in_fh;            /* the input handle given to the shell or command */
    /* the line discipline, for a client that asked for a pty */
    char              line[512];
    int               len;
    int               esc;              /* 1 after ESC, 2 inside ESC [ ... */
    BOOL              last_cr;
};

/* Whether the console's handles say they are interactive. A shell without
 * a terminal at the other end (ssh host < script) is told no, so it
 * neither prompts nor announces its end, as a Unix shell reading a pipe
 * would not. A single command is told yes: the shell that starts it would
 * otherwise read ahead of a non-interactive input and swallow what the
 * command was to read. */
static LONG con_interactive(struct ShellCon *con)
{
    return (con->ctx->pty || !con->linewise) ? DOSTRUE : DOSFALSE;
}

/* ^C to what runs on the console. That is the CLI process whose standard
 * input is this console's handle: the command, or the shell a command runs
 * in. A command that neither reads nor writes the console (Wait 60) is
 * found that way. A queued read also identifies a live task until we reply. */
static void con_break(struct ShellCon *con)
{
    struct RootNode *root = DOSBase->dl_Root;
    struct Task *t = NULL;
    ULONG i, max;

    /* Keep a matched process alive through Signal(), including on SMP.
     * Inspect process fields only: DOS can already be freeing its CLI. */
    ObtainSemaphore(&root->rn_RootLock);
    max = MaxCli();
    for (i = 1; i <= max && !t; i++)
    {
        struct Process *pr = FindCliProc(i);
        if (pr && (pr->pr_ConsoleTask == con->port ||
                   (con->in_fh && pr->pr_CIS == con->in_fh)))
        {
            t = (struct Task *)pr;
            Signal(t, SIGBREAKF_CTRL_C);
        }
    }
    ReleaseSemaphore(&root->rn_RootLock);
    if (!t && con->nread && con->readq[0]->dp_Port)
    {
        t = con->readq[0]->dp_Port->mp_SigTask;
        if (t)
            Signal(t, SIGBREAKF_CTRL_C);
    }
}

/* The return code a shell holds, sampled from a packet's sender: a CLI
 * process that reads its next line, or closes its console as it ends,
 * holds the return code of the command it ran last. The sender waits for
 * the reply meanwhile, so its CLI structure stays put. */
static void con_sample_rc(struct ShellCon *con, struct DosPacket *dp)
{
    struct Task *t = dp->dp_Port ? dp->dp_Port->mp_SigTask : NULL;

    if (t && t->tc_Node.ln_Type == NT_PROCESS)
    {
        struct CommandLineInterface *cli =
            BADDR(((struct Process *)t)->pr_CLI);

        if (cli)
            con->exit_rc = cli->cli_ReturnCode;
    }
}

/* Answer the waiting reads from what has been typed, or with the end. */
static void con_serve_reads(struct ShellCon *con)
{
    while (con->nread > 0 && (con->ilen > 0 || con->eof))
    {
        struct DosPacket *dp = con->readq[0];
        LONG n = con->ilen < dp->dp_Arg3 ? con->ilen : dp->dp_Arg3;

        /* A shell gets a line per read, as from a console. When it starts
         * a command, RunCommand() puts the command's arguments into the
         * input buffer for ReadArgs(), and whatever the shell had read
         * beyond its line would be lost: a script sent in one piece ran
         * its first line only. */
        if (con->linewise)
        {
            char *nl = memchr(con->in, '\n', n);

            if (nl)
                n = nl - con->in + 1;
        }

        memcpy((APTR)dp->dp_Arg2, con->in, n);
        memmove(con->in, con->in + n, con->ilen - n);
        con->ilen -= n;
        memmove(con->readq, con->readq + 1, --con->nread * sizeof(con->readq[0]));
        ReplyPkt(dp, n, 0);
    }
}

/* Reserve space for the pending terminal line when Return submits it. */
static int con_input_room(const struct ShellCon *con)
{
    return CON_INMAX - con->ilen - con->len;
}

static void con_queue_input(struct ShellCon *con, const char *s, int n)
{
    if (n > CON_INMAX - con->ilen)
        n = CON_INMAX - con->ilen;
    memcpy(con->in + con->ilen, s, n);
    con->ilen += n;
}

/* What the client types. With a pty there is nothing at the other end to
 * echo or edit a line, so it is done here, and a line goes to the shell
 * when Return ends it. */
static void con_input(struct ShellCon *con, const char *in, int n)
{
    int i;

    if (!con->ctx->pty)
    {
        con_queue_input(con, in, n);
        con_serve_reads(con);
        return;
    }
    for (i = 0; i < n; i++)
    {
        unsigned char c = in[i];

        if (con->esc == 1) { con->esc = (c == '[' || c == 'O') ? 2 : 0; continue; }
        if (con->esc == 2) { if (c >= 0x40 && c <= 0x7e) con->esc = 0; continue; }
        if (c == 0x1b) { con->esc = 1; continue; }  /* cursor keys and the like: dropped */

        if (c == '\n' && con->last_cr) { con->last_cr = FALSE; continue; }
        con->last_cr = (c == '\r');
        if (c == '\r' || c == '\n')
        {
            ssh_channel_write(con->channel, "\r\n", 2);
            con->line[con->len++] = '\n';
            con_queue_input(con, con->line, con->len);
            con->len = 0;
        }
        else if (c == 0x7f || c == 0x08)
        {
            if (con->len > 0) { con->len--; ssh_channel_write(con->channel, "\b \b", 3); }
        }
        else if (c == 0x03)                         /* ^C: break the shell's command */
        {
            ssh_channel_write(con->channel, "^C\r\n", 4);
            con->len = 0;
            con_break(con);
        }
        else if (c == 0x04)                         /* ^D on an empty line: the end */
        {
            if (con->len == 0)
                con->eof = TRUE;
        }
        else if (c >= 0x20 && con->len < (int)sizeof(con->line) - 1)
        {
            con->line[con->len++] = c;
            ssh_channel_write(con->channel, (char *)&c, 1);
        }
    }
    con_serve_reads(con);
}

/* The shell's output: LF as CRLF for a terminal. */
static void con_output(struct ShellCon *con, const char *s, LONG n)
{
    LONG i, start = 0;

    if (!con->ctx->pty)
    {
        ssh_channel_write(con->channel, s, n);
        return;
    }
    for (i = 0; i < n; i++)
        if (s[i] == '\n')
        {
            if (i > start)
                ssh_channel_write(con->channel, s + start, i - start);
            ssh_channel_write(con->channel, "\r\n", 2);
            start = i + 1;
        }
    if (n > start)
        ssh_channel_write(con->channel, s + start, n - start);
}

/* The packets the shell and its commands send to their console. */
static void con_packets(struct ShellCon *con)
{
    struct Message *m;

    while ((m = GetMsg(con->port)) != NULL)
    {
        struct DosPacket *dp = (struct DosPacket *)m->mn_Node.ln_Name;

        switch (dp->dp_Type)
        {
        case ACTION_READ:
            con_sample_rc(con, dp);
            if (con->nread < CON_READQ)
            {
                con->readq[con->nread++] = dp;
                con_serve_reads(con);
            }
            else
                ReplyPkt(dp, -1, ERROR_OBJECT_IN_USE);
            break;
        case ACTION_WRITE:
            if (con->channel == NULL)
            {
                ReplyPkt(dp, dp->dp_Arg3, 0);
                break;
            }
            if ((dp->dp_Arg1 & CON_STDERR) && !con->ctx->pty)
                /* the command's error output, apart from its output */
                ssh_channel_write_stderr(con->channel,
                                         (const char *)dp->dp_Arg2,
                                         dp->dp_Arg3);
            else
                con_output(con, (const char *)dp->dp_Arg2, dp->dp_Arg3);
            ReplyPkt(dp, dp->dp_Arg3, 0);
            break;
        case ACTION_WAIT_CHAR:
            ReplyPkt(dp, con->ilen > 0 ? DOSTRUE : DOSFALSE, 0);
            break;
        case ACTION_FINDINPUT:                      /* Open("*") and the like */
        case ACTION_FINDOUTPUT:
        case ACTION_FINDUPDATE:
        {
            struct FileHandle *fh = BADDR(dp->dp_Arg1);

            fh->fh_Arg1 = (SIPTR)con;
            fh->fh_Interactive = con_interactive(con);
            con->opens++;
            ReplyPkt(dp, DOSTRUE, 0);
            break;
        }
        case ACTION_END:
            if (dp->dp_Arg1 & CON_STDIN)
                con->in_fh = BNULL;
            con_sample_rc(con, dp);
            con->opens--;
            ReplyPkt(dp, DOSTRUE, 0);
            break;
        case ACTION_SCREEN_MODE:                    /* raw or cooked: always cooked here */
            ReplyPkt(dp, DOSTRUE, 0);
            break;
        case ACTION_CHANGE_SIGNAL:
            /* Callers pass a port or a task, and later restore the old
             * value from Res2: acknowledged, and ^C keeps going to the
             * console's reader. */
            ReplyPkt(dp, DOSTRUE, 0);
            break;
        default:
            ReplyPkt(dp, DOSFALSE, ERROR_ACTION_NOT_KNOWN);
            break;
        }
    }
}

/* One of the handles served by this console. */

static BPTR con_handle(struct ShellCon *con, int stream_flag)
{
    struct FileHandle *fh = AllocDosObject(DOS_FILEHANDLE, NULL);

    if (fh == NULL)
        return BNULL;
    fh->fh_Type = con->port;
    fh->fh_Arg1 = (SIPTR)con | stream_flag;
    fh->fh_Interactive = con_interactive(con);
    con->opens++;
    return MKBADDR(fh);
}

/* The shell is started by a process of its own: SystemTags() waits for
 * the new CLI to take its start-up packet, and the CLI may first talk to
 * its console - this session task, which must be free to answer. */
struct ShellStart {
    struct Message msg;
    BPTR           in, out, err;
    const char    *cmd;     /* NULL: an interactive shell */
    LONG           rc;
};

static void shell_starter_entry(void)
{
    struct Process *me = (struct Process *)FindTask(NULL);
    struct ShellStart *ss;

    WaitPort(&me->pr_MsgPort);
    ss = (struct ShellStart *)GetMsg(&me->pr_MsgPort);
    if (ss->cmd)
    {
        /* One command, run to its end here while the session task serves
         * its console. A synchronous SystemTags() leaves the handles open,
         * so they are closed here, which is what ends the session's loop. */
        ss->rc = SystemTags(ss->cmd,
            SYS_Input,      (IPTR)ss->in,
            SYS_Output,     (IPTR)ss->out,
            SYS_Error,      (IPTR)ss->err,
            NP_WindowPtr,   (IPTR)-1,
            TAG_DONE);
        if (ss->rc != -1)
        {
            Close(ss->in);
            Close(ss->out);
            Close(ss->err);
        }
        return;
    }
    /* A new interactive CLI (CLI_NEWCLI) that takes its commands from its
     * input until that ends - a SYSTEM one would run one line and stop.
     * The handles are its, and it closes them when it ends. */
    ss->rc = SystemTags("",
        SYS_Input,      (IPTR)ss->in,
        SYS_Output,     (IPTR)ss->out,
        SYS_Error,      (IPTR)ss->err,
        SYS_CliType,    CLI_NEWCLI,
        SYS_UserShell,  TRUE,
        NP_WindowPtr,   (IPTR)-1,
        TAG_DONE);
}

/* --- A shell or a command over the channel ---
 * With cmd NULL an interactive shell, otherwise that one command; either
 * way its input and output are this session's console, so data flows both
 * ways while it runs (scp needs that) and binary data passes unchanged
 * when the client asked for no pty. Window changes arrive through
 * chan_winch_cb() while the channel is read, and land in ctx. */
static void handle_shell(ssh_session session, ssh_channel channel, ssh_event event,
                         struct SessionCtx *ctx, const char *cmd)
{
    struct ShellCon *con;
    BPTR in, out, err;
    char buf[BUF_SIZE];
    int fd = ssh_get_fd(session);
    BOOL in_eof_seen = FALSE, starter_done = FALSE, client_lost = FALSE;
    LONG last_break = -1;
    struct Process *starter = NULL;
    ULONG starter_id;
    struct ShellStart start = {0};

    if ((con = AllocVec(sizeof(*con), MEMF_ANY | MEMF_CLEAR)) == NULL ||
        (con->port = CreateMsgPort()) == NULL)
    {
        ssh_channel_write(channel, "Error: cannot start shell\r\n", 27);
        FreeVec(con);
        return;
    }
    con->channel = channel;
    con->ctx = ctx;
    con->linewise = (cmd == NULL);
    in = con_handle(con, CON_STDIN);
    con->in_fh = in;
    out = con_handle(con, 0);
    err = con_handle(con, CON_STDERR);
    if (in && out && err)
        starter = CreateNewProcTags(
            NP_Entry,     (IPTR)shell_starter_entry,
            NP_Name,      (IPTR)"sshd_shell_start",
            NP_WindowPtr, (IPTR)-1,
            NP_NotifyOnDeath, TRUE,
            NP_StackSize, 16384,
            TAG_DONE);
    if (starter == NULL)
    {
        ssh_channel_write(channel, "Error: cannot start shell\r\n", 27);
        if (in) FreeDosObject(DOS_FILEHANDLE, BADDR(in));
        if (out) FreeDosObject(DOS_FILEHANDLE, BADDR(out));
        if (err) FreeDosObject(DOS_FILEHANDLE, BADDR(err));
        DeleteMsgPort(con->port);
        FreeVec(con);
        return;
    }
    ctx->con = con;
    starter_id = GetETaskID(starter);
    start.msg.mn_Length = sizeof(start);
    start.in = in;
    start.out = out;
    start.err = err;
    start.cmd = cmd;
    PutMsg(&starter->pr_MsgPort, &start.msg);

    /* The starter can still execute this program's code after SystemTags
     * returns. Wait for its actual exit and for every console handle. */
    for (;;)
    {
        fd_set rfds;
        struct timeval tv = { 0, 200000 };
        ULONG sigs = (1UL << con->port->mp_SigBit) | SIGF_CHILD | SIGBREAKF_CTRL_C;
        BOOL watch_socket;

        con_packets(con);
        if (!starter_done && ChildStatus(starter_id) == CHILD_EXITED)
        {
            ChildFree(starter_id);
            starter_done = TRUE;
            if (start.rc == -1)
            {
                /* DOS did not take the three handles on launch failure. */
                FreeDosObject(DOS_FILEHANDLE, BADDR(in));
                FreeDosObject(DOS_FILEHANDLE, BADDR(out));
                FreeDosObject(DOS_FILEHANDLE, BADDR(err));
                con->opens -= 3;
            }
        }
        if (starter_done && con->opens == 0)
            break;

        if (!client_lost && ssh_channel_is_open(channel))
        {
            /* Only what the console can hold: a command that reads slowly
             * (an upload to a file) holds the client back instead of
             * losing what it sent */
            int room = con_input_room(con);
            int nbytes = 0;

            if (room > (int)sizeof(buf))
                room = sizeof(buf);
            if (room > 0)
                nbytes = ssh_channel_read_nonblocking(channel, buf, room, 0);

            if (nbytes > 0)
                con_input(con, buf, nbytes);
            if (nbytes == SSH_ERROR)
                client_lost = TRUE;
            if (nbytes == SSH_ERROR || !ssh_channel_is_open(channel) ||
                (ssh_channel_is_eof(channel) && !in_eof_seen))
            {
                /* No more input: the shell sees the end of its own, and
                 * what it writes until it ends still goes out. */
                in_eof_seen = TRUE;
                con->eof = TRUE;
                con_serve_reads(con);
            }
        }
        else if (!con->eof)
        {
            con->eof = TRUE;
            con_serve_reads(con);
        }

        if (client_lost || !ssh_channel_is_open(channel) ||
            !ssh_is_connected(session) ||
            (ssh_get_status(session) & (SSH_CLOSED | SSH_CLOSED_ERROR)))
        {
            struct DateStamp now;
            LONG second;

            client_lost = TRUE;
            con->channel = NULL;
            con->ilen = 0;
            con->eof = TRUE;
            DateStamp(&now);
            second = now.ds_Minute * 60 + now.ds_Tick / TICKS_PER_SECOND;
            if (second != last_break)
            {
                con_break(con);
                last_break = second;
            }
            con_serve_reads(con);
        }

        /* Leave a readable socket alone until the command makes room.
         * Console packets and the timer still wake WaitSelect(). */
        watch_socket = !client_lost && con_input_room(con) > 0;
        FD_ZERO(&rfds);
        if (watch_socket)
        {
            FD_SET(fd, &rfds);
            if (ssh_channel_poll(channel, 0) > 0)
                tv.tv_usec = 0;
        }
        LONG sel = WaitSelect(watch_socket ? fd + 1 : 0,
                         watch_socket ? &rfds : NULL, NULL, NULL, &tv, &sigs);
        if (sel < 0)
        {
            /* The socket failed: the client is gone; the console is still
               served (above) until what runs on it ends */
            if (client_lost)
                Delay(10); /* the socket library itself may be shutting down */
            client_lost = TRUE;
            sigs = 0;
        }
        else if (sel > 0 && FD_ISSET(fd, &rfds))
        {
            /* Let libssh take what came in. Once the client has sent the
             * end of its input (and only then: before, reading the channel
             * does this itself), reading the channel no longer does: the
             * client's channel close and disconnect would stay unread,
             * libssh would never see it go, and a command that ignores its
             * input (Wait 60) would outlive its client. A readable socket
             * with nothing in it is the peer's close itself. */
            char c;

            if ((in_eof_seen &&
                 ssh_event_dopoll(event, 0) == SSH_ERROR) ||
                recv(fd, &c, 1, MSG_PEEK | MSG_DONTWAIT) == 0)
                client_lost = TRUE;
        }
        if (sigs & SIGBREAKF_CTRL_C)
        {
            /* the daemon is stopping: end the shell's input */
            con->eof = TRUE;
            con_serve_reads(con);
            con_break(con);
        }
    }

    if (!client_lost && ssh_channel_is_open(channel))
    {
        LONG status = cmd ? start.rc : con->exit_rc;
        if (start.rc == -1)
        {
            static const char error[] = "Error: cannot start remote command or shell\r\n";
            ssh_channel_write(channel, error, sizeof(error) - 1);
            status = 127;
        }
        ssh_channel_request_send_exit_status(channel, status);
    }
    ctx->con = NULL;
    DeleteMsgPort(con->port);
    FreeVec(con);
}

/* --- Per-connection session handler --- */
static void handle_session(ssh_session session)
{
    struct ssh_server_callbacks_struct cb = {0};
    struct SessionCtx ctx = {0};

    ssh_channel channel;
    const char *exec_cmd;

    ctx.cols = 80;
    ctx.rows = 24;
    cb.auth_pubkey_function = auth_pubkey_cb;
    cb.auth_password_function = auth_password_cb;
    cb.channel_open_request_session_function = chan_open_cb;
    cb.userdata = &ctx;

    ssh_callbacks_init(&cb);
    ssh_set_server_callbacks(session, &cb);
    ssh_set_auth_methods(session, SSH_AUTH_METHOD_PUBLICKEY | SSH_AUTH_METHOD_PASSWORD);

    if (ssh_handle_key_exchange(session) != SSH_OK)
    {
        Printf("sshd: key exchange failed: %s\n", (IPTR)ssh_get_error(session));
        goto done;
    }

    /* Authentication, the session channel and its pty/shell/exec requests
     * all arrive through the callbacks: run the session until a shell or a
     * command is asked for, for a minute at most. */
    ssh_event event = ssh_event_new();
    if (event == NULL || ssh_event_add_session(event, session) != SSH_OK)
    {
        ssh_event_free(event);
        goto done;
    }

    int polls = 0;
    while (!ctx.got_shell && polls++ < 60)
    {
        if (ssh_event_dopoll(event, 1000) == SSH_ERROR)
            break;
    }

    if (ctx.sftp)
    {
        /* The sftp server runs from the data callback: keep the session
           going until the client closes the channel */
        while (ssh_channel_is_open(ctx.channel) &&
               !ssh_channel_is_eof(ctx.channel))
        {
            if (ssh_event_dopoll(event, 1000) == SSH_ERROR)
                break;
        }
        /* The client takes a session without an exit status as failed
           (OpenSSH's scp then returns 1 for a good transfer) */
        if (ssh_channel_is_open(ctx.channel))
            ssh_channel_request_send_exit_status(ctx.channel, 0);
        /* sftp_server_new() borrows the session channel. */
        sftp_server_free(ctx.sftp);
        ctx.sftp = NULL;
        goto cleanup_channel;
    }

    if (!ctx.authenticated)
    {
        Printf("sshd: authentication failed\n");
        goto cleanup_channel;
    }

    channel = ctx.channel;
    exec_cmd = ctx.exec_cmd;
    if (!channel || !ctx.got_shell) goto cleanup_channel;

    /* A command, or an interactive shell when none was given */
    handle_shell(session, channel, event, &ctx, exec_cmd);

cleanup_channel:
    ssh_event_remove_session(event, session);
    ssh_event_free(event);
    if (ctx.channel)
    {
        ssh_channel_send_eof(ctx.channel);
        ssh_channel_close(ctx.channel);
        ssh_channel_free(ctx.channel);
    }
    free(ctx.exec_cmd);

done:
    ssh_disconnect(session);
    ssh_free(session);
}

/* --- Sessions ---
 * Every session runs as a program instance of its own: the daemon parks the
 * accepted socket with ReleaseSocket() once the new instance is ready
 * to adopt it with ObtainSocket(). A
 * process sharing the daemon's code would share its C library bases (the
 * posixc descriptor table, its path mode), libssh's globals and mbedTLS's
 * random generator, none of them made for several processes at once: under
 * parallel sessions that ended in a double free. A fresh instance has its
 * own of everything, as a forked sshd does on Unix. */

/* Serve an accepted socket owned by this program's base. */
static void serve_socket(ssh_bind sshbind, LONG fd)
{
    ssh_session session = ssh_new();
    long kex_timeout = SSHD_KEX_TIMEOUT;

    if (session == NULL)
    {
        CloseSocket(fd);
        return;
    }

    if (ssh_options_set(session, SSH_OPTIONS_TIMEOUT, &kex_timeout) != SSH_OK)
    {
        CloseSocket(fd);
        ssh_free(session);
        return;
    }

    if (ssh_bind_accept_fd(sshbind, session, fd) != SSH_OK)
    {
        Printf("sshd: accept failed: %s\n", (IPTR)ssh_get_error(sshbind));
        CloseSocket(fd);
        ssh_free(session);
        return;
    }

    handle_session(session);
}

/* Where the session starts - its shell, its commands, the sftp server's
 * ".", and so where "scp file host:" puts a file - rather than the
 * daemon's own directory: ENV:SSH/Home, else SYS:. The lock the process
 * started with is unlocked here; the process ends with PRF_FREECURRDIR,
 * which unlocks the new one. */
static void enter_home(void)
{
    char home[256];
    BPTR lock = BNULL;

    if (GetVar(SSHD_HOME_VAR, home, sizeof(home), GVF_GLOBAL_ONLY) > 0)
        lock = Lock(home, SHARED_LOCK);
    if (lock == BNULL)
        lock = Lock(SSHD_HOME_DEFAULT, SHARED_LOCK);
    if (lock != BNULL)
        UnLock(CurrentDir(lock));
}

/* Adopt the descriptor in this process's socket base. */
static int run_session(LONG socket_id)
{
    ssh_bind sshbind;
    LONG fd;

    enter_home();
    if (!start_libssh())
        return RETURN_FAIL;
    sshbind = ssh_bind_new();
    if (sshbind == NULL)
    {
        ssh_finalize();
        return RETURN_FAIL;
    }
    ssh_bind_options_set(sshbind, SSH_BIND_OPTIONS_HOSTKEY, SSHD_HOST_KEY);
    ssh_bind_options_set(sshbind, SSH_BIND_OPTIONS_BANNER, SSHD_BANNER);

    fd = ObtainSocket(socket_id, 0, 0, 0);
    if (fd >= 0)
    {
        WorkerObtained = TRUE;
        serve_socket(sshbind, fd);      /* imports the host key itself */
    }
    else
        Printf("sshd: ObtainSocket failed (%ld)\n", (long)Errno());

    ssh_bind_free(sshbind);
    ssh_finalize();
    return fd >= 0 ? RETURN_OK : RETURN_FAIL;
}

/* This program's own file, to run again for every session. */
static char self_path[512];

/* Use a candidate path if a file is there */
static BOOL try_self(const char *path, size_t capacity)
{
    const char *end = memchr(path, '\0', capacity);
    BPTR lock;

    if (end == NULL || end == path || (size_t)(end - path) >= sizeof(self_path))
        return FALSE;
    lock = Lock(path, SHARED_LOCK);
    if (lock == BNULL)
        return FALSE;
    UnLock(lock);
    memcpy(self_path, path, end - path + 1);
    return TRUE;
}

/* The name the program was run by, if that is a full path; else its
 * directory and name - but a service manager may run it with its own
 * directory as the program directory, so each candidate must exist;
 * else where the service is installed. */
static BOOL find_self(void)
{
    char name[256];

    self_path[0] = 0;
    if (GetProgramName(name, sizeof(name)))
    {
        char path[512];

        if (strchr(name, ':') && try_self(name, sizeof(name)))
            return TRUE;
        if (NameFromLock(GetProgramDir(), path, sizeof(path)) &&
            AddPart(path, FilePart(name), sizeof(path)) && try_self(path, sizeof(path)))
            return TRUE;
    }
    return try_self(SSHD_SELF_DEFAULT, sizeof(SSHD_SELF_DEFAULT));
}

static void spawn_session(ssh_bind sshbind, LONG fd)
{
    struct PendingAdmission *slot = find_pending(0);
    IPTR reserve = SSHD_SESSION_MEMORY_EST;
    char cmd[sizeof(self_path) + 64];
    BPTR in, out;
    LONG rc = -1;

    for (unsigned i = 0; i < SSHD_MAX_UNAUTHENTICATED; i++)
        if (PendingAdmissions[i].token)
            reserve += SSHD_SESSION_MEMORY_EST;
    if (!slot || AvailMem(MEMF_ANY) < AdmissionMemoryFloor + reserve)
    {
        CloseSocket(fd);
        return;
    }
    if (!AdmissionPort)
    {
        serve_socket(sshbind, fd);
        return;
    }

    do {
        NextAdmissionToken++;
    } while (!NextAdmissionToken || find_pending(NextAdmissionToken));
    slot->token = NextAdmissionToken;
    slot->worker_id = 0;
    slot->accepted_fd = fd;
    slot->socket_id = -1;
    slot->since = admission_now();

    snprintf(cmd, sizeof(cmd), "\"%s\" -session-worker %lu %lu",
             self_path, (unsigned long)GetETaskID(DaemonTask),
             (unsigned long)slot->token);
    in = Open("NIL:", MODE_OLDFILE);
    out = Open("NIL:", MODE_NEWFILE);
    if (in && out)
        rc = SystemTags(cmd, SYS_Input, (IPTR)in, SYS_Output, (IPTR)out,
                        SYS_Asynch, TRUE, NP_Name, (IPTR)"sshd_session", TAG_DONE);
    if (rc == -1)
    {
        if (in) Close(in);
        if (out) Close(out);
        retire_admission(slot);
    }
}

/* --- Main --- */
int main(int argc, char **argv)
{
    int port = SSHD_PORT;
    LONG session_id = -1;
    ULONG daemon_id = 0;
    int i;

    /* Parse arguments */
    for (i = 1; i < argc; i++)
    {
        if (strcmp(argv[i], "-p") == 0 && i + 1 < argc)
            port = atoi(argv[++i]);
        else if (strcmp(argv[i], "-session-worker") == 0)
        {
            if (i + 2 >= argc)
                return RETURN_ERROR;
            daemon_id = strtoul(argv[++i], NULL, 10);
            WorkerToken = strtoul(argv[++i], NULL, 10);
            if (!daemon_id || !WorkerToken)
                return RETURN_ERROR;
        }
        else if (strcmp(argv[i], "-session") == 0 && i + 1 < argc)
            session_id = atol(argv[++i]);
        else if (strcmp(argv[i], "-V") == 0 || strcmp(argv[i], "--version") == 0)
        {
            Printf(SSHD_BANNER " (libssh %s, mbedTLS %s)\n",
                   (IPTR)ssh_version(0), (IPTR)MBEDTLS_VERSION_STRING);
            return RETURN_OK;
        }
        else if (strcmp(argv[i], "-h") == 0 || strcmp(argv[i], "?") == 0)
        {
            Printf(SSHD_BANNER "\n");
            Printf("Usage: sshd [-p port] [-V]\n");
            return RETURN_OK;
        }
    }

    DaemonTask = FindTask(NULL);
    DaemonSocketBase = OpenLibrary("bsdsocket.library", 4);
    if (!DaemonSocketBase)
    {
        Printf("sshd: Cannot open bsdsocket.library v4\n");
        return RETURN_FAIL;
    }

    if (daemon_id || session_id >= 0)
    {
        int rc = RETURN_FAIL;
        if (daemon_id)
        {
            snprintf(AdmissionPortName, sizeof(AdmissionPortName),
                     SSHD_PORT_NAME, (unsigned long)daemon_id);
            WorkerReply = CreateMsgPort();
            session_id = WorkerReply ? worker_notice(TRUE) : -1;
        }
        if (session_id >= 0)
            rc = run_session(session_id);
        finish_admission();
        CloseLibrary(DaemonSocketBase);
        return rc;
    }
    if (!find_self())
        Printf("sshd: cannot find its own file; sessions run inline\n");

    /* Ensure host key exists */
    if (!ensure_host_key())
    {
        CloseLibrary(DaemonSocketBase);
        return RETURN_FAIL;
    }

    if (!start_libssh())
    {
        CloseLibrary(DaemonSocketBase);
        return RETURN_FAIL;
    }

    ssh_bind sshbind = ssh_bind_new();
    if (!sshbind)
    {
        Printf("sshd: Cannot create SSH bind\n");
        ssh_finalize();
        CloseLibrary(DaemonSocketBase);
        return RETURN_FAIL;
    }

    char port_str[8];
    sprintf(port_str, "%d", port);

    ssh_bind_options_set(sshbind, SSH_BIND_OPTIONS_BINDPORT_STR, port_str);
    ssh_bind_options_set(sshbind, SSH_BIND_OPTIONS_HOSTKEY, SSHD_HOST_KEY);
    ssh_bind_options_set(sshbind, SSH_BIND_OPTIONS_BANNER, SSHD_BANNER);

    if (ssh_bind_listen(sshbind) < 0)
    {
        Printf("sshd: Listen failed: %s\n", (IPTR)ssh_get_error(sshbind));
        ssh_bind_free(sshbind);
        ssh_finalize();
        CloseLibrary(DaemonSocketBase);
        return RETURN_FAIL;
    }

    AdmissionMemoryFloor = AvailMem(MEMF_ANY) / SSHD_MEMORY_SHARE;
    if (AdmissionMemoryFloor < SSHD_MIN_MEMORY_FLOOR)
        AdmissionMemoryFloor = SSHD_MIN_MEMORY_FLOOR;

    if (self_path[0] && OpenDevice(TIMERNAME, UNIT_MICROHZ,
                                   (struct IORequest *)&AdmissionTimerReq, 0) == 0)
    {
        TimerBase = AdmissionTimerReq.tr_node.io_Device;
        if (!create_admission_port())
            CloseDevice((struct IORequest *)&AdmissionTimerReq);
    }
    if (!AdmissionPort)
        Printf("sshd: serving one connection at a time\n");

    Printf("sshd: " SSHD_BANNER " listening on port %ld\n", (long)port);

    /*
     * Register with netservices.library when it is present, so the stack's
     * service manager can run us from db/services.d/sshd and drive us across a
     * configuration reload and a clean shutdown.  Started from a plain CLI
     * (no stack service manager) this simply doesn't register and CTRL-C still
     * works.  We ask for the reconfigure-begin/end and stop signals; on begin
     * we only pause accepting (we must NOT call into the stack while it holds
     * its reload fence), on end we resume, on stop we exit.
     */
    BYTE  sStop  = AllocSignal(-1);
    BYTE  sBegin = AllocSignal(-1);
    BYTE  sEnd   = AllocSignal(-1);
    ULONG mStop  = (sStop  >= 0) ? (1UL << sStop)  : 0;
    ULONG mBegin = (sBegin >= 0) ? (1UL << sBegin) : 0;
    ULONG mEnd   = (sEnd   >= 0) ? (1UL << sEnd)   : 0;
    ULONG mAdmission = AdmissionPort ? (1UL << AdmissionPort->mp_SigBit) : 0;
    APTR  nshandle = NULL;
    BOOL  paused = FALSE;

    NetServicesBase = OpenLibrary(NETSERVICESNAME, 0);
    if (NetServicesBase)
    {
        struct TagItem nstags[] = {
            { NETSERVICE_Name,             (IPTR)"sshd" },
            { NETSERVICE_Order,            (IPTR)NSPRI_RCDAEMONS },
            { NETSERVICE_ReconfigBeginSig, (IPTR)sBegin },
            { NETSERVICE_ReconfigEndSig,   (IPTR)sEnd },
            { NETSERVICE_StopSig,          (IPTR)sStop },
            { TAG_DONE, 0 }
        };
        nshandle = RegisterNetService(nstags);
    }
    if (nshandle)
        Printf("sshd: registered as a network service\n");
    else
        Printf("sshd: Press CTRL-C to shutdown\n");

    /* Accept loop.  Existing sessions run in their own processes, unaffected. */
    while (!g_shutdown)
    {
        ULONG sigs;
        int bind_fd = -1;
        int sel = 0;
        fd_set rfds;

        if (paused)
            sigs = Wait(mStop | mBegin | mEnd | SIGBREAKF_CTRL_C);
        else
        {
            struct timeval tv;
            ULONG sigmask = mStop | mBegin | mEnd | mAdmission | SIGBREAKF_CTRL_C;

            bind_fd = ssh_bind_get_fd(sshbind);
            FD_ZERO(&rfds);
            FD_SET(bind_fd, &rfds);
            tv.tv_sec = 1;
            tv.tv_usec = 0;

            /* WaitSelect also returns when one of the requested signals fires;
             * sigmask comes back holding the signals that were received. */
            sel = WaitSelect(bind_fd + 1, &rfds, NULL, NULL, &tv, &sigmask);
            sigs = sigmask;
        }

        if (sigs & (mStop | SIGBREAKF_CTRL_C))
            break;
        if (sigs & mBegin)
            paused = TRUE;
        if (sigs & mEnd)
            paused = FALSE;
        if (paused)
            continue;

        if (AdmissionPort)
            service_admissions();
        if (sel > 0 && FD_ISSET(bind_fd, &rfds))
        {
            LONG fd = accept(bind_fd, NULL, NULL);
            if (fd >= 0)
                spawn_session(sshbind, fd);
        }
    }

    ssh_bind_free(sshbind); /* free a descriptor before reclaiming handoffs */
    destroy_admission_port();

    if (nshandle)
        UnregisterNetService(nshandle);
    if (NetServicesBase)
        CloseLibrary(NetServicesBase);
    if (sStop  >= 0) FreeSignal(sStop);
    if (sBegin >= 0) FreeSignal(sBegin);
    if (sEnd   >= 0) FreeSignal(sEnd);

    ssh_finalize();
    CloseLibrary(DaemonSocketBase);

    Printf("sshd: Stopped\n");
    return RETURN_OK;
}
