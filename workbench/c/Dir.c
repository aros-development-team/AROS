/*
    Copyright (C) 1995-2026, The AROS Development Team. All rights reserved.
 
    Desc: Dir CLI command
*/

#define MAX_PATH_LEN                    512

#define USE_SOFTLINKCHECK               0

#include <exec/devices.h>
#include <exec/io.h>
#include <exec/memory.h>
#include <exec/semaphores.h>
#include <dos/dos.h>
#include <dos/exall.h>
#include <dos/datetime.h>
#include <dos/dostags.h>
#include <utility/tagitem.h>
#include <utility/utility.h>

#include <aros/asmcall.h>
#include <aros/debug.h>

#include <proto/exec.h>
#include <proto/dos.h>
#include <proto/utility.h>

#define SH_GLOBAL_SYSBASE       1
#define SH_GLOBAL_DOSBASE       1

#include <aros/shcommands.h>

#include <string.h>
#include <stdlib.h>

/******************************************************************************
 
 
    NAME
 
    Dir [(dir | pattern)] [OPT A | I | D | F] [ALL] [DIRS] [FILES] [INTER]
 
 
    SYNOPSIS
 
    DIR,OPT/K,ALL/S,DIRS/S,FILES/S,INTER/S
 
    LOCATION
 
    C:
 
    FUNCTION
 
    DIR displays the file or directory contained in the current or
    specified directory. Directories get listed first, then in alphabetical
    order, the files are listed in two columns. Pressing CTRL-C aborts the
    directory listing.
 
 
    INPUTS
 
    ALL    --  Display all subdirectories and their files recursively
               (a link to a directory on the path walked to it, or
               above where the walk started, is listed but not
               entered).
    DIRS   --  Display only directories.
    FILES  --  Display only files.
    INTER  --  Enter interactive mode.
 
               Interactive listing mode stops after each name to display
               a question mark at which you can enter commands. These
               commands are:
 
               Return      --  Goto the next file or directory.
               E/ENTER     --  Enter a directory (directories only).
               B/BACK      --  Go back one directory level. In the
                               directory DIR was started with, this skips
                               the remaining directories and goes on with
                               the files, or ends the listing if entered
                               at a file.
               DEL/DELETE  --  Delete a file or an empty directory.
               T/TYPE      --  Display content of a file (files only).
               C/COM       --  Execute a DOS command. The command can be
                               given in quotes after the C or COM,
                               otherwise DIR asks for it. It is executed
                               in the current directory of the Shell, not
                               in the listed directory.
               Q/QUIT      --  Quit interactive mode.
               ?           --  Display a list of the available commands.

               After T and C the same name is offered again.

    RESULT
 
    NOTES
 
    EXAMPLE
 
    BUGS
 
    SEE ALSO
 
    INTERNALS

******************************************************************************/

struct table
{
    char **entries;
    LONG  *types;       /* typed tables only: ALL reads a directory's type */
    BOOL   typed;
    BOOL   paths;       /* the entries are paths, show only their file part */
    int    num;
    int    max;
};

/* The directories ALL has entered, innermost first */
struct DirLock
{
    BPTR            lock;
    struct DirLock *parent;
};

/* Global variables */
int g_indent;
int g_skipped;      /* directories ALL could not list */
BOOL g_quit;        /* QUIT was entered in interactive mode */
struct UtilityBase *UtilityBase;

/*  Prototypes  */

static
LONG doPatternDir(CONST_STRPTR dirPat, BOOL all, BOOL doDirs, BOOL doFiles,
                  BOOL inter);
static
LONG doDir(CONST_STRPTR dir, struct DirLock *path, BOOL all, BOOL dirs,
           BOOL files, BOOL inter);

static
void showline(char *fmt, RAWARG args);
static
LONG interact(char *format, CONST_STRPTR shown, BPTR dirlock,
              CONST_STRPTR name, BOOL isdir);

static
int CheckDir(BPTR lock, struct ExAllData *ead, ULONG eadSize,
             struct ExAllControl *eac, struct table *dirs,
             struct table *files);

static
void freeTable(struct table *table);

static
BOOL isAbove(BPTR lock, BPTR dir);
static
BOOL canEnter(LONG type, BPTR dirlock, CONST_STRPTR name,
              struct DirLock *path);

