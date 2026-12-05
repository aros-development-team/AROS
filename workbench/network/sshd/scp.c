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
#include <dos/dos64.h>
#include <dos/dosextens.h>
#include <proto/dos64.h>

#include <stdlib.h>
#include <string.h>
#include <stdio.h>

static const char version[] __attribute__((used)) = "$VER: scp 1.0 (29.11.2026)";

#define SCP_BUF     8192
#define SCP_LINE    1024
#define SCP_MAX_DEPTH 64

/* Recursive directory transfers keep their sizeable line/path buffers here,
   rather than consuming another couple of kilobytes of task stack per level. */
struct ScpLevel
{
    char line[SCP_LINE];
    char path[SCP_LINE];
};

static struct ScpLevel *levels[SCP_MAX_DEPTH + 1];

static int ensure_level(int depth)
{
    if (depth < 0 || depth > SCP_MAX_DEPTH)
        return 0;
    if (levels[depth] == NULL)
        levels[depth] = AllocVec(sizeof(*levels[depth]), MEMF_ANY | MEMF_CLEAR);
    return levels[depth] != NULL;
}

static void free_levels(void)
{
    int depth;

    for (depth = 0; depth <= SCP_MAX_DEPTH; depth++)
        if (levels[depth] != NULL)
            FreeVec(levels[depth]);
}

/* sshd starts commands with the shell's default stack. Keep the bounded
   directory recursion on a stack sized for its small per-level frames. */
ULONG __stack = 65536;

/* Seconds between the Unix epoch and AROS's (1 January 1978) */
#define UNIX_TO_AROS    252460800UL

