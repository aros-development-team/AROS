/*
    Copyright (C) 2026, The AROS Development Team. All rights reserved.

    Desc: More - show a text page by page in a console
*/

/******************************************************************************

    NAME

        More

    SYNOPSIS

        FILE

    LOCATION

        SYS:Utilities

    FUNCTION

        Shows a text page by page in the current console window. The text
        is read from the standard input, or from a file if one is given.

        If the output isn't a console the text is copied unchanged.

        When started with Run or from Workbench the text is shown in a new
        console window. If there is no file to show a file requester is
        opened.

    INPUTS

        FILE -- the file to show. Without it the standard input is read. If
                that is the console the name of the file is asked for.

    NOTES

        While a prompt is shown the following keys can be used:

        <Space>          Next page
        <Return>         Next line
        q or ctrl/c      Quit
        h                Help
        /string          Search for string (case sensitive)
        .string          Search for string (not case sensitive)
        n                Find next occurrence of string
        CTRL/L           Refresh window
        <                First page
        >                Last page
        %N               Move N% into file
        b or <BackSpace> Previous page

        The percentage is shown if the size of the text is known. At the end
        of the text <Space> and <Return> quit.

        A search starts at the first visible line and goes to the end of the
        text. The line with the string becomes the first visible one. The
        next occurrence is searched from the second visible line on.

    EXAMPLE

        More <S:Startup-Sequence
        List | More
        Run More S:Startup-Sequence

    BUGS

    SEE ALSO

        Type, MultiView

******************************************************************************/

#include <exec/memory.h>
#include <dos/dos.h>
#include <dos/dosextens.h>
#include <intuition/intuition.h>
#include <libraries/asl.h>
#include <workbench/startup.h>

#include <proto/exec.h>
#include <proto/dos.h>
#include <proto/utility.h>
#include <proto/intuition.h>
#include <proto/asl.h>

#include <string.h>

#include "version.h"

const TEXT version[] = VERSIONSTR;

#define ARG_TEMPLATE    "FILE"

#define WINDOWSPEC      "CON:0/20/640/200/More " VERSION "/CLOSE"

enum
{
    ARG_FILE,
    NUM_ARGS
};

#define READSIZE        4096    /* bytes to read at once */
#define ROWSTEP         1024    /* rows to grow the row table by */
#define OUTSIZE         1024
#define TABSIZE         8
#define NAMESIZE        1024
#define INPUTSIZE       80      /* for the strings that the user enters */

#define KEY_EOF         (-1)
#define KEY_NONE        (-2)    /* a key without a character, e.g. cursor up */

#define CHR_CTRL_C      0x03
#define CHR_BACKSPACE   0x08
#define CHR_TAB         0x09
#define CHR_CTRL_L      0x0c
#define CHR_ESC         0x1b
#define CHR_CLOSE       0x1c    /* CTRL-\, also sent by the close gadget */
#define CHR_DEL         0x7f
#define CHR_CSI         0x9b

#define CSI             "\x9b"

/* Time to wait for the console's answer to a request, in microseconds */
#define REPLY_TIMEOUT   1000000

struct More
{
    /* Text. It is read when it is needed. */
    BPTR        in;
    UBYTE      *text;
    ULONG       textlen;        /* bytes read so far */
    ULONG       textmax;        /* bytes allocated */
    ULONG       filesize;       /* 0 if not known */
    BOOL        eof;
    LONG        error;          /* error while reading, 0 if there was none */

    /* Offsets into the text where the screen rows start. A line that is
       wider than the console has several rows. */
    ULONG      *row;
    ULONG       numrows;        /* known rows */
    ULONG       maxrows;        /* allocated entries */
    BOOL        allrows;        /* the last row is known */

    /* Console */
    BPTR        con;
    LONG        width;
    LONG        height;         /* rows of text, without the prompt */
    ULONG       top;            /* first visible row */
    ULONG       next;           /* row that follows the last visible one */

    /* Search */
    UBYTE       search[INPUTSIZE];
    ULONG       searchlen;      /* 0 if there was no search yet */
    BOOL        nocase;

    UBYTE       out[OUTSIZE];
    ULONG       outlen;
};

/*** Output ******************************************************************/

static void out_flush(struct More *m)
{
    if (m->outlen)
        Write(m->con, m->out, m->outlen);
    m->outlen = 0;
}