static
LONG skipFailed(LONG error, CONST_STRPTR dir);

static
BOOL getLine(CONST_STRPTR prompt, TEXT *buffer, LONG buflen);

/* Both templates must have the same layout, see the enum below */
#define INTERARG_TEMPLATE_DIR   "E=ENTER/S,B=BACK/S,DEL=DELETE/S,Q=QUIT/S,C=COM/S,COMMAND"
#define INTERARG_TEMPLATE_FILE  "T=TYPE/S,B=BACK/S,DEL=DELETE/S,Q=QUIT/S,C=COM/S,COMMAND"

enum
{
    INTERARG_ENTERTYPE = 0,     /* ENTER for directories, TYPE for files */
    INTERARG_BACK,
    INTERARG_DELETE,
    INTERARG_QUIT,
    INTERARG_COM,
    INTERARG_COMMAND,
    NOOFINTERARGS
};

#define INTER_LINE_LEN          512

/* What to do after a name was shown */
enum
{
    ACTION_NEXT = 0,    /* go on with the next name */
    ACTION_ENTER,       /* list this directory */
    ACTION_BACK,        /* go back one directory level */
    ACTION_DELETED,     /* the object is gone, go on with the next name */
    ACTION_QUIT,        /* end everything, g_quit is set */
    ACTION_BREAK        /* CTRL-C, IoErr() is set */
};

AROS_SH6(Dir, 50.12,
        AROS_SHA(CONST_STRPTR, ,DIR  ,    , NULL),
        AROS_SHA(CONST_STRPTR, ,OPT  , /K , NULL),
        AROS_SHA(BOOL,         ,ALL  , /S , FALSE),
        AROS_SHA(BOOL,         ,DIRS , /S , FALSE),
        AROS_SHA(BOOL,         ,FILES, /S , FALSE),
        AROS_SHA(BOOL,         ,INTER, /S , FALSE)
)
{
    AROS_SHCOMMAND_INIT

    LONG         error = RETURN_FAIL;
    CONST_STRPTR dir = SHArg(DIR);
    CONST_STRPTR opt = SHArg(OPT);
    BOOL         all = SHArg(ALL);
    BOOL         dirs = SHArg(DIRS);
    BOOL         files = SHArg(FILES);
    BOOL         inter = SHArg(INTER);

    LONG iswild;

    g_indent = 0;
    g_skipped = 0;
    g_quit = FALSE;

    UtilityBase = (struct UtilityBase *)OpenLibrary("utility.library", 37);
    if (!UtilityBase)
        return error;

    /* Convert the OPT arguments (if any) into the regular switches */
    if (opt != NULL)
    {
        while (*opt != 0)
        {
            switch (ToUpper(*opt))
            {
            case 'D':
                dirs = TRUE;
                break;

            case 'F':
                files = TRUE;
                break;

            case 'A':
                all = TRUE;
                break;

            case 'I':
                inter = TRUE;
                break;

            default:
                Printf("%lc option ignored\n", *opt);
                break;
            }
            opt++;
        }
    }

    if(dir == NULL)
    {
        dir = "";
        iswild = 0;
    }
    else
    {
        ULONG toklen = strlen(dir) * 2;
        STRPTR pattok = AllocMem(toklen, MEMF_PUBLIC | MEMF_ANY);
        iswild = ParsePattern(dir, pattok, toklen);
        FreeMem(pattok, toklen);
    }

    if(!files && !dirs)
    {
        files = TRUE;
        dirs  = TRUE;
    }

    if (iswild == 1)
    {
        error = doPatternDir(dir, all, dirs, files, inter);
    }
    else
    {
        error = doDir(dir, NULL, all, dirs, files, inter);
    }

    if (error != RETURN_OK)
    {
        LONG ioerr = IoErr();
        switch (ioerr)
        {
        case ERROR_NO_MORE_ENTRIES:
            ioerr = 0;
            break;
        case ERROR_OBJECT_WRONG_TYPE:
            Printf("%s is not a directory\n", (IPTR)dir);
            ioerr = ERROR_DIR_NOT_FOUND;
            break;
        default:
            Printf("Could not get information for %s\n", (IPTR)dir);
        }
        PrintFault(ioerr, NULL);
    }
    else if (g_skipped != 0)
    {
        error = RETURN_WARN;
    }

    CloseLibrary((struct Library *)UtilityBase);
    return error;

    AROS_SHCOMMAND_EXIT
}


