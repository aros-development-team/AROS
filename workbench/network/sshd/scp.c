/*
    Copyright (C) 2026, The AROS Development Team. All rights reserved.

    Desc: The remote end of scp: what a client's "scp" runs on this machine.

    A client copying to or from this machine logs in through sshd and runs
    "scp -t <target>" (receive) or "scp -f <source>..." (send) here, and
    the two ends speak the classic rcp/scp protocol over the command's
    standard input and output:

        C<mode> <size> <name>\n   a file follows, <size> bytes, then \0
        D<mode> 0 <name>\n        enter a directory (with -r)
        E\n                       leave it
        T<mtime> 0 <atime> 0\n    times of the next file or directory (-p)
        \1<text>\n, \2<text>\n    a warning, a fatal error

    and every line and every file is answered with a single \0 (or \1/\2
    and a message). It is a command of its own rather than part of sshd, as
    elsewhere: sshd runs it like any command, and it can be tested without
    a network by feeding it the protocol on its input.

    OpenSSH 9 and later speak SFTP by default; use "scp -O" there. AROS's
    own "ssh -put"/"ssh -get" speak this protocol already.

    Paths are AROS paths, passed on unchanged ("RAM:x", "SYS:Prefs").
*/

#include <proto/exec.h>
#include <proto/dos.h>
#include <dos/dos.h>
#include <dos/dosextens.h>

#include <stdlib.h>
#include <string.h>
#include <stdio.h>

static const char version[] __attribute__((used)) = "$VER: scp 1.0 (29.11.2026)";

#define SCP_BUF     8192
#define SCP_LINE    1024

/* Seconds between the Unix epoch and AROS's (1 January 1978) */
#define UNIX_TO_AROS    252460800UL

static BPTR in, out;
static int  opt_r, opt_p, opt_v, opt_d;
static int  errors;
static UBYTE buf[SCP_BUF];

/* --- the stream --- */

static int read_full(void *dst, LONG len)
{
    UBYTE *d = dst;

    while (len > 0)
    {
        LONG n = Read(in, d, len);

        if (n <= 0)
            return 0;
        d += n;
        len -= n;
    }
    return 1;
}

static int write_full(const void *src, LONG len)
{
    const UBYTE *s = src;

    while (len > 0)
    {
        LONG n = Write(out, (APTR)s, len);

        if (n <= 0)
            return 0;
        s += n;
        len -= n;
    }
    return 1;
}

/* Standard output is the protocol stream: messages for a person go to
   the error stream, and only if it is a different one */
static void note(const char *a, const char *b)
{
    BPTR err = ErrorOutput();

    if (err == BNULL || err == out)
        return;
    FPuts(err, a);
    FPuts(err, b);
    FPuts(err, "\n");
}

static int ack(void)
{
    return write_full("", 1);
}

/* A warning (\1) the other end reports and goes on after, or a fatal
   error (\2) that ends the transfer */
static void report(int fatal, const char *what, const char *name)
{
    char msg[SCP_LINE];
    int n = snprintf(msg, sizeof(msg), "%cscp: %s: %s\n",
                     fatal ? 2 : 1, name ? name : "", what);

    if (n > (int)sizeof(msg) - 1)
        n = sizeof(msg) - 1;
    write_full(msg, n);
    errors++;
}

static const char *dos_error(void)
{
    static char text[80];

    Fault(IoErr(), NULL, text, sizeof(text));
    return text;
}

/* One protocol line, without its \n. 0 at the end of the input. */
static int read_line(char *line, int max)
{
    int n = 0;

    for (;;)
    {
        char c;

        if (Read(in, &c, 1) != 1)
            return 0;
        if (c == '\n')
            break;
        if (n < max - 1)
            line[n++] = c;
    }
    line[n] = 0;
    return 1;
}

/* What the other end answered: 0 fine, 1 warning, 2 fatal, -1 gone */
static int read_ack(void)
{
    UBYTE c;
    char line[SCP_LINE];

    if (Read(in, &c, 1) != 1)
        return -1;
    if (c == 0)
        return 0;
    if (c == 1 || c == 2)
    {
        if (read_line(line, sizeof(line)) && opt_v)
            note("scp: remote: ", line);
        return c;
    }
    return 2;
}

