/*
    Copyright (C) 1995-2026, The AROS Development Team. All rights reserved.
*/

/* TODO:
   Break support (and +(0L) before execution) -- CreateNewProc()?
 */

#define __EXEC_NOLIBBASE__

#include <aros/debug.h>

#include <dos/dos.h>
#include <dos/stdio.h>
#include <dos/cliinit.h>
#include <exec/execbase.h>
#include <exec/libraries.h>
#include <exec/lists.h>
#include <libraries/expansionbase.h>
#include <proto/alib.h>
#include <proto/dos.h>
#include <proto/exec.h>

#include <ctype.h>
#include <string.h>

#include "Shell.h"

#if defined(DEBUG) && (DEBUG > 0)
#undef SysBase
#define SysBase ((struct ExecBase *)(ss->ss_SysBase))
#undef DOSBase
#define DOSBase ss->ss_DOSBase
#if defined(__mc68000__)
#undef bug
#define bug  ((struct AROSSupportBase *)(SysBase->DebugAROSBase))->kprintf
#endif
#endif

/* Prevent inclusion of the ErrorOutput() linklib
 * routine from -lamiga, so that we don't need a global
 * SysBase
 */
#define ErrorOutput()  (((struct Process *)FindTask(NULL))->pr_CES)

#define IS_SYSTEM ((ss->flags & (FNF_VALIDFLAGS | FNF_SYSTEM)) == (FNF_VALIDFLAGS | FNF_SYSTEM))
#define IS_SCRIPT (cli->cli_CurrentInput != cli->cli_StandardInput)

static LONG executeLine(ShellState *ss, STRPTR commandArgs);

BOOL setInteractive(struct CommandLineInterface *cli, ShellState *ss)
{
    D(
        bug("Shell %ld: Flags = 0x%lx\n", ss->cliNumber, ss->flags);
        bug("Shell %ld: cli_Interactive = %ld\n", ss->cliNumber, cli->cli_Interactive);
        bug("Shell %ld: cli_Background = %ld\n", ss->cliNumber, cli->cli_Background);
        bug("Shell %ld: cli_CurrentInput = %p\n", ss->cliNumber, cli->cli_CurrentInput);
        bug("Shell %ld: cli_StandardInput = %p\n", ss->cliNumber, cli->cli_StandardInput);
    )
    if (!cli->cli_Background && IS_SCRIPT)
        cli->cli_Background = DOSTRUE;

    cli->cli_Interactive = (cli->cli_Background || IS_SCRIPT || IS_SYSTEM) ? DOSFALSE : DOSTRUE;
    D(
        bug("Shell %ld: cli_Interactive => %ld\n", ss->cliNumber, cli->cli_Interactive);
        bug("Shell %ld: cli_Background => %ld\n", ss->cliNumber, cli->cli_Background);
    )

    return cli->cli_Interactive;
}