static void out_char(struct More *m, UBYTE c)
{
    if (m->outlen == OUTSIZE)
        out_flush(m);
    m->out[m->outlen++] = c;
}

static void out_str(struct More *m, CONST_STRPTR s)
{
    while (*s)
        out_char(m, *s++);
}

static void out_num(struct More *m, ULONG n)
{
    if (n >= 10)
        out_num(m, n / 10);
    out_char(m, '0' + n % 10);
}

/*** Keyboard ****************************************************************/

static LONG read_char(struct More *m)
{
    UBYTE c;

    return Read(m->con, &c, 1) == 1 ? c : KEY_EOF;
}

/* Get a key. The sequences of special keys are skipped. */
static LONG get_key(struct More *m)
{
    LONG c;

    out_flush(m);

    c = read_char(m);
    if (c == CHR_CSI)
    {
        do
        {
            c = read_char(m);
        } while (c != KEY_EOF && (c < 0x40 || c > 0x7e));

        if (c != KEY_EOF)
            c = KEY_NONE;
    }

    return c;
}

/* Ask the console for its size. Keys that have been pressed in advance and
   are waiting in front of the answer get lost. Returns TRUE if the size has
   changed. */
static BOOL get_size(struct More *m)
{
    LONG par[4] = {0};
    LONG n = -1;                /* number of the parameter, -1: outside CSI */
    LONG width = 80, height = 24;
    BOOL changed;

    out_str(m, CSI "0 q");
    out_flush(m);

    while (WaitForChar(m->con, REPLY_TIMEOUT))
    {
        LONG c = read_char(m);

        if (c == KEY_EOF)
            break;

        if (c == CHR_CSI)
        {
            memset(par, 0, sizeof(par));
            n = 0;
        }
        else if (n >= 0)
        {
            if (c >= '0' && c <= '9')
            {
                if (n < 4)
                    par[n] = par[n] * 10 + c - '0';
            }
            else if (c == ';')
                n++;
            else if (c >= 0x40 && c <= 0x7e)
            {
                /* CSI 1;1;<bottom>;<right> r */
                if (c == 'r' && n == 3)
                {
                    height = par[2];
                    width = par[3];
                    break;
                }
                n = -1;
            }
        }
    }

    /* The last row is for the prompt */
    height--;
    if (height < 1)
        height = 1;
    if (width < 1)
        width = 1;

    changed = width != m->width || height != m->height;
    m->width = width;
    m->height = height;

    return changed;
}

/*** Text ********************************************************************/

/* Read the next part of the text. Returns FALSE if there is nothing more. */
static BOOL read_text(struct More *m)
{
    LONG len;

    if (m->eof)
        return FALSE;

    if (SetSignal(0, 0) & SIGBREAKF_CTRL_C)
    {
        m->error = ERROR_BREAK;
        m->eof = TRUE;
        return FALSE;
    }

    if (m->textmax - m->textlen < READSIZE)
    {
        ULONG newmax = m->textmax ? m->textmax * 2 : READSIZE * 4;
        UBYTE *newtext = AllocVec(newmax, MEMF_ANY);

        if (!newtext)
        {
            m->error = ERROR_NO_FREE_STORE;
            m->eof = TRUE;
            return FALSE;
        }
        if (m->text)
        {
            CopyMem(m->text, newtext, m->textlen);
            FreeVec(m->text);
        }
        m->text = newtext;
        m->textmax = newmax;
    }

    /* This may take a while if the text comes from a pipe */
    out_flush(m);

    len = Read(m->in, m->text + m->textlen, READSIZE);
    if (len <= 0)
    {
        if (len < 0)
            m->error = IoErr();
        m->eof = TRUE;
        m->filesize = m->textlen;
        return FALSE;
    }
    m->textlen += len;

    return TRUE;
}

/* Get the character at an offset, or -1 at the end of the text */
static LONG text_char(struct More *m, ULONG pos)
{
    while (pos >= m->textlen)
    {
        if (!read_text(m))
            return -1;
    }

    return m->text[pos];
}

/* Get the length of the text style sequence (CSI ... m) at an offset. Returns
   0 if there is something else. */