static
int AddEntry(struct table *table, char *entry, LONG type)
{
    char *dup;
    int len;

    if (table->num == table->max)
    {
        int    new_max = table->max + 128;
        char **new_entries;
        LONG  *new_types;

        new_entries = AllocVec(sizeof(char *) * new_max, MEMF_ANY);
        new_types = NULL;
        if (table->typed)
            new_types = AllocVec(sizeof(LONG) * new_max, MEMF_ANY);

        if (new_entries == NULL || (table->typed && new_types == NULL))
        {
            FreeVec(new_entries);
            FreeVec(new_types);
            return 0;
        }

        if (table->num)
        {
            CopyMemQuick(table->entries, new_entries,
                         sizeof(char *) * table->num);
            if (table->typed)
                CopyMemQuick(table->types, new_types,
                             sizeof(LONG) * table->num);
            FreeVec(table->entries);
            FreeVec(table->types);
        }

        table->entries = new_entries;
        table->types = new_types;
        table->max = new_max;
    }

    len = strlen(entry) + 1;
    if ((dup = AllocVec(len,MEMF_ANY)))
    {
        strcpy(dup,entry);
    }
    else
    {
        return 0;
    }
    if (table->typed)
        table->types[table->num] = type;
    table->entries[table->num++] = dup;

    return 1;
}


static
void freeTable(struct table *table)
{
    int t;

    for (t = 0; t < table->num; t++)
    {
        FreeVec(table->entries[t]);
    }
    FreeVec(table->entries);
    FreeVec(table->types);
}


static __inline
int mystrcasecmp(const char *s1, const char *s2)
{
    int a, b;

    do
    {
        a = *s1++;
        b = *s2++;

        if (a >= 'a' && a <= 'z') a -= 'a' - 'A';
        if (b >= 'a' && b <= 'z') b -= 'a' - 'A';

        a -= b;
        if (a) return (int) a;

    } while (b);

    return 0;
}

static
int compare_strings(const void * s1, const void * s2)
{
    return mystrcasecmp(*(char **)s1, *(char **)s2);
}


static
int compare_paths(const void * s1, const void * s2)
{
    return mystrcasecmp(FilePart(*(char **)s1), FilePart(*(char **)s2));
}


/* Interactive mode: copy a file to the output */
static
void typeFile(CONST_STRPTR name)
{
    TEXT buffer[INTER_LINE_LEN];
    TEXT last = '\n';
    LONG len;
    LONG ioerr = 0;
    BPTR fh = Open(name, MODE_OLDFILE);

    if (fh == BNULL)
    {
        PrintFault(IoErr(), name);
        return;
    }

    Flush(Output());

    while ((len = Read(fh, buffer, sizeof(buffer))) > 0)
    {
        if (SetSignal(0L, SIGBREAKF_CTRL_C) & SIGBREAKF_CTRL_C)
        {
            ioerr = ERROR_BREAK;
            break;
        }
        if (Write(Output(), buffer, len) != len)
        {
            ioerr = IoErr();
            break;
        }
        last = buffer[len - 1];
    }
    if (len < 0)
        ioerr = IoErr();

    Close(fh);

    if (last != '\n')
        PutStr("\n");
    if (ioerr != 0)
        PrintFault(ioerr, name);
}


/* Interactive mode: execute a DOS command in the Shell's current directory */
static
void runCommand(CONST_STRPTR command)
{
    if (command[0] == '\0')
        return;

    Flush(Output());
    /* The command shares our input stream and would discard what is
       buffered there. This seeks back to what we have not read yet. */
    Flush(Input());

    if (SystemTags(command, SYS_UserShell, TRUE, TAG_DONE) == -1)
        PrintFault(IoErr(), command);

    /* A break was meant for the command */
    SetSignal(0L, SIGBREAKF_CTRL_C);
}


/* Is '?' the only thing on the line? */
static
BOOL isHelp(CONST_STRPTR line)
{
    while (*line == ' ' || *line == '\t')
        line++;
    if (*line++ != '?')
        return FALSE;
    while (*line == ' ' || *line == '\t')
        line++;

    return *line == '\0';
}