/* First we execute the script, then we interact with the user */
LONG interact(ShellState *ss)
{
    struct CommandLineInterface *cli = Cli();
    Buffer in = {0}, out = {0};
    BOOL moreLeft = FALSE;
    BOOL initialCommand = (ss->flags & FNF_INITIALCOMMAND) != 0;
    LONG error = 0;

    /* Executing a script marks the shell as background, so remember how the
     * shell itself was created - that is what decides whether it goes back to
     * being interactive once the script is done.
     */
    ss->background = cli->cli_Background ? TRUE : FALSE;

    setInteractive(cli, ss);

    /* readLine() writes up to LINE_MAX bytes plus a terminator straight
     * into in.buf. */
    if (!bufferExpand(&in, LINE_MAX + 1, ss))
        return ERROR_NO_FREE_STORE;

    do {
        if ((error = Redirection_init(ss)) == 0)
        {
            if (!initialCommand)
                cliPrompt(ss);
            initialCommand = FALSE;

            bufferReset(&in); /* reuse allocated buffers */
            bufferReset(&out);

            D(bug("Shell %ld: Reading in a line of input...\n",
                ss->cliNumber));
            error = readLine(ss, cli, &in, &moreLeft);
            D(
                char tmpchr;
                if (in.len > 0)
                {
                    tmpchr = in.buf[in.len - 1];
                    in.buf[in.len - 1] = 0;
                }
                bug("Shell %ld: moreLeft=%d, error=%ld, Line is: "
                    "%ld bytes (%s)\n",
                    ss->cliNumber, moreLeft, error, in.len, in.buf);
                if (in.len > 0)
                    in.buf[in.len - 1] = tmpchr;
            )

            if (error == 0 && in.len > 0)
                error = checkLine(ss, &in, &out, TRUE);

            /* The command may have modified cli_Background.
             * C:Execute does that.
             */
            setInteractive(cli, ss);

            /* As per AmigaMail Vol 2, "II-65: Writing a UserShell" */
            if (IS_SYSTEM && !IS_SCRIPT)
                moreLeft = FALSE;

            if (!cli->cli_Interactive)
            {
                if (cli->cli_ReturnCode >= cli->cli_FailLevel) {
                    moreLeft = FALSE;
                    D(bug("Shell: cli_ReturnCode (%ld) >= cli->cli_FailLevel (%ld)\n", cli->cli_ReturnCode, cli->cli_FailLevel));
                }

                if (CheckSignal(SIGBREAKF_CTRL_D))
                {
                    PrintFault(ERROR_BREAK, "Shell");
                    moreLeft = FALSE;
                }
            }

            Redirection_release(ss);
        }

        if (moreLeft)
            continue;

        popInterpreterState(ss);

        if (cli->cli_Interactive)
        {
            Printf("Process %ld ending\n", ss->cliNumber);
            Flush(Output());
            break;
        }

        if (IS_SCRIPT) {
            D(bug("Shell %ld: Closing CLI input 0x%08lx\n", ss->cliNumber,
                cli->cli_CurrentInput));
            Close(cli->cli_CurrentInput);

            /* Now that we've closed CurrentInput, we can delete
             * the CommandFile.
             */
            if (AROS_BSTR_strlen(cli->cli_CommandFile))
            {
                DeleteFile(AROS_BSTR_ADDR(cli->cli_CommandFile));
                AROS_BSTR_setstrlen(cli->cli_CommandFile, 0);
            }

            cli->cli_CurrentInput = cli->cli_StandardInput;
            cli->cli_Background = (ss->background ||
                    !IsInteractive(cli->cli_CurrentInput)) ? DOSTRUE : DOSFALSE;

            setInteractive(cli, ss);
        }


        /* As per AmigaMail Vol 2, "II-65: Writing a UserShell",
         * if we were running a SYSTEM command, we're done now.
         */
        moreLeft = cli->cli_Interactive;

        if (cli->cli_Interactive) {
            D(bug("Shell %ld: Flushing output 0x%lx, error 0x%lx\n",
                ss->cliNumber, Output(), ErrorOutput()));
            Flush(Output());
            Flush(ErrorOutput());
        }
    } while (moreLeft);

    bufferFree(&in, ss);
    bufferFree(&out, ss);

    return error;
}