/* --- receiving (-t) --- */

static int is_dir(const char *path)
{
    BPTR lock = Lock(path, SHARED_LOCK);
    struct FileInfoBlock *fib;
    int dir = 0;

    if (!lock)
        return 0;
    if ((fib = AllocDosObject(DOS_FIB, NULL)) != NULL)
    {
        if (Examine(lock, fib))
            dir = fib->fib_DirEntryType > 0;
        FreeDosObject(DOS_FIB, fib);
    }
    UnLock(lock);
    return dir;
}

static void set_date(const char *path, ULONG unixtime)
{
    struct DateStamp ds;
    ULONG t;

    if (unixtime < UNIX_TO_AROS)
        return;
    t = unixtime - UNIX_TO_AROS;
    ds.ds_Days = t / 86400;
    ds.ds_Minute = (t % 86400) / 60;
    ds.ds_Tick = (t % 60) * TICKS_PER_SECOND;
    SetFileDate(path, &ds);
}

/* A name from the other end may not climb out of the target */
static int safe_name(const char *name)
{
    return *name && strcmp(name, ".") && strcmp(name, "..") &&
           !strchr(name, '/') && !strchr(name, ':');
}

static int sink(const char *target, int depth)
{
    char line[SCP_LINE];
    int target_dir = is_dir(target);
    ULONG mtime = 0;
    int have_time = 0;

    if (opt_d && !target_dir)
    {
        report(1, "not a directory", target);
        return 0;
    }
    ack();

    while (read_line(line, sizeof(line)))
    {
        char path[SCP_LINE];
        char *p, *name;
        unsigned long size;

        switch (line[0])
        {
        case 1:                         /* warnings and errors of the other end */
        case 2:
            note("scp: remote: ", line + 1);
            if (line[0] == 2)
                return 0;
            continue;

        case 'E':                       /* the end of a directory */
            ack();
            return 1;

        case 'T':
            mtime = strtoul(line + 1, NULL, 10);
            have_time = 1;
            ack();
            continue;

        case 'C':
        case 'D':
            break;

        default:
            report(1, "protocol error", line);
            return 0;
        }

        /* <mode> <size> <name> */
        p = line + 1;
        strtoul(p, &p, 8);
        size = strtoul(p, &p, 10);
        while (*p == ' ')
            p++;
        name = p;
        if (!safe_name(name))
        {
            report(1, "refusing that name", name);
            return 0;
        }

        if (target_dir)
        {
            strncpy(path, target, sizeof(path) - 1);
            path[sizeof(path) - 1] = 0;
            if (!AddPart(path, name, sizeof(path)))
            {
                report(1, "path too long", name);
                return 0;
            }
        }
        else
        {
            strncpy(path, target, sizeof(path) - 1);
            path[sizeof(path) - 1] = 0;
        }

        if (line[0] == 'D')
        {
            BPTR lock;

            if (!opt_r)
            {
                report(1, "received a directory without -r", name);
                return 0;
            }
            if (!is_dir(path))
            {
                /* A warning, not the end: the sender sees it as the answer
                   to its D line and leaves this directory out */
                if ((lock = CreateDir(path)) == BNULL)
                {
                    report(0, dos_error(), path);
                    have_time = 0;
                    continue;
                }
                UnLock(lock);
            }
            if (!sink(path, depth + 1))
                return 0;
            if (have_time && opt_p)
                set_date(path, mtime);
            have_time = 0;
            continue;
        }

        /* A file: its bytes, then the sender's \0 */
        {
            BPTR fh = Open(path, MODE_NEWFILE);
            unsigned long left = size;
            int failed = 0;
            char err[80] = "";

            if (fh == BNULL)
            {
                /* The answer to the C line: the sender sends no data */
                report(0, dos_error(), path);
                have_time = 0;
                continue;
            }
            ack();
            while (left > 0)
            {
                LONG chunk = left > SCP_BUF ? SCP_BUF : left;

                if (!read_full(buf, chunk))
                {
                    Close(fh);
                    return 0;
                }
                if (!failed && Write(fh, buf, chunk) != chunk)
                {
                    failed = 1;
                    strncpy(err, dos_error(), sizeof(err) - 1);
                }
                left -= chunk;
            }
            if (!Close(fh) && !failed)
            {
                failed = 1;
                strncpy(err, dos_error(), sizeof(err) - 1);
            }
            if (read_ack() < 0)
                return 0;
            if (failed)
                report(0, err, path);
            else
            {
                if (have_time && opt_p)
                    set_date(path, mtime);
                ack();
            }
            have_time = 0;
        }
    }

    /* The end of the input: fine at the top, an error inside a directory */
    return depth == 0;
}

