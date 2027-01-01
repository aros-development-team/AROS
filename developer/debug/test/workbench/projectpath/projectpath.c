/*
    Copyright (C) 2026, The AROS Development Team. All rights reserved.

    OpenWorkbenchObject() looks for a default tool without a path in the
    directories of the caller's command path. It must not keep a lock on the
    directories it has looked at.

    The test puts two drawers in front of its own command path: "empty", and
    "tools", which holds a copy of this program. It opens a project whose
    default tool does not exist, then one whose default tool is the copy.
    After each, with the path restored, nobody may hold a lock on "empty":
    an exclusive lock on it has to succeed. The copy reports that it was
    started by creating a file beside itself.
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

static char base[40], empty[60], tools[60], tool[80], marker[80], started[80];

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

static int make_project(const char *name, const char *default_tool)
{
    struct DiskObject *icon = GetDefDiskObject(WBPROJECT);
    STRPTR old_tool;
    BOOL ok;

    if (!icon)
        return 0;
    old_tool = icon->do_DefaultTool;
    icon->do_DefaultTool = (STRPTR)default_tool;
    ok = PutDiskObject((STRPTR)name, icon);
    icon->do_DefaultTool = old_tool;
    FreeDiskObject(icon);
    return ok && create_file(name);
}

/* Open the project with both drawers in front of the command path. */
static int open_project(const char *name, BOOL *opened)
{
    struct CommandLineInterface *cli = Cli();
    BPTR *first = AllocVec(2 * sizeof(BPTR), MEMF_CLEAR);
    BPTR *second = AllocVec(2 * sizeof(BPTR), MEMF_CLEAR);
    BPTR old_path = cli->cli_CommandDir;
    int ok = 0;

    if (first && second
        && (first[1] = Lock((STRPTR)empty, SHARED_LOCK))
        && (second[1] = Lock((STRPTR)tools, SHARED_LOCK)))
    {
        first[0] = MKBADDR(second);
        second[0] = old_path;
        cli->cli_CommandDir = MKBADDR(first);
        *opened = OpenWorkbenchObject((STRPTR)name, TAG_DONE);
        cli->cli_CommandDir = old_path;
        ok = 1;
    }
    if (first && first[1])
        UnLock(first[1]);
    if (second && second[1])
        UnLock(second[1]);
    FreeVec(first);
    FreeVec(second);
    return ok;
}

static int check_free(const char *when)
{
    BPTR lock = Lock((STRPTR)empty, EXCLUSIVE_LOCK);

    printf("%s: %s, \"empty\" is %s\n", lock ? "PASS" : "FAIL", when,
           lock ? "free" : "still locked");
    if (lock)
        UnLock(lock);
    return lock != BNULL;
}

int main(int argc, char **argv)
{
    char missing[80], found[80], icon[90];
    BOOL opened = FALSE;
    int ok = 0, i;

    /* The copy in "tools" finds the marker beside it. */
    if (exists("PROGDIR:tool.marker"))
        return create_file("PROGDIR:started") ? RETURN_OK : RETURN_FAIL;

    if (!Cli())
        return RETURN_FAIL;

    snprintf(base, sizeof(base), "T:projectpath-%lx", (unsigned long)(IPTR)FindTask(NULL));
    snprintf(empty, sizeof(empty), "%s/empty", base);
    snprintf(tools, sizeof(tools), "%s/tools", base);
    snprintf(tool, sizeof(tool), "%s/projectpath-tool", tools);
    snprintf(marker, sizeof(marker), "%s/tool.marker", tools);
    snprintf(started, sizeof(started), "%s/started", tools);
    snprintf(missing, sizeof(missing), "%s/missing", base);
    snprintf(found, sizeof(found), "%s/found", base);

    if (!create_drawer(base))
    {
        printf("FAIL: cannot create %s\n", base);
        return RETURN_FAIL;
    }

    if (!create_drawer(empty) || !create_drawer(tools) || !create_file(marker)
        || !copy_program()
        || !make_project(missing, "projectpath-no-such-tool")
        || !make_project(found, "projectpath-tool"))
        printf("FAIL: cannot set up %s\n", base);
    else if (!check_free("before the test"))
        printf("FAIL: the test cannot tell who holds the lock\n");
    else if (!open_project(missing, &opened))
        printf("FAIL: cannot set the command path\n");
    else
    {
        ok = !opened;
        printf("%s: a project without its tool is %s\n", ok ? "PASS" : "FAIL",
               opened ? "reported as opened" : "refused");
        ok &= check_free("tool not found");

        if (!open_project(found, &opened) || !opened)
        {
            printf("FAIL: the tool in the second drawer was not opened\n");
            ok = 0;
        }
        else
        {
            /* The tool runs asynchronously. Allow 20 seconds. */
            for (i = 0; i < 200 && !exists(started); i++)
                Delay(5);
            if (i == 200)
            {
                printf("FAIL: the tool did not start\n");
                ok = 0;
            }
            else
                printf("PASS: the tool in the second drawer was started\n");
            ok &= check_free("tool found");
            /* Let the tool end before its files go away. */
            Delay(50);
        }
    }

    DeleteFile((STRPTR)started);
    DeleteFile((STRPTR)marker);
    DeleteFile((STRPTR)tool);
    DeleteFile((STRPTR)missing);
    snprintf(icon, sizeof(icon), "%s.info", missing);
    DeleteFile((STRPTR)icon);
    DeleteFile((STRPTR)found);
    snprintf(icon, sizeof(icon), "%s.info", found);
    DeleteFile((STRPTR)icon);
    DeleteFile((STRPTR)tools);
    DeleteFile((STRPTR)empty);
    if (!DeleteFile((STRPTR)base))
        printf("cannot remove %s\n", base);

    printf("%s\n", ok ? "PASS" : "FAIL");
    return ok ? RETURN_OK : RETURN_ERROR;
}