/* Interactive mode: show a name and execute the commands entered for it
   until one of them leaves the name. The object is addressed by name
   relative to dirlock, or to the current directory if that is BNULL. */
static
LONG interact(char *format, CONST_STRPTR shown, BPTR dirlock,
              CONST_STRPTR name, BOOL isdir)
{
    CONST_STRPTR template = isdir ? INTERARG_TEMPLATE_DIR
                                  : INTERARG_TEMPLATE_FILE;
    TEXT line[INTER_LINE_LEN + 1];      /* + 1 for the newline */
    TEXT command[INTER_LINE_LEN];
    BOOL help = FALSE;

    for (;;)
    {
        IPTR args[NOOFINTERARGS] = { 0 };
        struct RDArgs *rdargs;
        BPTR olddir = BNULL;
        BOOL ok;

        if (help)
        {
            PutStr(template);
            ok = getLine(": ", line, INTER_LINE_LEN);
        }
        else
        {
            showline(format, (RAWARG)&shown);
            ok = getLine(" ? ", line, INTER_LINE_LEN);
        }
        help = FALSE;

        if (SetSignal(0L, SIGBREAKF_CTRL_C) & SIGBREAKF_CTRL_C)
        {
            SetIoErr(ERROR_BREAK);
            return ACTION_BREAK;
        }

        if (!ok)
        {
            /* End of input */
            g_quit = TRUE;
            return ACTION_QUIT;
        }

        if (isHelp(line))
        {
            help = TRUE;
            continue;
        }

        rdargs = AllocDosObject(DOS_RDARGS, NULL);
        if (rdargs == NULL)
        {
            PrintFault(ERROR_NO_FREE_STORE, NULL);
            g_quit = TRUE;
            return ACTION_QUIT;
        }

        /* ReadArgs() wants the line to end with a newline */
        strcat(line, "\n");
        rdargs->RDA_Source.CS_Buffer = line;
        rdargs->RDA_Source.CS_Length = strlen(line);
        rdargs->RDA_Source.CS_CurChr = 0;
        rdargs->RDA_Flags |= RDAF_NOPROMPT;

        command[0] = '\0';
        ok = ReadArgs(template, args, rdargs) != NULL;
        if (ok)
        {
            /* The string is gone after FreeArgs() */
            if (args[INTERARG_COMMAND])
                strcpy(command, (char *)args[INTERARG_COMMAND]);
            FreeArgs(rdargs);
        }
        FreeDosObject(DOS_RDARGS, rdargs);

        if (!ok || (command[0] != '\0' && !args[INTERARG_COM]))
        {
            PutStr("Invalid response - try again\n");
        }
        else if (args[INTERARG_COM])
        {
            if (command[0] != '\0' ||
                getLine("Command ? ", command, sizeof(command)))
            {
                runCommand(command);
            }
        }
        else if (args[INTERARG_QUIT])
        {
            g_quit = TRUE;
            return ACTION_QUIT;
        }
        else if (args[INTERARG_BACK])
        {
            return ACTION_BACK;
        }
        else if (args[INTERARG_DELETE])
        {
            LONG ioerr = 0;

            if (dirlock != BNULL)
                olddir = CurrentDir(dirlock);
            if (!DeleteFile(name))
                ioerr = IoErr();
            if (dirlock != BNULL)
                CurrentDir(olddir);

            if (ioerr == 0)
                return ACTION_DELETED;
            PrintFault(ioerr, shown);
        }
        else if (args[INTERARG_ENTERTYPE])
        {
            if (isdir)
                return ACTION_ENTER;

            if (dirlock != BNULL)
                olddir = CurrentDir(dirlock);
            typeFile(name);
            if (dirlock != BNULL)
                CurrentDir(olddir);
        }
        else
        {
            return ACTION_NEXT;
        }
    }
}


static
void showline(char *fmt, RAWARG args)
{
    int t;

    for (t = 0; t < g_indent; t++)
        PutStr("     ");

    VPrintf(fmt, args);
}