static ULONG style_len(struct More *m, ULONG pos)
{
    ULONG start = pos;
    LONG c = text_char(m, pos++);

    if (c == CHR_ESC)
    {
        if (text_char(m, pos++) != '[')
            return 0;
    }
    else if (c != CHR_CSI)
        return 0;

    do
    {
        c = text_char(m, pos++);
    } while ((c >= '0' && c <= '9') || c == ';' || c == '>');

    return c == 'm' ? pos - start : 0;
}

/* Go through the row that starts at an offset and print it if 'print' is
   set. Returns the offset of the next row. */
static ULONG do_row(struct More *m, ULONG pos, BOOL print)
{
    LONG col = 0;

    for (;;)
    {
        LONG c = text_char(m, pos);
        ULONG len;

        if (c < 0)
            break;

        if (c == '\n')
        {
            pos++;
            break;
        }

        if (c == '\r' && text_char(m, pos + 1) == '\n')
        {
            pos++;
            continue;
        }

        if ((c == CHR_ESC || c == CHR_CSI) && (len = style_len(m, pos)))
        {
            while (len--)
            {
                if (print)
                    out_char(m, m->text[pos]);
                pos++;
            }
            continue;
        }

        if (col >= m->width)
            break;

        if (c == CHR_TAB)
        {
            do
            {
                if (print)
                    out_char(m, ' ');
                col++;
            } while (col % TABSIZE && col < m->width);
        }
        else
        {
            /* Other control characters would disturb the layout */
            if (c < 0x20 || (c >= 0x7f && c < 0xa0))
                c = '.';
            if (print)
                out_char(m, c);
            col++;
        }
        pos++;
    }

    return pos;
}

/* Make sure that the start of a row is known. Returns FALSE if the text has
   less rows. */
static BOOL find_row(struct More *m, ULONG row)
{
    while (row >= m->numrows)
    {
        ULONG pos = 0;

        if (m->allrows)
            return FALSE;

        if (m->numrows)
            pos = do_row(m, m->row[m->numrows - 1], FALSE);

        if (text_char(m, pos) < 0)
        {
            m->allrows = TRUE;
            return FALSE;
        }

        if (m->numrows == m->maxrows)
        {
            /* Doubling keeps the copying cheap for long texts */
            ULONG newmax = m->maxrows ? m->maxrows * 2 : ROWSTEP;
            ULONG *newrow = AllocVec(newmax * sizeof(ULONG), MEMF_ANY);

            if (!newrow)
            {
                m->error = ERROR_NO_FREE_STORE;
                m->allrows = TRUE;
                return FALSE;
            }
            if (m->row)
            {
                CopyMem(m->row, newrow, m->numrows * sizeof(ULONG));
                FreeVec(m->row);
            }
            m->row = newrow;
            m->maxrows = newmax;
        }
        m->row[m->numrows++] = pos;
    }

    return TRUE;
}

/* Find the row that contains an offset */
static ULONG row_of_offset(struct More *m, ULONG pos)
{
    ULONG row = 0;

    while (find_row(m, row + 1) && m->row[row + 1] <= pos)
        row++;

    return row;
}

/* Find the row at which the last page starts */
static ULONG last_page(struct More *m)
{
    while (find_row(m, m->numrows))
        ;

    return m->numrows > m->height ? m->numrows - m->height : 0;
}

/* Search for the string from an offset on. The offset is set to the string.
   Returns FALSE if there is none. */
static BOOL find_string(struct More *m, ULONG *offset)
{
    ULONG pos = *offset;
    LONG c;

    while ((c = text_char(m, pos)) >= 0)
    {
        ULONG i, len;

        if ((c == CHR_ESC || c == CHR_CSI) && (len = style_len(m, pos)))
        {
            pos += len;
            continue;
        }

        for (i = 0; i < m->searchlen; i++)
        {
            c = text_char(m, pos + i);
            if (c < 0)
                break;
            if (c != m->search[i] &&
                !(m->nocase && ToUpper(c) == ToUpper(m->search[i])))
                break;
        }
        if (i == m->searchlen)
        {
            *offset = pos;
            return TRUE;
        }
        pos++;
    }

    return FALSE;
}

/*** Display *****************************************************************/

/* Print the next rows below the visible ones */
static void show_rows(struct More *m, ULONG count)
{
    while (count-- && find_row(m, m->next))
    {
        do_row(m, m->row[m->next++], TRUE);
        out_str(m, CSI "0m\n");
    }

    /* The first rows have been scrolled out */
    if (m->next - m->top > m->height)
        m->top = m->next - m->height;
}