/* --- sending (-f) --- */

static ULONG aros_to_unix(const struct DateStamp *ds)
{
    return UNIX_TO_AROS + ds->ds_Days * 86400UL + ds->ds_Minute * 60UL +
           ds->ds_Tick / TICKS_PER_SECOND;
}

/* Each returns what the receiver answered (read_ack()): 0 go on with it,
   1 a warning (leave this one out, go on with the rest), 2 or -1 stop */
static int send_times(const struct FileInfoBlock *fib)
{
    char line[64];
    ULONG t = aros_to_unix(&fib->fib_Date);
    int n = snprintf(line, sizeof(line), "T%lu 0 %lu 0\n",
                     (unsigned long)t, (unsigned long)t);

    return write_full(line, n) ? read_ack() : -1;
}

static int source(const char *path, const char *as);

static int send_dir(const char *path, const char *as, BPTR lock,
                    struct FileInfoBlock *fib)
{
    char line[SCP_LINE];
    struct FileInfoBlock *entry;
    int n, rc, ok = 1;

    if (opt_p && (rc = send_times(fib)) != 0)
        return rc == 1;
    n = snprintf(line, sizeof(line), "D0755 0 %s\n", as);
    rc = write_full(line, n) ? read_ack() : -1;
    if (rc != 0)
        return rc == 1;             /* a refused directory: the rest goes on */

    if ((entry = AllocDosObject(DOS_FIB, NULL)) == NULL)
        return 0;
    if (Examine(lock, entry))
    {
        while (ok && ExNext(lock, entry))
        {
            char child[SCP_LINE];

            strncpy(child, path, sizeof(child) - 1);
            child[sizeof(child) - 1] = 0;
            if (AddPart(child, entry->fib_FileName, sizeof(child)))
                ok = source(child, entry->fib_FileName);
        }
    }
    FreeDosObject(DOS_FIB, entry);
    return ok && write_full("E\n", 2) && read_ack() == 0;
}

/* "as" is the name the other end gets: what follows the last '/' of what
   it asked for, which an OpenSSH client checks the reply against. */
static int source(const char *path, const char *as)
{
    BPTR lock = Lock(path, SHARED_LOCK);
    struct FileInfoBlock *fib;
    char line[SCP_LINE];
    int ok = 1;

    if (!lock)
    {
        report(0, dos_error(), path);
        return 1;                       /* a warning: go on with the rest */
    }
    if ((fib = AllocDosObject(DOS_FIB, NULL)) == NULL || !Examine(lock, fib))
    {
        report(0, dos_error(), path);
        if (fib)
            FreeDosObject(DOS_FIB, fib);
        UnLock(lock);
        return 1;
    }

    if (fib->fib_DirEntryType > 0)
    {
        if (opt_r)
            ok = send_dir(path, as, lock, fib);
        else
            report(0, "is a directory (use -r)", path);
    }
    else
    {
        BPTR dup = DupLock(lock);
        BPTR fh = dup ? OpenFromLock(dup) : BNULL;
        ULONG left = fib->fib_Size;
        int n;

        if (fh == BNULL)
        {
            report(0, dos_error(), path);
            if (dup)
                UnLock(dup);
        }
        else
        {
            int rc = 0, readerr = 0;
            char err[80] = "";

            if (opt_p)
                rc = send_times(fib);
            if (rc == 0)
            {
                n = snprintf(line, sizeof(line), "C0644 %lu %s\n",
                             (unsigned long)fib->fib_Size, as);
                rc = write_full(line, n) ? read_ack() : -1;
            }
            /* rc 1: the receiver refused this file; leave it, go on */
            ok = rc == 0 || rc == 1;
            while (rc == 0 && ok && left > 0)
            {
                LONG chunk = left > SCP_BUF ? SCP_BUF : left;
                LONG got = readerr ? 0 : Read(fh, buf, chunk);

                if (got < chunk)
                {
                    /* The size is promised: pad with zeros to stay in
                       step, and end with an error instead of \0 */
                    if (!readerr)
                    {
                        readerr = 1;
                        strncpy(err, got < 0 ? dos_error() :
                                "file shrank while being read",
                                sizeof(err) - 1);
                    }
                    memset(buf + (got > 0 ? got : 0), 0,
                           chunk - (got > 0 ? got : 0));
                }
                ok = write_full(buf, chunk);
                left -= chunk;
            }
            Close(fh);
            if (rc == 0 && ok)
            {
                if (readerr)
                    report(0, err, path);
                else
                    ok = ack();
                if (ok)
                {
                    int r = read_ack();     /* 1: a warning, counted */

                    ok = r == 0 || r == 1;
                }
            }
        }
    }

    FreeDosObject(DOS_FIB, fib);
    UnLock(lock);
    return ok;
}