// Returns TRUE if all lines shown or the user left the listing,
// FALSE if broken by SIGBREAKF_CTRL_C
static
BOOL showfiles(struct table *files, BPTR dirlock, BOOL inter)
{
    CONST_STRPTR argv[2];
    ULONG t;

    qsort(files->entries, files->num, sizeof(char *),
          files->paths ? compare_paths : compare_strings);

    if (inter)
    {
        for (t = 0; t < files->num; t++)
        {
            CONST_STRPTR name = files->entries[t];
            LONG action;

            if (SetSignal(0L,SIGBREAKF_CTRL_C) & SIGBREAKF_CTRL_C)
            {
                SetIoErr(ERROR_BREAK);
                return FALSE;
            }

            action = interact("  %s", files->paths ? FilePart(name) : name,
                              dirlock, name, FALSE);
            if (action == ACTION_BREAK)
                return FALSE;
            if (action == ACTION_BACK || action == ACTION_QUIT)
                break;
        }
    }
    else
    {
        for (t = 0; t < files->num; t += 2)
        {
            argv[0] = files->entries[t];
            argv[1] = t + 1 < files->num ? files->entries[t+1] : "";

            if (SetSignal(0L,SIGBREAKF_CTRL_C) & SIGBREAKF_CTRL_C)
            {
                SetIoErr(ERROR_BREAK);
                return FALSE;
            }

            showline("  %-32.s %s", (RAWARG)argv);
            PutStr("\n");
        }
    }
    return TRUE;
}


/* Show a directory name. In interactive mode the directory is addressed
   by name relative to dirlock, see interact(). */
static
LONG showdir(CONST_STRPTR shown, BPTR dirlock, CONST_STRPTR name, BOOL inter)
{
    if (inter)
        return interact("%s (dir)", shown, dirlock, name, TRUE);

    showline("%s (dir)", (RAWARG)&shown);
    PutStr("\n");

    return ACTION_NEXT;
}


/* Show the full name of a directory found by a pattern */
static
LONG showPatternDir(CONST_STRPTR path, BOOL inter)
{
    LONG action = ACTION_NEXT;
    BPTR l = Lock(path, SHARED_LOCK);

    if (l != BNULL)
    {
        UBYTE name[512];
        name[0] = 0;
        NameFromLock(l, name, 512);
        UnLock(l);
        action = showdir(name, BNULL, path, inter);
    }

    return action;
}


/* Interactive mode: walk through the directories found by a pattern. This
   is done after the matching, which could be confused by deleted entries.
   The type of an entry tells if ALL may enter it. */
static
LONG interPatternDirs(struct table *dirs, BOOL all, BOOL doDirs,
                      BOOL doFiles)
{
    LONG error = RETURN_OK;
    int  t;

    for (t = 0; t < dirs->num && error == RETURN_OK && !g_quit; t++)
    {
        CONST_STRPTR path = dirs->entries[t];
        LONG action = ACTION_NEXT;

        if (doDirs)
            action = showPatternDir(path, TRUE);

        if (action == ACTION_BREAK)
            return RETURN_FAIL;
        if (action == ACTION_BACK)
            break;
        if (action == ACTION_ENTER ||
            (action == ACTION_NEXT && all && dirs->types[t]))
        {
            error = doDir(path, NULL, all, doDirs, doFiles, TRUE);
            error = skipFailed(error, path);
        }
    }

    return error;
}