/* Take care of one command line */
LONG checkLine(ShellState *ss, Buffer *in, Buffer *out, BOOL echo)
{
    struct CommandLineInterface *cli = Cli();
    BOOL haveCommand = FALSE;
    BOOL convertFailed = FALSE;
    LONG result;

    result = convertLine(ss, in, out, &haveCommand);

    if (result != 0)
        convertFailed = TRUE;

    if (result == 0)
    {
        D(
            char tmpchr;
            if (out->len > 0)
            {
                tmpchr = out->buf[out->len - 1];
                out->buf[out->len - 1] = 0;
            }
            bug("convertLine: haveCommand = %d, out->buf=%s\n", haveCommand,
                out->buf);
            if (out->len > 0)
                out->buf[out->len - 1] = tmpchr;
        )
        /* Only a comment or dot command ? */
        if (haveCommand == FALSE)
            goto exit;

        if (echo)
            cliEcho(ss, out->buf);

        if (SysBase->ex_DebugFlags & EXECDEBUGF_SHELL)
        {
            /* name every command on the debug output, the only
               output a machine with no display can show */
            char tmpchr = 0;

            if (out->len > 0)
            {
                tmpchr = out->buf[out->len - 1];
                out->buf[out->len - 1] = 0;
            }
            D(bug("[Shell] %s %s\n", ss->command + 2, out->buf));
            if (out->len > 0)
                out->buf[out->len - 1] = tmpchr;
        }

        /* OK, we've got a command. Let's execute it! */
        result = executeLine(ss, out->buf);
    }

    /* If the command changed the cli's definition
     * of cli_StandardInput/StandardOutput, let's
     * reflect that.
     *
     * This also stops redirection, so that command errors go to
     * the console instead of the redirected file.
     */
    SelectInput(cli->cli_StandardInput);
    SelectOutput(cli->cli_StandardOutput);

    if (result)
    {
        D(bug("convertLine: error = %ld faillevel=%ld\n", result,
            cli->cli_FailLevel));
        cli->cli_Result2 = result;

        /*
         * executeLine() reports its own failures. Everything convertLine()
         * rejects, above all a redirection whose file would not open, used to
         * reach here and go no further than Result2, so the command simply did
         * not run and said nothing about it.
         */
        if (convertFailed)
            PrintFault(result, NULL);
    }

exit:

    cliVarNum(ss, "RC", cli->cli_ReturnCode);
    cliVarNum(ss, "Result2", cli->cli_Result2);

    if (cli->cli_Interactive)
    {
        Flush(ErrorOutput());
        Flush(Output());
    }

    return result;
}

/* Function: unloadCommand
 *
 * Action:   Free the resources held by a (loaded) command.
 *
 * Input:    ShellState    *ss              --  this state
 *           BPTR           commandSeg      --  segment of the program to unload
 *           BOOL           homeDirChanged  --  home changed flag
 *
 * Output:   --
 */
static void unloadCommand(ShellState *ss, BPTR commandSeg,
                          BOOL homeDirChanged, BOOL residentCommand)
{
    struct CommandLineInterface *cli = Cli();

    if (homeDirChanged)
        UnLock(SetProgramDir(ss->oldHomeDir));

    SetProgramName("");

    if (!cli->cli_Module)
        return;

    if (residentCommand)
    {
        struct Segment *residentSeg = (struct Segment *)BADDR(commandSeg);

        Forbid();

        /* Decrease usecount */
        if (residentSeg->seg_UC > 0)
            residentSeg->seg_UC--;

        Permit();
    }
    else
    {
        /*
         * Unload what cli_Module holds now, as the Kickstart CLI does, not the
         * segment we loaded. Self-decrunching executables (PowerPacker,
         * Imploder and similar stubs, common on old disks) unpack into new
         * memory, free their own packed hunks and put the new SegList into
         * cli_Module for the CLI to unload. Unloading the original segment
         * again freed it twice and leaked the unpacked one.
         */
        UnLoadSeg(cli->cli_Module);
    }

    cli->cli_Module = BNULL;
}

/* Function: loadCommand
 *
 * Action:   Load a command, searching the resident lists, paths and C:
 *
 * Input:    ShellState    *ss              --  this state
 *           STRPTR         commandName     --  the command to load
 *           BOOL          *homeDirChanged  --  home changed result
 *           BPTR          *scriptLock      --  lock of script if one
 *
 * Output:   BPTR  --  segment of the loaded command or NULL if there was an
 *                     error
 */
