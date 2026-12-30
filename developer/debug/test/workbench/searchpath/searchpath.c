/*
    Copyright (C) 2026, The AROS Development Team. All rights reserved.

    A process without a CLI has no command path. OpenWorkbenchObject() then
    has to look for a default tool without a path in the search path of Workbench,
    which WorkbenchControl() returns. The library gets this path from the
    workbench application when that calls RegisterWorkbench(). If none is
    running, the test registers itself for a moment.

    The test copies itself under a new name into the first directory of that
    path that is writable. A process without a CLI then opens a project whose
    default tool is this name. The copy writes to a file in T: with which
    project it was started. All files are removed again.
*/

#include <aros/asmcall.h>
#include <dos/dos.h>
#include <dos/dosextens.h>
#include <dos/dostags.h>
#include <exec/memory.h>
#include <workbench/startup.h>
#include <workbench/workbench.h>
#include <proto/dos.h>
#include <proto/exec.h>
#include <proto/icon.h>
#include <proto/wb.h>

#include <stdio.h>
#include <string.h>

#define PREFIX "searchpath-"

static char tool[40], tool_path[300], project[60], result[60];

static struct Task *parent;
static ULONG done;
static STRPTR object;
static BOOL has_cli, opened;

/* Runs as a process without a CLI. */
AROS_PROCH(opener, argstr, argsize, SysBase)
{
    AROS_PROCFUNC_INIT

    has_cli = Cli() != NULL;
    opened = OpenWorkbenchObject(object, TAG_DONE);
    Forbid();
    Signal(parent, done);
    return 0;

    AROS_PROCFUNC_EXIT
}

/* The copy: say with which project it was started. */
static int report(const char *name, const char *argument)
{
    char path[60], temporary[70];
    BPTR fh;

    snprintf(path, sizeof(path), "T:%s.result", name);
    snprintf(temporary, sizeof(temporary), "%s.new", path);
    if (!(fh = Open((STRPTR)temporary, MODE_NEWFILE)))
        return RETURN_FAIL;
    FPrintf(fh, "%s", argument);
    Close(fh);
    return Rename((STRPTR)temporary, (STRPTR)path) ? RETURN_OK : RETURN_FAIL;
}

static int copy_program(const char *program)
{
    char path[300] = "PROGDIR:";
    UBYTE *buffer = AllocVec(65536, MEMF_ANY);
    BPTR in, out;
    LONG len = -1;

    AddPart((STRPTR)path, (STRPTR)program, sizeof(path));
    in = Open((STRPTR)path, MODE_OLDFILE);
    out = Open((STRPTR)tool_path, MODE_NEWFILE);
    if (buffer && in && out)
        while ((len = Read(in, buffer, 65536)) > 0)
            if (Write(out, buffer, len) != len)
            {
                len = -1;
                break;
            }
    if (in)
        Close(in);
    if (out)
        Close(out);
    FreeVec(buffer);
    if (len != 0 && out)
        DeleteFile((STRPTR)tool_path);
    return len == 0;
}

/* Without a workbench application the library gets our command path. */
static void register_workbench(void)
{
    struct MsgPort *port = CreateMsgPort();
    struct Message *message;

    if (!port)
        return;
    if (RegisterWorkbench(port))
    {
        UnregisterWorkbench(port);
        while ((message = GetMsg(port)))
            ReplyMsg(message);
        printf("no workbench application is running\n");
    }
    else
        printf("a workbench application is running\n");
    DeleteMsgPort(port);
}

/* Copy the program into the search path of Workbench. */
static int install_tool(const char *program)
{
    BPTR list = BNULL, *entry;
    int count = 0, ok = 0;

    WorkbenchControl(NULL, WBCTRLA_DuplicateSearchPath, (IPTR)&list, TAG_DONE);
    for (entry = BADDR(list); entry && !ok; entry = BADDR(entry[0]))
    {
        count++;
        if (NameFromLock(entry[1], (STRPTR)tool_path, sizeof(tool_path))
            && AddPart((STRPTR)tool_path, (STRPTR)tool, sizeof(tool_path)))
            ok = copy_program(program);
    }
    WorkbenchControl(NULL, WBCTRLA_FreeSearchPath, (IPTR)list, TAG_DONE);

    if (ok)
        printf("tool: %s\n", tool_path);
    else
        printf("FAIL: the search path of Workbench has %d directories, none is writable\n", count);
    return ok;
}