static
LONG doPatternDir(CONST_STRPTR dirPat, BOOL all, BOOL doDirs, BOOL doFiles, BOOL inter)
{
    struct table files;
    struct table dirs;          /* only used in interactive mode */
    struct AnchorPath *ap;      /* Matching structure */

    LONG  match;                /* Loop variable */
    LONG  error = RETURN_FAIL;

    LONG  ioerr = 0;

    files.entries = NULL;
    files.types = NULL;
    files.typed = FALSE;
    files.paths = inter;        /* the commands need the whole path */
    files.max = 0;
    files.num = 0;

    dirs.entries = NULL;
    dirs.types = NULL;
    dirs.typed = TRUE;
    dirs.paths = TRUE;
    dirs.max = 0;
    dirs.num = 0;

    ap = (struct AnchorPath *)AllocVec(sizeof(struct AnchorPath) + MAX_PATH_LEN, MEMF_CLEAR);

    if(ap != NULL)
    {
        ap->ap_Strlen = MAX_PATH_LEN;
        ap->ap_BreakBits = SIGBREAKF_CTRL_C;

        if ((match = MatchFirst(dirPat, ap)) == 0)
        {
            error = RETURN_OK;
            g_indent++;
            for (;;)
            {
#if USE_SOFTLINKCHECK
                if (SoftlinkDODIR(ap, TRUE, FALSE, DOSBase))
#else /* USE_SOFTLINKCHECK */
                if (ap->ap_Info.fib_DirEntryType > 0)
#endif /* USE_SOFTLINKCHECK */
                {
                    struct DirLock up;
                    BOOL enter;

                    if (doDirs && !inter)
                        showPatternDir(ap->ap_Buf, FALSE);

                    up.lock = ap->ap_Current->an_Lock;
                    up.parent = NULL;

                    enter = all && canEnter(ap->ap_Info.fib_DirEntryType,
                                            up.lock,
                                            ap->ap_Info.fib_FileName, &up);
                    if (inter)
                    {
                        if (!AddEntry(&dirs, ap->ap_Buf, enter))
                        {
                            ioerr = ERROR_NO_FREE_STORE;
                            error = RETURN_FAIL;
                            break;
                        }
                    }
                    else if (enter)
                    {
                        error = doDir(ap->ap_Buf, &up, all, doDirs,
                                      doFiles, inter);
                        error = skipFailed(error, ap->ap_Buf);
                    }
                }
                else if (doFiles)
                {
                    if (!AddEntry(&files,
                                  inter ? (char *)ap->ap_Buf
                                        : (char *)ap->ap_Info.fib_FileName,
                                  ap->ap_Info.fib_DirEntryType))
                    {
                        ioerr = ERROR_NO_FREE_STORE;
                        error = RETURN_FAIL;
                        break;
                    }
                }
                ioerr = IoErr();

                if (error != RETURN_OK)
                {
                    break;
                }
                ap->ap_Strlen = MAX_PATH_LEN;
                match = MatchNext(ap);
                if (match != 0)
                    break;
            }
            if (error == RETURN_OK && inter)
            {
                error = interPatternDirs(&dirs, all, doDirs, doFiles);
                ioerr = IoErr();
            }
            g_indent--;
            if (error == RETURN_OK && files.num != 0 && !g_quit)
            {
                if (!showfiles(&files, BNULL, inter))
                {
                    ioerr = IoErr();
                    error = RETURN_FAIL;
                }

            }
        }
        else
        {
            ioerr = match;
            error = RETURN_FAIL;
        }
        MatchEnd(ap);
        FreeVec(ap);
    }

    freeTable(&dirs);
    freeTable(&files);

    SetIoErr(ioerr);

    return error;
}