static BPTR loadCommand(ShellState *ss, STRPTR commandName, BPTR *scriptLock,
                        BOOL *homeDirChanged, BOOL *residentCommand)
{
    struct CommandLineInterface *cli = Cli();
    BPTR oldCurDir;
    BPTR commandSeg = BNULL;
    BPTR  *paths;
    struct Segment *residentSeg;
    BOOL absolutePath = strpbrk(commandName, "/:") != NULL;
    BPTR file;
    LONG err = 0;

    /* We check the resident lists only if we do not have an absolute path */
    if (!absolutePath)
    {
        Forbid();

        /* Check regular list first... */
        residentSeg = FindSegment(commandName, NULL, FALSE);

        if (residentSeg == NULL)
        {
            /* ... then the system list */
            residentSeg = FindSegment(commandName, NULL, TRUE);
        }

        if (residentSeg != NULL)
        {
            /* Can we use this command? */
            if (residentSeg->seg_UC == CMD_INTERNAL || residentSeg->seg_UC >= 0)
            {
                if (residentSeg->seg_UC >= 0)
                    residentSeg->seg_UC++;

                Permit();
                *residentCommand = TRUE;
                return MKBADDR(residentSeg);
            }
        }

        Permit();
    }

    oldCurDir = CurrentDir(BNULL);
    CurrentDir(oldCurDir);

    file = Open(commandName, MODE_OLDFILE);
    err = IoErr();

    if (!file)
    {
        if
        (
            absolutePath ||                 /* If this was an absolute path, we don't check the paths set by
                                               'path' or the C: multiassign */
            err == ERROR_OBJECT_IN_USE  /* The object might be exclusively locked */
        )
            return BNULL;

        /* Search the command in the path */
        for
        (
            paths = (BPTR *)BADDR(cli->cli_CommandDir);
            file == BNULL && paths != NULL;
            paths = (BPTR *)BADDR(paths[0])    /* Go on with the next path */
        )
        {
            CurrentDir(paths[1]);
            file = Open(commandName, MODE_OLDFILE);
        }

        /* The last resort -- the C: multiassign */
        if (!file)
        {
            commandName -= 2;
            file = Open(commandName, MODE_OLDFILE);
        }
    }

    if (file)
    {
        commandSeg = LoadSeg(commandName);
        err = IoErr();

        if (commandSeg)
        {
            BPTR lock = ParentOfFH(file);

            if (lock)
            {
                ss->oldHomeDir = SetProgramDir(lock);
                *homeDirChanged = TRUE; /* TODO merge */
            }
        }
        /* Do not attempt to execute corrupted executables (BAD_HUNK)
         * Do not swallow original error code */
        if (!commandSeg && err == ERROR_NOT_EXECUTABLE) {
            struct FileInfoBlock *fib = AllocDosObject(DOS_FIB, NULL);
            if (fib && ExamineFH(file, fib) && (fib->fib_Protection & FIBF_SCRIPT))
            {
                commandSeg = LoadSeg("C:Execute");
                if (commandSeg) {
                    *scriptLock = Lock(commandName, SHARED_LOCK);
                    if (*scriptLock == BNULL) {
                        UnLoadSeg(commandSeg);
                        commandSeg = BNULL;
                    }
                }
            }
            else
                err = ERROR_FILE_NOT_OBJECT;
            FreeDosObject(DOS_FIB, fib);
        }

        Close(file);
    } else
        err = IoErr();

    CurrentDir(oldCurDir);
    SetIoErr(err);

    return commandSeg;
}

/* Function: executeLine
 *
 * Action:   Execute one line of commands
 *
 * Input:    ShellState         *ss           --  this state
 *           STRPTR              commandArgs  --  arguments of the 'command'
 *
 * Output:   LONG  --  error code or 0 if everything went OK
 */