static int make_project(void)
{
    struct DiskObject *icon = GetDefDiskObject(WBPROJECT);
    STRPTR old_tool;
    BPTR fh;
    BOOL ok;

    if (!icon)
        return 0;
    old_tool = icon->do_DefaultTool;
    icon->do_DefaultTool = (STRPTR)tool;
    ok = PutDiskObject((STRPTR)project, icon);
    icon->do_DefaultTool = old_tool;
    FreeDiskObject(icon);
    if ((fh = Open((STRPTR)project, MODE_NEWFILE)))
        Close(fh);
    return ok && fh;
}

/* Open the project from a process without a CLI and compare the report. */
static int check(const char *expected)
{
    char line[100] = "";
    BPTR fh = BNULL;
    int i, ok;

    object = (STRPTR)project;
    opened = FALSE;
    has_cli = TRUE;
    if (!CreateNewProcTags(NP_Entry, (IPTR)opener, NP_Name, (IPTR)"searchpath opener",
                           NP_StackSize, 65536, TAG_DONE))
    {
        printf("FAIL: cannot create a process\n");
        return 0;
    }
    Wait(done);
    if (has_cli)
    {
        printf("FAIL: the process has a CLI\n");
        return 0;
    }
    if (!opened)
    {
        printf("FAIL: the project was not opened\n");
        return 0;
    }

    /* The tool runs asynchronously. Allow 20 seconds. */
    for (i = 0; i < 200 && !fh; i++)
    {
        BPTR lock;

        Delay(5);
        if ((lock = Lock((STRPTR)result, SHARED_LOCK)))
        {
            UnLock(lock);
            fh = Open((STRPTR)result, MODE_OLDFILE);
        }
    }
    if (fh)
    {
        FGets(fh, (STRPTR)line, sizeof(line));
        Close(fh);
        DeleteFile((STRPTR)result);
        /* Let the tool end before it is removed. */
        Delay(50);
    }
    ok = strcmp(line, expected) == 0;
    printf("%s: the tool got \"%s\", expected \"%s\"\n", ok ? "PASS" : "FAIL",
           line, expected);
    return ok;
}

int main(int argc, char **argv)
{
    char name[256] = "", icon[70];
    int ok = 0;
    BYTE bit;

    if (argc == 0)
    {
        struct WBStartup *startup = (struct WBStartup *)argv;

        if (strncmp((char *)startup->sm_ArgList[0].wa_Name, PREFIX, strlen(PREFIX)) != 0)
            return RETURN_FAIL;
        return report((char *)startup->sm_ArgList[0].wa_Name,
                      startup->sm_NumArgs > 1 ? (char *)startup->sm_ArgList[1].wa_Name : "-");
    }

    GetProgramName((STRPTR)name, sizeof(name));

    if ((bit = AllocSignal(-1)) == -1)
        return RETURN_FAIL;
    parent = FindTask(NULL);
    done = 1UL << bit;

    snprintf(tool, sizeof(tool), PREFIX "%lx", (unsigned long)(IPTR)parent);
    snprintf(result, sizeof(result), "T:%s.result", tool);
    snprintf(project, sizeof(project), "T:%s.project", tool);
    snprintf(icon, sizeof(icon), "%s.info", project);

    register_workbench();
    if (install_tool((char *)FilePart((STRPTR)name)))
    {
        if (!make_project())
            printf("FAIL: cannot create %s\n", project);
        else
            ok = check((char *)FilePart((STRPTR)project));
        DeleteFile((STRPTR)icon);
        DeleteFile((STRPTR)project);
        if (!DeleteFile((STRPTR)tool_path))
            printf("cannot remove %s\n", tool_path);
    }
    FreeSignal(bit);

    printf("%s\n", ok ? "PASS" : "FAIL");
    return ok ? RETURN_OK : RETURN_ERROR;
}