static BPTR in, out;
static int  opt_r, opt_p, opt_v, opt_d;
static int  errors;
static UBYTE buf[SCP_BUF];
static char report_msg[SCP_LINE];
static char ack_line[SCP_LINE];
struct Library *DOS64Base;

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
    char *msg = report_msg;
    int n = snprintf(msg, SCP_LINE, "%cscp: %s: %s\n",
                     fatal ? 2 : 1, name ? name : "", what);

    int i;

    if (n > SCP_LINE - 1)
    {
        n = SCP_LINE - 1;
        msg[n - 1] = '\n';
    }
    /* One record: a newline inside a name would end it early and the rest
       would be read as further records (OpenSSH escapes it the same way) */
    for (i = 1; i < n - 1; i++)
        if (msg[i] == '\n' || msg[i] == '\r')
            msg[i] = '?';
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

    if (Read(in, &c, 1) != 1)
        return -1;
    if (c == 0)
        return 0;
    if (c == 1 || c == 2)
    {
        if (read_line(ack_line, sizeof(ack_line)) && opt_v)
            note("scp: remote: ", ack_line);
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
    struct ScpLevel *level;
    int target_dir;
    ULONG mtime = 0;
    int have_time = 0;

    if (!ensure_level(depth))
    {
        report(depth == 0 ? 2 : 0, "not enough memory for transfer", target);
        return depth != 0;
    }
    level = levels[depth];
    target_dir = is_dir(target);

    if (opt_d && !target_dir)
    {
        report(1, "not a directory", target);
        return 0;
    }
    ack();

    while (read_line(level->line, sizeof(level->line)))
    {
        char *path = level->path;
        char *p, *name;
        unsigned long long size;

        switch (level->line[0])
        {
        case 1:                         /* warnings and errors of the other end */
        case 2:
            note("scp: remote: ", level->line + 1);
            if (level->line[0] == 2)
                return 0;
            continue;

        case 'E':                       /* the end of a directory */
            ack();
            return 1;

        case 'T':
            mtime = strtoul(level->line + 1, NULL, 10);
            have_time = 1;
            ack();
            continue;

        case 'C':
        case 'D':
            break;

        default:
            report(1, "protocol error", level->line);
            return 0;
        }

        /* <mode> <size> <name> */
        p = level->line + 1;
        strtoul(p, &p, 8);
        size = strtoull(p, &p, 10);
        while (*p == ' ')
            p++;
        name = p;
        if (!safe_name(name))
        {
            report(1, "refusing that name", name);
            return 0;
        }

        if (snprintf(path, SCP_LINE, "%s", target) >= SCP_LINE ||
            (target_dir && !AddPart(path, name, SCP_LINE)))
        {
            report(1, "path too long", name);
            return 0;
        }

        if (level->line[0] == 'D')
        {
            if (!opt_r)
            {
                report(1, "received a directory without -r", name);
                return 0;
            }
            if (depth >= SCP_MAX_DEPTH)
            {
                /* This answers the D record; its sender then leaves the
                   whole directory out and continues with the next entry. */
                report(0, "directory nesting limit exceeded", name);
                have_time = 0;
                continue;
            }
            if (!is_dir(path))
            {
                /* A warning, not the end: the sender sees it as the answer
                   to its D line and leaves this directory out */
                BPTR lock = CreateDir(path);

                if (lock == BNULL)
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
            BPTR fh;
            unsigned long left;

            if (size > 0xFFFFFFFFULL)
            {
                /* AmigaDOS file sizes are 32 bits: refused in the answer
                   to the C line, so the sender keeps its data */
                report(0, "file too large", name);
                have_time = 0;
                continue;
            }
            left = (unsigned long)size;
            fh = Open(path, MODE_NEWFILE);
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
                    snprintf(err, sizeof(err), "%s", dos_error());
                }
                left -= chunk;
            }
            if (!Close(fh) && !failed)
            {
                failed = 1;
                snprintf(err, sizeof(err), "%s", dos_error());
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

static int source(const char *path, const char *as, int depth);

static int send_dir(const char *path, const char *as, BPTR lock,
                    struct FileInfoBlock *fib, int depth)
{
    struct ScpLevel *level = levels[depth];
    struct FileInfoBlock *entry;
    int n, rc, ok = 1;

    if (opt_p && (rc = send_times(fib)) != 0)
        return rc == 1;
    n = snprintf(level->line, sizeof(level->line), "D0755 0 %s\n", as);
    if (n < 0 || n >= (int)sizeof(level->line))
    {
        report(0, "directory name too long, left out", path);
        return 1;
    }
    rc = write_full(level->line, n) ? read_ack() : -1;
    if (rc != 0)
        return rc == 1;             /* a refused directory: the rest goes on */

    if ((entry = AllocDosObject(DOS_FIB, NULL)) == NULL)
        return 0;
    if (Examine(lock, entry))
    {
        while (ok && ExNext(lock, entry))
        {
            char *child = level->path;
            int path_len;

            if (entry->fib_DirEntryType == ST_SOFTLINK)
            {
                report(0, "soft link omitted", entry->fib_FileName);
                continue;
            }

            path_len = snprintf(child, SCP_LINE, "%s", path);
            if (path_len >= 0 && path_len < SCP_LINE &&
                AddPart(child, entry->fib_FileName, SCP_LINE))
                ok = source(child, entry->fib_FileName, depth + 1);
            else
                report(0, "path too long", entry->fib_FileName);
        }
    }
    FreeDosObject(DOS_FIB, entry);
    return ok && write_full("E\n", 2) && read_ack() == 0;
}

/* "as" is the name the other end gets: what follows the last '/' of what
   it asked for, which an OpenSSH client checks the reply against. */
static int source(const char *path, const char *as, int depth)
{
    BPTR lock;
    char *line;

    if (!ensure_level(depth))
    {
        report(depth == 0 ? 2 : 0,
               depth > SCP_MAX_DEPTH ? "directory nesting limit exceeded" :
               "not enough memory for transfer", path);
        return depth != 0;
    }
    line = levels[depth]->line;

    /* A name is sent on a protocol line: one with a line end in it cannot
       be, and is left out with a warning */
    if (strchr(as, '\n') || strchr(as, '\r'))
    {
        report(0, "name contains a line end, left out", path);
        return 1;
    }
    lock = Lock(path, SHARED_LOCK);
    struct FileInfoBlock *fib;
    int ok = 1;

    if (!lock)
    {
        report(0, dos_error(), path);
        return 1;                       /* a warning: go on with the rest */
    }
    if ((fib = AllocDosObject(DOS_FIB, NULL)) == NULL ||
        (DOS64Base != NULL ? !Examine64(lock, fib, NULL) : !Examine(lock, fib)))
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
        {
            if (depth >= SCP_MAX_DEPTH)
                report(0, "directory nesting limit exceeded", path);
            else
                ok = send_dir(path, as, lock, fib, depth);
        }
        else
            report(0, "is a directory (use -r)", path);
    }
    else if (DOS64Base != NULL && fib->fib_Size64 > (UQUAD)~(ULONG)0)
    {
        report(0, "file too large", path);
    }
    else
    {
        BPTR dup = DupLock(lock);
        BPTR fh = dup ? OpenFromLock(dup) : BNULL;
        ULONG file_size = DOS64Base != NULL ? (ULONG)fib->fib_Size64 :
                                                (ULONG)fib->fib_Size;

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
            /* fib_Size is a signed LONG in the classic FIB, but its wire
               representation is an unsigned 32-bit file size. */
            ULONG left = file_size;

            if (opt_p)
                rc = send_times(fib);
            if (rc == 0)
            {
                int n = snprintf(line, SCP_LINE, "C0644 %lu %s\n",
                                 (unsigned long)file_size, as);
                if (n < 0 || n >= SCP_LINE)
                {
                    report(0, "file name too long, left out", path);
                    rc = 1;
                }
                else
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
                        snprintf(err, sizeof(err), "%s", got < 0 ? dos_error() :
                                 "file shrank while being read");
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

/*
 * The command line as a POSIX shell would split it. The other end builds
 * it for a remote shell: OpenSSH passes the path the user typed (who
 * quotes it for that shell: host:'RAM:a b'), libssh wraps it in single
 * quotes. The AROS startup code splits at blanks and knows only double
 * quotes, so the raw argument string is split here: blanks separate,
 * '...' is literal, "..." allows \" \\ \$ \`, and a backslash outside
 * quotes takes the next character literally.
 */
#define SCP_MAXARGS 64

static int split_args(char *str, char **av, int max)
{
    int ac = 0;
    char *r = str, *w = str;

    for (;;)
    {
        int in_word = 0;

        while (*r == ' ' || *r == '\t' || *r == '\n' || *r == '\r')
            r++;
        if (!*r)
            break;
        if (ac == max)
            return -1;
        av[ac] = w;
        while (*r && *r != ' ' && *r != '\t' && *r != '\n' && *r != '\r')
        {
            in_word = 1;
            if (*r == '\'')
            {
                for (r++; *r && *r != '\''; )
                    *w++ = *r++;
                if (*r)
                    r++;
            }
            else if (*r == '"')
            {
                for (r++; *r && *r != '"'; )
                {
                    if (*r == '\\' && (r[1] == '"' || r[1] == '\\' ||
                                       r[1] == '$' || r[1] == '`'))
                        r++;
                    *w++ = *r++;
                }
                if (*r)
                    r++;
            }
            else if (*r == '\\' && r[1])
            {
                r++;
                *w++ = *r++;
            }
            else
                *w++ = *r++;
        }
        (void)in_word;
        if (*r)
            r++;
        *w++ = 0;
        ac++;
    }
    return ac;
}

/* A path from the other end as AROS takes it: "/RAM/x/y" is RAM:x/y,
   "." is the current directory and "./x" is x. AROS paths pass as they
   are. */
static char *remote_path(char *s)
{
    if (!strcmp(s, "."))
        return s + 1;                   /* "": the current directory */
    while (s[0] == '.' && s[1] == '/')
        s += 2;
    if (s[0] == '/' && s[1] && !strchr(s, ':'))
    {
        char *slash = strchr(++s, '/');

        if (slash != NULL)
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

int main(void)
{
    static char args[SCP_LINE * 2];
    char *av[SCP_MAXARGS];
    int ac, to = 0, from = 0, i, result;
    STRPTR raw = GetArgStr();

    in = Input();
    out = Output();

    if (snprintf(args, sizeof(args), "%s", raw ? (char *)raw : "") >= (int)sizeof(args))
        return RETURN_ERROR;
    ac = split_args(args, av, SCP_MAXARGS);

    for (i = 0; i < ac && av[i][0] == '-' && av[i][1]; i++)
    {
        char *o;

        if (!strcmp(av[i], "--"))
        {
            i++;
            break;
        }
        for (o = av[i] + 1; *o; o++)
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

    if (ac < 0 || to == from || (to && ac - i != 1) || (from && i >= ac))
    {
        PutStr("usage: scp -t [-r] [-p] [-d] <target>\n"
               "       scp -f [-r] [-p] <source>...\n"
               "The remote end of scp, run through sshd. From another machine:\n"
               "  scp -O file user@host:RAM:   (OpenSSH 9+ needs -O)\n");
        return RETURN_ERROR;
    }

    if (to)
    {
        result = sink(remote_path(av[i]), 0) && !errors ? RETURN_OK : RETURN_ERROR;
        free_levels();
        return result;
    }

    DOS64Base = OpenLibrary("dos64.library", 51);
    if (read_ack() != 0)                /* the receiver is ready */
    {
        if (DOS64Base != NULL)
            CloseLibrary(DOS64Base);
        return RETURN_ERROR;
    }
    for (; i < ac; i++)
    {
        /* The name the other end gets: after the last '/' of what it
           asked for (OpenSSH checks the reply against that) */
        static char name[SCP_LINE];

        if (snprintf(name, sizeof(name), "%s", last_part(av[i])) >= (int)sizeof(name))
        {
            report(1, "name too long", NULL);
            result = RETURN_ERROR;
            goto done;
        }
        if (!source(remote_path(av[i]), name, 0))
        {
            result = RETURN_ERROR;
            goto done;
        }
    }
    result = errors ? RETURN_ERROR : RETURN_OK;

done:
    free_levels();
    if (DOS64Base != NULL)
        CloseLibrary(DOS64Base);
    return result;
}