/* Clear the window and print the page that starts at a row */
static void show_page(struct More *m, ULONG top)
{
    out_char(m, '\f');
    m->top = m->next = top;
    show_rows(m, m->height);
}

/* The size of the window may have changed since the last key. If so, the rows
   have to be calculated again. */
static void check_resize(struct More *m)
{
    ULONG toppos = 0, nextpos = 0;
    BOOL end = !find_row(m, m->next);

    if (find_row(m, m->top))
        toppos = m->row[m->top];
    if (!end)
        nextpos = m->row[m->next];

    if (get_size(m))
    {
        m->numrows = 0;
        m->allrows = FALSE;
        m->top = row_of_offset(m, toppos);
        if (end)
        {
            last_page(m);
            m->next = m->numrows;
        }
        else
            m->next = row_of_offset(m, nextpos);
    }
}

enum prompt
{
    PROMPT_NORMAL,
    PROMPT_HELP,                /* after the help, without the percentage */
    PROMPT_NOTFOUND
};

static void show_prompt(struct More *m, enum prompt prompt)
{
    out_str(m, CSI "0;3;32;41m --- ");

    /* find_row() also finds out if the end has been reached */
    if (prompt == PROMPT_NOTFOUND)
        out_str(m, "String not found ");
    else if (!find_row(m, m->next))
        out_str(m, "End of File ");
    else
    {
        out_str(m, "More ");

        if (prompt == PROMPT_NORMAL && m->filesize)
        {
            ULONG p = (UQUAD)m->row[m->next] * 100 / m->filesize;

            out_char(m, '(');
            out_num(m, p > 100 ? 100 : p);
            out_str(m, "%) ");
        }
    }

    /* console.device fills the area scrolled in with the background colour of
       the text printed last. Print a space without colours after the prompt. */
    out_str(m, "--- " CSI "0m \b");
}

static void clear_prompt(struct More *m)
{
    out_str(m, "\r" CSI "K");
}

static void show_help(struct More *m)
{
    out_str(m,
        "\n"
        "   Commands:\n"
        "  <Space> ........ Next Page (More)\n"
        "  <Return> ....... Next Line\n"
        "  q or ctrl/c .... Quit\n"
        "  h .............. Help\n"
        "  /string ........ Search for string (case sensitive)\n"
        "  .string ........ Search for string (not case sensitive)\n"
        "  n .............. Find next occurrence of string\n"
        "  CTRL/L ......... Refresh window\n"
        "  < .............. First Page\n"
        "  > .............. Last Page\n"
        "  %N ............. Move N% into file\n"
        "  b or <BackSpace> Previous Page (Less)\n");
}

/* Let the user enter the rest of a command in place of the prompt. 'buf' has
   INPUTSIZE bytes. Returns the length, or 0 if it was cancelled. */
static ULONG ask_string(struct More *m, UBYTE cmd, UBYTE *buf, BOOL number)
{
    /* The input has to fit into one row together with the command and the
       cursor */
    LONG max = number ? 3 : INPUTSIZE - 1;
    LONG len = 0;

    if (max > m->width - 2)
        max = m->width - 2;

    clear_prompt(m);
    out_char(m, cmd);

    for (;;)
    {
        LONG c = get_key(m);

        if (c == '\r' || c == '\n')
            break;
        else if (c == CHR_BACKSPACE && len)
        {
            len--;
            out_str(m, "\b \b");
        }
        else if (c == KEY_EOF || c == CHR_BACKSPACE || c == CHR_ESC ||
            c == CHR_CTRL_C || c == CHR_CLOSE)
        {
            len = 0;
            break;
        }
        else if (number ? (c >= '0' && c <= '9') :
            (c >= 0x20 && !(c >= 0x7f && c < 0xa0)))
        {
            if (len < max)
            {
                buf[len++] = c;
                out_char(m, c);
            }
        }
    }

    buf[len] = '\0';
    clear_prompt(m);

    return len;
}

/* Search from a row on. The row with the string becomes the first visible
   one. Returns the prompt to show. */
static enum prompt search(struct More *m, ULONG row)
{
    ULONG pos;

    if (!find_row(m, row))
        return PROMPT_NOTFOUND;

    pos = m->row[row];
    if (!find_string(m, &pos))
        return PROMPT_NOTFOUND;

    show_page(m, row_of_offset(m, pos));