static LONG executeLine(ShellState *ss, STRPTR commandArgs)
{
    struct CommandLineInterface *cli = Cli();
    STRPTR command = ss->command + 2;
    BOOL homeDirChanged = FALSE, residentCommand = FALSE;
    BPTR module, scriptLock = BNULL;
    LONG error = 0;
    TEXT *cmd;
    ULONG cmdSize = (commandArgs ? strlen(commandArgs) : 0)
        + FILE_MAX + 4;

    D(bug("[Shell] executeLine: %s %s\n", command, commandArgs));

    /* Reserve only what can be written below: an optional quoted path
     * (limited to FILE_MAX by NameFromLock), a separating space, the
     * already parsed argument string, and the terminator.
     */
    cmd = AllocVec(cmdSize, MEMF_ANY);
    if (!cmd) {
        PrintFault(ERROR_NO_FREE_STORE, NULL);
        return ERROR_NO_FREE_STORE;
    }

    module = loadCommand(ss, command, &scriptLock,
                         &homeDirChanged, &residentCommand);

    /* Set command name even if we couldn't load the command to be able to
       report errors correctly */
    SetProgramName(command);

    if (module)
    {
        struct Process *pr = (struct Process *) FindTask(NULL);
        ULONG defaultStack = cli->cli_DefaultStack * CLI_DEFAULTSTACK_UNIT;
        STRPTR oldtaskname = pr->pr_Task.tc_Node.ln_Name;
        ULONG mem_before = 0;
        ULONG sig_before = pr->pr_Task.tc_SigAlloc;
        ULONG sig_after;
        ULONG sigmask;
        BYTE sigbit;

        BPTR seglist = residentCommand ? ((struct Segment *)BADDR(module))->seg_Seg : module;

        STRPTR dst = cmd, src;
        LONG len = 0;

        if (scriptLock)
        {
            *dst++ = '"';
            if (NameFromLock(scriptLock, dst, FILE_MAX) == 0) {
                error = IoErr(); /* bad FS handler ? */
                goto errexit;
            }
            while (*++dst != '\0');

            *dst++ = '"';
            *dst++ = ' ';
            UnLock(scriptLock);
            len = dst - cmd;
        }

        src = commandArgs;
        for (; src && *src != '\0'; ++dst, ++src, ++len)
            *dst = *src;
        *dst = '\0';

        D(bug("[Shell] command loaded: len=%ld, args=%s\n", len, cmd));
        SetIoErr(0); /* Clear error before we execute this command */
        SetSignal(0, SIGBREAKF_CTRL_C | SIGBREAKF_CTRL_D);

        cli->cli_Module = seglist;
        pr->pr_Task.tc_Node.ln_Name = command;

        mem_before = FindVar("__debug_mem", LV_VAR) ? AvailMem(MEMF_ANY) : 0;
        /* The command's "$STACK:" cookie, as AmigaOS 3.2's Shell */
        cli->cli_ReturnCode = RunCommand(seglist, ScanStackToken(seglist, defaultStack), cmd, len);
        error = (cli->cli_ReturnCode == RETURN_OK) ? 0 : IoErr();

        /* Update the state of the cli_Interactive field */
        setInteractive(cli, ss);

        /*
            Check if running the command has changed signal bits of the Shell
            process. If there is a difference the signals will be set or freed
            to avoid that the Shell runs out of free signals.
         */
        sig_after = pr->pr_Task.tc_SigAlloc;
        if (sig_before != sig_after)
        {
            for (sigbit = 0; sigbit < 32; sigbit++)
            {
                sigmask = 1L << sigbit;
                if ((sig_before & sigmask) && !(sig_after & sigmask))
                {
                    /* Command has deleted signal => set it */
                    Printf("*** '%s' returned with freed signal 0x%lx\n", command, sigmask);
                    AllocSignal(sigbit);
                }
                else if (!(sig_before & sigmask) && (sig_after & sigmask))
                {
                    /* Command has set signal => free it */
                    Printf("*** '%s' returned with unfreed signal 0x%lx\n", command, sigmask);
                    FreeSignal(sigbit);
                }
            }
        }

        if (mem_before)
        {
            ULONG mem_after = AvailMem(MEMF_ANY);
            Printf("Memory leak of %lu bytes\n", mem_before - mem_after);
        }

        D(bug("[Shell] returned %ld (%ld): %s\n", cli->cli_ReturnCode,
            error, command));
        pr->pr_Task.tc_Node.ln_Name = oldtaskname;
        unloadCommand(ss, module, homeDirChanged, residentCommand);

        /* If command couldn't be started, explain why */
        if (cli->cli_ReturnCode == -1)
            PrintFault(error, command);
    }
    else
    {
        /* SFS returns ERROR_INVALID_COMPONENT_NAME if you try to open "" */
        error = IoErr();

        if (error == ERROR_OBJECT_WRONG_TYPE ||
            error == ERROR_OBJECT_NOT_FOUND ||
            error == ERROR_INVALID_COMPONENT_NAME)
        {
            BPTR lock = Lock(command, SHARED_LOCK);

            if (lock)
            {
                struct FileInfoBlock *fib = AllocDosObject(DOS_FIB, NULL);

                if (fib)
                {
                    if (Examine(lock, fib))
                    {
                        if (fib->fib_DirEntryType > 0)
                        {
                            setPath(ss, lock);
                            lock = CurrentDir(lock);
                        }
                        else
                            SetIoErr(ERROR_OBJECT_WRONG_TYPE);
                    }

                    FreeDosObject(DOS_FIB, fib);
                }

                error = IoErr();

                /* UnLock the old currentdir */
                UnLock(lock);
            }
        }
        PrintFault(error, command);
    }
errexit:
    FreeVec(cmd);
    return error;
}