static
LONG doDir(CONST_STRPTR dir, struct DirLock *path, BOOL all, BOOL doDirs,
           BOOL doFiles, BOOL inter)
{
    BPTR  lock;
    struct DirLock here;
    static UBYTE buffer[4096];
    struct ExAllControl  *eac;
    LONG error = RETURN_OK;

    struct table  dirs;
    struct table  files;

    dirs.entries = files.entries = NULL;
    dirs.types = files.types = NULL;
    dirs.typed = TRUE;
    files.typed = FALSE;
    dirs.paths = files.paths = FALSE;
    dirs.max = files.max = 0;
    dirs.num = files.num = 0;

    lock = Lock(dir, SHARED_LOCK);

    if (lock != BNULL)
    {
        here.lock = lock;
        here.parent = path;

        eac = AllocDosObject(DOS_EXALLCONTROL, NULL);

        if (eac != NULL)
        {
            BOOL start = (g_indent == 0);   /* not in a subdirectory */
            BOOL back = FALSE;
            int t;

            eac->eac_LastKey = 0;

            error = CheckDir(lock, (struct ExAllData *)buffer, sizeof(buffer), eac, &dirs, &files);
            FreeDosObject(DOS_EXALLCONTROL, eac);

            if (SetSignal(0L,SIGBREAKF_CTRL_C) & SIGBREAKF_CTRL_C)
            {
                SetIoErr(ERROR_BREAK);
                error = RETURN_FAIL;
            }

            /* ALL walks the subdirectories even when only files are
               listed; their names are shown only when directories are */
            if (error == 0 && (doDirs || all))
            {
                if (dirs.num != 0)
                {
                    g_indent++;

                    //qsort(dirs.entries, dirs.num, sizeof(char *), compare_strings);

                    // Output the directories
                    for (t = 0; t < dirs.num; t++)
                    {
                        STRPTR dirname = dirs.entries[t];
                        LONG action = ACTION_NEXT;

                        if (doDirs)
                            action = showdir(dirname, lock, dirname, inter);

                        if (action == ACTION_BREAK)
                        {
                            error = RETURN_FAIL;
                            break;
                        }
                        if (action == ACTION_BACK || action == ACTION_QUIT)
                        {
                            // There is no level above the start directory:
                            // go on with its files (like AmigaOS)
                            back = !start;
                            break;
                        }
                        if (action == ACTION_DELETED)
                            continue;

                        // Recurse into subdirectories if "ALL" was specified by the user
                        // or if ENTER was chosen in interactive mode
                        if (action == ACTION_ENTER ||
                            (all && canEnter(dirs.types[t], lock, dirname, &here)))
                        {
                            char *newpath;
                            int len;
                            int pathlen = strlen(dir);

                            len = pathlen + strlen(dirs.entries[t]) + 2;
                            newpath = AllocVec(len, MEMF_ANY);

                            if (newpath != NULL)
                            {
                                CopyMem(dir, newpath, pathlen + 1);
                                if (AddPart(newpath, dirs.entries[t], len))
                                {
                                    error = doDir(newpath, &here, all, doDirs, doFiles, inter);
                                }
                                else
                                {
                                    SetIoErr(ERROR_LINE_TOO_LONG);
                                    error = RETURN_ERROR;
                                }
                                error = skipFailed(error, newpath);
                                FreeVec(newpath);
                            }
                            else
                            {
                                SetIoErr(ERROR_NO_FREE_STORE);
                                error = RETURN_FAIL;
                            }
                            if (error != RETURN_OK || g_quit)
                                break;
                        }
                    }
                    g_indent--;
                }
            }

            // Output the files
            if (error == RETURN_OK && !back && !g_quit &&
                files.num != 0 && doFiles)
            {
                if (!showfiles(&files, lock, inter))
                {
                    error = RETURN_FAIL;
                }

            }

            freeTable(&dirs);
            freeTable(&files);

        }
        else
        {
            SetIoErr(ERROR_NO_FREE_STORE);
            error = RETURN_FAIL;
        }

        /* UnLock() resets IoErr(), which tells the caller why we failed */
        {
            LONG ioerr = IoErr();

            UnLock(lock);
            SetIoErr(ioerr);
        }
    }
    else
    {
#if USE_SOFTLINKCHECK

        struct DevProc *dvp;
        LONG ioerr;

        error = RETURN_FAIL;
        ioerr = IoErr();

        if (ioerr == ERROR_OBJECT_NOT_FOUND &&
            (dvp = GetDeviceProc(dir, NULL)))
        {
            if (ReadLink(dvp->dvp_Port, dvp->dvp_Lock, dir, buffer, sizeof(buffer) - 1) > 0)
            {
                buffer[sizeof(buffer) - 1] = '\0';

                Printf("Warning: Skipping dangling softlink %s -> %s\n",
                       (LONG) dir, (LONG) buffer);

                error = RETURN_OK;
            }

            FreeDeviceProc(dvp);
        }

        SetIoErr(ioerr);

#else /* USE_SOFTLINKCHECK */

        error = RETURN_FAIL;

#endif /* USE_SOFTLINKCHECK */
    }

    return error;
}


static
int CheckDir(BPTR lock, struct ExAllData *ead, ULONG eadSize,
             struct ExAllControl *eac, struct table *dirs,
             struct table *files)
{
    int   error = RETURN_OK;
    BOOL  loop;
    struct ExAllData *oldEad = ead;