    return PROMPT_NORMAL;
}

static void pager(struct More *m)
{
    enum prompt prompt = PROMPT_NORMAL;

    get_size(m);
    show_rows(m, m->height);

    for (;;)
    {
        UBYTE buf[INPUTSIZE];
        LONG key, value;
        ULONG top, len;
        BOOL end;

        if (m->error == ERROR_BREAK)
            return;

        show_prompt(m, prompt);
        prompt = PROMPT_NORMAL;

        do
        {
            key = get_key(m);
        } while (key == KEY_NONE);

        if (key == KEY_EOF || key == CHR_CTRL_C || key == CHR_CLOSE ||
            key == 'q' || key == 'Q')
        {
            clear_prompt(m);
            return;
        }

        if (key == 'h' || key == 'H' || key == '?')
        {
            show_help(m);
            prompt = PROMPT_HELP;
            continue;
        }

        check_resize(m);
        top = m->top;

        switch (key)
        {
        case ' ':
        case '\r':
        case '\n':
            end = !find_row(m, m->next);
            clear_prompt(m);
            if (end)
                return;
            show_rows(m, key == ' ' ? m->height : 1);
            break;

        case 'b':
        case 'B':
        case CHR_BACKSPACE:
            show_page(m, top > m->height ? top - m->height : 0);
            break;

        case CHR_CTRL_L:
            show_page(m, top);
            break;

        case '<':
            show_page(m, 0);
            break;

        case '>':
            show_page(m, last_page(m));
            break;

        case '%':
            if (ask_string(m, key, buf, TRUE) && StrToLong(buf, &value) > 0)
            {
                ULONG last = last_page(m);

                /* now the whole text has been read */
                if (value > 100)
                    value = 100;
                top = row_of_offset(m, (UQUAD)m->textlen * value / 100);
                show_page(m, top < last ? top : last);
            }
            break;

        case '/':
        case '.':
            len = ask_string(m, key, buf, FALSE);
            if (len)
            {
                CopyMem(buf, m->search, len);
                m->searchlen = len;
                m->nocase = key == '.';
                prompt = search(m, top);
            }
            break;

        case 'n':
        case 'N':
            clear_prompt(m);
            if (m->searchlen)
                prompt = search(m, top + 1);
            break;

        default:
            clear_prompt(m);
            break;
        }
    }
}

/*****************************************************************************/

/* The output isn't a console: copy the text */
static LONG copy_text(BPTR in, BPTR out)
{
    UBYTE *buf = AllocVec(READSIZE, MEMF_ANY);
    LONG error = 0, len;

    if (!buf)
        return ERROR_NO_FREE_STORE;

    while ((len = Read(in, buf, READSIZE)) > 0)
    {
        if (Write(out, buf, len) != len)
        {
            len = -1;
            break;
        }
        if (SetSignal(0, 0) & SIGBREAKF_CTRL_C)
        {
            error = ERROR_BREAK;
            break;
        }
    }
    if (len < 0)
        error = IoErr();

    FreeVec(buf);

    return error;
}

/* Show a text in a console. Returns 0 or an error code. */
static LONG more(BPTR in, BPTR con)
{
    struct FileInfoBlock *fib;
    struct More *m;
    LONG error;

    if (!(m = AllocVec(sizeof(struct More), MEMF_ANY | MEMF_CLEAR)))
        return ERROR_NO_FREE_STORE;

    m->in = in;
    m->con = con;

    /* The size that a pipe reports is only what is in its buffer just now */
    if (!IsInteractive(in) && (fib = AllocDosObject(DOS_FIB, NULL)))
    {
        if (ExamineFH(in, fib) && fib->fib_DirEntryType < 0 && fib->fib_Size > 0)
            m->filesize = fib->fib_Size;
        FreeDosObject(DOS_FIB, fib);
    }

    if (SetMode(con, 1))
    {
        /* Without auto wrap a row that fills the whole width can be ended
           with a linefeed like all others. */
        out_str(m, CSI "?7l");
        pager(m);
        out_str(m, CSI "0m" CSI "?7h");
        out_flush(m);
        SetMode(con, 0);
        error = m->error;
    }
    else
        error = IoErr();

    FreeVec(m->row);
    FreeVec(m->text);
    FreeVec(m);

    return error;
}

