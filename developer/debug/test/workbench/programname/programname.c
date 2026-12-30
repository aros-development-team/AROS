/*
    Copyright (C) 2026, The AROS Development Team. All rights reserved.

    OpenWorkbenchObject() looks for a program without a path in the current
    directory and in the caller's command path.

    The test puts a drawer with a copy of itself and a tool icon in front of
    its command path and opens the copy by its name. The copy creates a file
    beside itself that says how it was started. A name that does not exist
    anywhere must be refused.
*/

#include <dos/dos.h>
#include <dos/dosextens.h>
#include <exec/memory.h>
#include <workbench/workbench.h>
#include <proto/dos.h>
#include <proto/exec.h>
#include <proto/icon.h>
#include <proto/wb.h>

#include <stdio.h>
#include <string.h>

#define TOOL "programname-tool"

static char drawer[40], tool[80], marker[80], by_workbench[80], by_shell[80];

static int exists(const char *name)
{
    BPTR lock = Lock((STRPTR)name, SHARED_LOCK);

    if (lock)
        UnLock(lock);
    return lock != BNULL;
}

static int create_file(const char *name)
{
    BPTR fh = Open((STRPTR)name, MODE_NEWFILE);

    if (fh)
        Close(fh);
    return fh != BNULL;
}

static int create_drawer(const char *name)
{
    BPTR lock = CreateDir((STRPTR)name);

    if (lock)
        UnLock(lock);
    return lock != BNULL;
}

static int copy_program(void)
{
    char name[256], path[280];
    UBYTE *buffer = AllocVec(65536, MEMF_ANY);
    BPTR in = BNULL, out = BNULL;
    LONG len = -1;

    if (buffer && GetProgramName((STRPTR)name, sizeof(name)))
    {
        strcpy(path, "PROGDIR:");
        AddPart((STRPTR)path, FilePart((STRPTR)name), sizeof(path));
        in = Open((STRPTR)path, MODE_OLDFILE);
        out = Open((STRPTR)tool, MODE_NEWFILE);
        if (in && out)
            while ((len = Read(in, buffer, 65536)) > 0)
                if (Write(out, buffer, len) != len)
                {
                    len = -1;
                    break;
                }
    }
    if (in)
        Close(in);
    if (out)
        Close(out);
    FreeVec(buffer);
    return len == 0;
}

static int make_icon(void)
{
    struct DiskObject *icon = GetDefDiskObject(WBTOOL);
    STRPTR *tooltypes;
    BOOL ok;

    if (!icon)
        return 0;
    /* The default icon has the tool type CLI. */
    tooltypes = icon->do_ToolTypes;
    icon->do_ToolTypes = NULL;
    ok = PutDiskObject((STRPTR)tool, icon);
    icon->do_ToolTypes = tooltypes;
    FreeDiskObject(icon);
    return ok;
}

/* Open a program by its name with the drawer in front of the command path. */
static int open_program(const char *name, BOOL *opened)
{
    struct CommandLineInterface *cli = Cli();
    BPTR *entry = AllocVec(2 * sizeof(BPTR), MEMF_CLEAR);
    BPTR old_path = cli->cli_CommandDir;

    if (!entry || !(entry[1] = Lock((STRPTR)drawer, SHARED_LOCK)))
    {
        printf("FAIL: cannot set the command path\n");
        FreeVec(entry);
        return 0;
    }
    entry[0] = old_path;
    cli->cli_CommandDir = MKBADDR(entry);
    *opened = OpenWorkbenchObject((STRPTR)name, TAG_DONE);
    cli->cli_CommandDir = old_path;
    UnLock(entry[1]);
    FreeVec(entry);
    return 1;
}

static int check_program(void)
{
    BOOL opened = FALSE;
    int i, ok;

    if (!open_program(TOOL, &opened))
        return 0;
    if (!opened)
    {
        printf("FAIL: the program was not opened\n");
        return 0;
    }
    /* The program runs asynchronously. Allow 20 seconds. */
    for (i = 0; i < 200 && !exists(by_workbench) && !exists(by_shell); i++)
        Delay(5);
    ok = exists(by_workbench);
    printf("%s: the program %s\n", ok ? "PASS" : "FAIL",
           ok ? "was started" : i == 200 ? "did not start" : "was started from the Shell");
    /* Let the program end before it is removed. */
    Delay(50);
    return ok;
}

int main(int argc, char **argv)
{
    char icon[90];
    BOOL opened = FALSE;
    int ok;

    /* The copy finds the marker beside it. */
    if (exists("PROGDIR:tool.marker"))
        return create_file(argc == 0 ? "PROGDIR:workbench" : "PROGDIR:shell") ? RETURN_OK : RETURN_FAIL;

    if (!Cli())
        return RETURN_FAIL;

    snprintf(drawer, sizeof(drawer), "T:programname-%lx", (unsigned long)(IPTR)FindTask(NULL));
    snprintf(tool, sizeof(tool), "%s/" TOOL, drawer);
    snprintf(icon, sizeof(icon), "%s.info", tool);
    snprintf(marker, sizeof(marker), "%s/tool.marker", drawer);
    snprintf(by_workbench, sizeof(by_workbench), "%s/workbench", drawer);
    snprintf(by_shell, sizeof(by_shell), "%s/shell", drawer);

    if (!create_drawer(drawer))
    {
        printf("FAIL: cannot create %s\n", drawer);
        return RETURN_FAIL;
    }

    if (!create_file(marker) || !copy_program() || !make_icon())
    {
        printf("FAIL: cannot set up %s\n", drawer);
        ok = 0;
    }
    else
    {
        ok = check_program();

        if (!open_program("programname-no-such-program", &opened))
            ok = 0;
        else
        {
            printf("%s: a program that does not exist is %s\n", opened ? "FAIL" : "PASS",
                   opened ? "reported as opened" : "refused");
            ok &= !opened;
        }
    }

    DeleteFile((STRPTR)by_workbench);
    DeleteFile((STRPTR)by_shell);
    DeleteFile((STRPTR)marker);
    DeleteFile((STRPTR)icon);
    DeleteFile((STRPTR)tool);
    if (!DeleteFile((STRPTR)drawer))
        printf("cannot remove %s\n", drawer);

    printf("%s\n", ok ? "PASS" : "FAIL");
    return ok ? RETURN_OK : RETURN_ERROR;
}