/* --- arguments --- */

/* A client may quote a remote path for a Unix shell, and a person may
   write it the Unix way: "/RAM/x/y" is RAM:x/y. AROS paths pass as they
   are. */
static char *remote_path(char *s)
{
    size_t n = strlen(s);
    char *slash;

    if (n >= 2 && ((s[0] == '\'' && s[n - 1] == '\'') ||
                   (s[0] == '"' && s[n - 1] == '"')))
    {
        s[n - 1] = 0;
        s++;
    }
    if (s[0] == '/' && s[1] && !strchr(s, ':'))
    {
        s++;
        if ((slash = strchr(s, '/')) != NULL)
            *slash = ':';
        else
        {
            /* "/RAM" alone: the volume itself */
            static char vol[SCP_LINE];

            snprintf(vol, sizeof(vol), "%s:", s);
            return vol;
        }
    }
    return s;
}

static const char *last_part(const char *asked)
{
    const char *slash = strrchr(asked, '/');

    return slash ? slash + 1 : asked;
}

int main(int argc, char **argv)
{
    int to = 0, from = 0, i;

    in = Input();
    out = Output();

    for (i = 1; i < argc && argv[i][0] == '-' && argv[i][1]; i++)
    {
        char *o;

        if (!strcmp(argv[i], "--"))
        {
            i++;
            break;
        }
        for (o = argv[i] + 1; *o; o++)
            switch (*o)
            {
            case 't': to = 1; break;
            case 'f': from = 1; break;
            case 'r': opt_r = 1; break;
            case 'p': opt_p = 1; break;
            case 'v': opt_v = 1; break;
            case 'd': opt_d = 1; break;
            default:  break;    /* -q, -C and the like do not matter here */
            }
    }

    if (to == from || (to && argc - i != 1) || (from && i >= argc))
    {
        PutStr("usage: scp -t [-r] [-p] [-d] <target>\n"
               "       scp -f [-r] [-p] <source>...\n"
               "The remote end of scp, run through sshd. From another machine:\n"
               "  scp -O file user@host:RAM:   (OpenSSH 9+ needs -O)\n");
        return RETURN_ERROR;
    }

    if (to)
        return sink(remote_path(argv[i]), 0) && !errors ? RETURN_OK : RETURN_ERROR;

    if (read_ack() != 0)                /* the receiver is ready */
        return RETURN_ERROR;
    for (; i < argc; i++)
    {
        char asked[SCP_LINE];
        const char *as;

        strncpy(asked, argv[i], sizeof(asked) - 1);
        asked[sizeof(asked) - 1] = 0;
        as = last_part(asked);
        if (*as == '\'' || *as == '"')
            as++;
        {
            /* the name without a closing quote */
            static char name[SCP_LINE];
            size_t n;

            strncpy(name, as, sizeof(name) - 1);
            name[sizeof(name) - 1] = 0;
            n = strlen(name);
            if (n && (name[n - 1] == '\'' || name[n - 1] == '"'))
                name[n - 1] = 0;
            if (!source(remote_path(argv[i]), name))
                return RETURN_ERROR;
        }
    }
    return errors ? RETURN_ERROR : RETURN_OK;
}