#define ID_CON  AROS_MAKE_ID('C','O','N',0)
#define ID_RAW  AROS_MAKE_ID('R','A','W',0)

/* Get information about the console that a file handle belongs to. Returns
   FALSE if it isn't a console. IsInteractive() isn't enough to find that out
   because it is also true for pipes. The window is optional. */
static BOOL get_console(BPTR file, struct Window **window)
{
    struct FileHandle *fh = BADDR(file);
    struct InfoData *id;
    BOOL result = FALSE;

    if (!IsInteractive(file) || !fh->fh_Type)
        return FALSE;

    if ((id = AllocVec(sizeof(struct InfoData), MEMF_PUBLIC | MEMF_CLEAR)))
    {
        if (DoPkt(fh->fh_Type, ACTION_DISK_INFO, (SIPTR)MKBADDR(id), 0, 0, 0, 0))
        {
            result = id->id_DiskType == ID_CON || id->id_DiskType == ID_RAW;
            if (result && window)
                *window = (struct Window *)id->id_VolumeNode;
        }
        FreeVec(id);
    }

    return result;
}

static BOOL is_console(BPTR file)
{
    return get_console(file, NULL);
}

static BOOL is_nil(BPTR file)
{
    struct FileHandle *fh = BADDR(file);

    return !fh || !fh->fh_Type;
}

/* Check if the program has been started with Run. The window of the shell
   can't be used then because the shell reads from it, too. */
static BOOL is_background(void)
{
    struct CommandLineInterface *cli = Cli();

    return cli && cli->cli_Background && is_nil(cli->cli_StandardInput);
}

/* Open the console that a file handle belongs to once more. The console of
   the process can't be used directly, on the right side of a pipe that is the
   pipe. */
static BPTR open_console(BPTR file)
{
    struct FileHandle *fh = BADDR(file);
    struct MsgPort *old = SetConsoleTask(fh->fh_Type);
    BPTR con = Open("*", MODE_OLDFILE);

    SetConsoleTask(old);

    return con;
}

/* Ask for the name of the file in the console that 'file' belongs to. 'buf'
   has NAMESIZE bytes. The name is empty if the user wants to exit. Returns 0
   or an error code. */
static LONG ask_filename(BPTR file, STRPTR buf)
{
    static const TEXT text[] = "\nEnter filename, or <Return> to exit: ";
    BPTR con = open_console(file);
    LONG error = 0, len;

    if (!con)
        return IoErr();

    Write(con, text, sizeof(text) - 1);
    len = Read(con, buf, NAMESIZE - 1);
    if (len < 0)
    {
        error = IoErr();
        len = 0;
    }
    Close(con);

    if (SetSignal(0, SIGBREAKF_CTRL_C) & SIGBREAKF_CTRL_C)
        return ERROR_BREAK;

    while (len && (buf[len - 1] == '\n' || buf[len - 1] == ' '))
        len--;
    buf[len] = '\0';

    /* The filename completion of the console puts names with spaces in
       quotes */
    if (len >= 2 && buf[0] == '"' && buf[len - 1] == '"')
    {
        buf[len - 1] = '\0';
        memmove(buf, buf + 1, len - 1);
    }

    return error;
}

/* Let the user select a file. 'buf' has NAMESIZE bytes. The name is empty if
   the requester was cancelled. Returns 0 or an error code. */
static LONG request_file(struct Window *window, STRPTR buf)
{
    struct Library *AslBase;
    struct FileRequester *fr;
    LONG error = 0;

    buf[0] = '\0';

    if (!(AslBase = OpenLibrary("asl.library", 37)))
        return ERROR_INVALID_RESIDENT_LIBRARY;

    fr = AllocAslRequestTags(ASL_FileRequest,
        ASLFR_Window,         (IPTR)window,
        /* the message port of the window belongs to the console handler */
        ASLFR_PrivateIDCMP,   TRUE,
        ASLFR_TitleText,      (IPTR)"Text File to View",
        ASLFR_DoPatterns,     TRUE,
        ASLFR_InitialPattern, (IPTR)"#?",
        TAG_DONE);
    if (fr)
    {
        if (AslRequestTags(fr, TAG_DONE) && fr->fr_File[0])
        {
            strlcpy(buf, fr->fr_Drawer, NAMESIZE);
            if (!AddPart(buf, fr->fr_File, NAMESIZE))
            {
                error = IoErr();
                buf[0] = '\0';
            }
        }
        FreeAslRequest(fr);
    }
    else
        error = ERROR_NO_FREE_STORE;

    CloseLibrary(AslBase);

    return error;
}