    do
    {
        ead = oldEad;
        loop = ExAll(lock, ead, eadSize, ED_COMMENT, eac);

        if(!loop && IoErr() != ERROR_NO_MORE_ENTRIES)
        {
            error = RETURN_ERROR;
            break;
        }

        if(eac->eac_Entries != 0)
        {
            do
            {

#if USE_SOFTLINKCHECK
                if (ead->ed_Type == ST_SOFTLINK)
                {
                    BPTR dirlock, l;

                    dirlock = CurrentDir(lock);
                    l = Lock(ead->ed_Name, ACCESS_READ);
                    CurrentDir(dirlock);

                    if (l)
                    {
                        UBYTE _fib[sizeof(struct FileInfoBlock) + 3];
                        struct FileInfoBlock *fib = (APTR) (((IPTR) _fib + 3) & ~3);

                        if (Examine(l, fib))
                        {
                            ead->ed_Type = fib->fib_DirEntryType;
                            //ead->ed_Size = fib->fib_Size;
                        }

                        UnLock(l);
                    }
                }
#endif /* USE_SOFTLINKCHECK */

                if (!AddEntry(ead->ed_Type > 0 ? dirs : files, ead->ed_Name,
                              ead->ed_Type))
                {
                    loop = 0;
                    error = RETURN_FAIL;
                    SetIoErr(ERROR_NO_FREE_STORE);
                    break;
                }

                ead = ead->ed_Next;
            }
            while(ead != NULL);
        }
    }
    while((loop) && (error == RETURN_OK));

    return error;
}


/* Is lock a directory above dir? */
static
BOOL isAbove(BPTR lock, BPTR dir)
{
    BPTR parent;
    BOOL same = FALSE;

    dir = ParentDir(dir);

    while (dir && !same)
    {
        same = (SameLock(lock, dir) == LOCK_SAME);
        parent = same ? BNULL : ParentDir(dir);
        UnLock(dir);
        dir = parent;
    }

    return same;
}


/* May ALL enter the directory name of this type in dirlock? A soft link
   or hard-linked directory is not entered if it leads to a file, or to a
   directory on the path walked to it or above where the walk started
   (the path's last entry), which would loop. One that cannot be locked
   is entered, so that listing it reports the error. */
static
BOOL canEnter(LONG type, BPTR dirlock, CONST_STRPTR name,
              struct DirLock *path)
{
    struct FileInfoBlock *fib;
    BPTR  lock, olddir;
    BOOL  enter = TRUE;

    if (type != ST_SOFTLINK && type != ST_LINKDIR)
        return TRUE;

    olddir = CurrentDir(dirlock);
    lock = Lock(name, SHARED_LOCK);
    CurrentDir(olddir);

    if (lock == BNULL)
        return TRUE;

    if ((fib = AllocDosObject(DOS_FIB, NULL)) != NULL)
    {
        if (Examine(lock, fib) && fib->fib_DirEntryType < 0)
            enter = FALSE;
        FreeDosObject(DOS_FIB, fib);
    }

    for (; enter && path != NULL; path = path->parent)
    {
        if (SameLock(lock, path->lock) == LOCK_SAME)
            enter = FALSE;
        else if (path->parent == NULL && isAbove(lock, path->lock))
            enter = FALSE;
    }

    UnLock(lock);

    return enter;
}


/* A directory found by ALL that cannot be listed doesn't end the walk:
   report it and go on with the next one. Only a break or running out of
   memory stops it. */
static
LONG skipFailed(LONG error, CONST_STRPTR dir)
{
    LONG ioerr = IoErr();

    if (error == RETURN_OK || ioerr == ERROR_BREAK ||
        ioerr == ERROR_NO_FREE_STORE)
        return error;

    PrintFault(ioerr, dir);
    g_skipped++;

    return RETURN_OK;
}


/* Read a line without its newline. What doesn't fit in the buffer is
   dropped. Returns FALSE at the end of the input. */
static
BOOL getLine(CONST_STRPTR prompt, TEXT *buffer, LONG buflen)
{
    LONG len;

    PutStr(prompt);
    Flush(Output());

    if (FGets(Input(), buffer, buflen) == NULL)
        return FALSE;

    len = strlen(buffer);
    if (len > 0 && buffer[len - 1] == '\n')
    {
        buffer[len - 1] = '\0';
    }
    else if (len == buflen - 1)
    {
        LONG c;

        do
        {
            c = FGetC(Input());
        }
        while (c != '\n' && c != -1);
    }

    return TRUE;
}