void setPath(ShellState *ss, BPTR lock)
{
    BPTR dir;
    STRPTR buf;
    ULONG i = 0;

    if (lock)
        dir = lock;
    else
        dir = CurrentDir(BNULL);

    if (dir != BNULL)
    {
        do
        {
            i += 256;
            buf = AllocVec(i, MEMF_ANY);

            if (buf == NULL)
                break;

            if (NameFromLock(dir, buf, i))
            {
                SetCurrentDirName(buf);
                FreeVec(buf);
                break;
            }

            FreeVec(buf);
        }  while (IoErr() == ERROR_LINE_TOO_LONG);

        if (lock == BNULL)
            CurrentDir(dir);
    }
}

#undef SysBase
#undef DOSBase

__startup AROS_CLI(ShellStart)
{
    LONG error;
    ShellState *ss;
    APTR DOSBase;
    struct Process *me = (struct Process *)FindTask(NULL);
    struct CommandLineInterface *cli;
    IPTR prntArgs[2];

    DOSBase = OpenLibrary("dos.library",36);
    if (!DOSBase)
        return RETURN_FAIL;

    D(bug("[Shell] executing\n"));
    ss = AllocMem(sizeof(ShellState), MEMF_CLEAR);
    if (!ss) {
        SetIoErr(ERROR_NO_FREE_STORE);
        CloseLibrary(DOSBase);
        return RETURN_FAIL;
    }

    ss->ss_DOSBase = DOSBase;
    ss->ss_SysBase = SysBase;

    /* Cache the CLI flags, passed in by the AROS_CLI() macro */
    ss->flags = AROS_CLI_Flags;

    /* Select the input and output streams.
     * We don't use CurrentInput here, as it may
     * contain our script input.
     *
     * Note that if CurrentInput contained, for example:
     * ECHO ?
     * DIR
     *
     * The behaviour would be that ECHO would put its
     * ReadArgs query onto StandardOutput, and expects
     * its input on StandardInput, and then execute DIR.
     *
     * This is AOS compatible behavior. It would be
     * incorrect to assume that ECHO would print "DIR" on
     * StandardOutput
     */
    cli = Cli();

    SelectInput(cli->cli_StandardInput);
    SelectOutput(cli->cli_StandardOutput);
    setPath(ss, BNULL);

    ss->cliNumber = me->pr_TaskNum;
    cliVarNum(ss, "process", ss->cliNumber);

    initDefaultInterpreterState(ss);

    prntArgs[0] = me->pr_TaskNum;
    if (AROS_CLI_Type == CLI_RUN) {
        VFPrintf(cli->cli_StandardError, "[CLI %ld]\n", (RAWARG)prntArgs);
    }
    /* DOS sets cli_Background from the streams before interact() runs. */
    if (AROS_CLI_Type == CLI_NEWCLI && !cli->cli_Background) {
        VFPrintf(cli->cli_StandardOutput, "New Shell process %ld\n", (RAWARG)prntArgs);
    }

    error = interact(ss);

    D(bug("Shell %ld: exiting, error = %ld\n", ss->cliNumber, error));

    freeInterpreterState(ss);

    FreeMem(ss, sizeof(ShellState));

    /* Make sure Input(), Output() and pr_CES don't
     * point to any dangling files.
     */
    SelectInput(BNULL);
    SelectOutput(BNULL);
    me->pr_CES = BNULL;

    CloseLibrary(DOSBase);

    return error ? RETURN_FAIL : RETURN_OK;
}