/* Show a text in a new console window. 'name' is the title and can be NULL.
   Without a name and a text the user is asked for a file. If there is only a
   name the file couldn't be opened. Returns a return code. */
static LONG window_main(STRPTR name, BPTR in)
{
    TEXT namebuf[NAMESIZE];
    struct Window *window = NULL;
    BPTR con, file = BNULL;
    LONG error = 0;
    BOOL cancelled = FALSE;

    if (!(con = Open(WINDOWSPEC, MODE_OLDFILE)))
        return RETURN_FAIL;

    get_console(con, &window);

    if (!name && !in)
    {
        error = request_file(window, namebuf);
        if (!error && namebuf[0])
        {
            name = namebuf;
            in = file = Open(name, MODE_OLDFILE);
        }
        else
            cancelled = !error;
    }

    if (window && name)
        SetWindowTitles(window, name, (STRPTR)-1);

    if (in)
        error = more(in, con);

    if (!cancelled && (!in || (error && error != ERROR_BREAK)))
    {
        TEXT msg[FAULT_MAX];

        /* Leave the message on the screen until return is pressed or the
           window is closed */
        if (error && Fault(error, NULL, msg, sizeof(msg)))
            FPuts(con, msg);
        else
            FPuts(con, "Can't open file");
        FPutC(con, '\n');
        Flush(con);
        Read(con, msg, 1);
        error = RETURN_FAIL;
    }
    else
        error = error ? RETURN_WARN : RETURN_OK;

    if (file)
        Close(file);
    /* This also closes the window, which uses the name until then */
    Close(con);

    return error;
}

static LONG shell_main(void)
{
    IPTR args[NUM_ARGS] = {0};
    TEXT namebuf[NAMESIZE];
    STRPTR name;
    struct RDArgs *rda;
    BPTR in, con;
    BOOL background = is_background();
    BOOL cantopen = FALSE;
    LONG error = 0, result = RETURN_OK;

    if (!(rda = ReadArgs(ARG_TEMPLATE, args, NULL)))
        error = IoErr();
    else
    {
        name = (STRPTR)args[ARG_FILE];
        if (!name && !background && is_console(Input()))
        {
            error = ask_filename(Input(), namebuf);
            name = namebuf;
        }

        in = BNULL;
        if (error || (name && !name[0]))
            ;                   /* nothing to show */
        else if (background && !name && is_nil(Input()))
            result = window_main(NULL, BNULL);
        else if (!(in = name ? Open(name, MODE_OLDFILE) : Input()))
        {
            error = name ? IoErr() : ERROR_REQUIRED_ARG_MISSING;
            cantopen = name != NULL;
        }
        else if (background && (is_console(Output()) || is_nil(Output())))
            result = window_main(name, in);
        else if (!is_console(Output()))
            error = copy_text(in, Output());
        else if ((con = open_console(Output())))
        {
            /* The keys can't be read from the redirected standard input */
            error = more(in, con);
            Close(con);
        }
        else
            error = IoErr();

        if (name && in)
            Close(in);
        FreeArgs(rda);
    }

    if (error)
    {
        if (cantopen)
            PutStr("Can't open file\n");
        else
            PrintFault(error, "More");
        SetIoErr(error);
        result = error == ERROR_BREAK ? RETURN_WARN : RETURN_FAIL;
    }

    return result;
}

static LONG wb_main(struct WBStartup *wbs)
{
    LONG result = RETURN_OK;
    LONG i;

    /* The first argument is More itself */
    if (wbs->sm_NumArgs < 2)
        return window_main(NULL, BNULL);

    for (i = 1; i < wbs->sm_NumArgs; i++)
    {
        STRPTR name = (STRPTR)wbs->sm_ArgList[i].wa_Name;
        BPTR olddir = CurrentDir(wbs->sm_ArgList[i].wa_Lock);
        BPTR in = Open(name, MODE_OLDFILE);
        LONG rc = window_main(name, in);

        if (rc > result)
            result = rc;
        if (in)
            Close(in);
        CurrentDir(olddir);
    }

    return result;
}

int main(int argc, char **argv)
{
    return argc ? shell_main() : wb_main((struct WBStartup *)argv);
}
