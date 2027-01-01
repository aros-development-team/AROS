/*
    Copyright (C) 2026, The AROS Development Team. All rights reserved.

    OpenWorkbenchObject() starts a tool with the ToolType CLI in a shell. The
    tool gets the stack size of its icon, like a tool that is started as a
    Workbench program.

    The test copies itself to a drawer in T:, gives the copy a tool icon and
    opens it. The copy writes what it got to a file in the same drawer.
*/

#include <dos/dos.h>
#include <dos/dosextens.h>
#include <exec/memory.h>
#include <exec/tasks.h>
#include <workbench/workbench.h>
#include <proto/dos.h>
#include <proto/exec.h>
#include <proto/icon.h>
#include <proto/wb.h>

#include <stdio.h>
#include <string.h>

#define STACK 300000

static char drawer[40], tool[60], result[60];

/* The tool: its stack size goes to the file "result" beside the program. */
static int report(void)
{
    struct Task *me = FindTask(NULL);
    BPTR fh = Open("PROGDIR:result.new", MODE_NEWFILE);

    if (!fh)
        return RETURN_FAIL;
    FPrintf(fh, "%ld\n", (SIPTR)((IPTR)me->tc_SPUpper - (IPTR)me->tc_SPLower));
    Close(fh);
    return Rename("PROGDIR:result.new", "PROGDIR:result") ? RETURN_OK : RETURN_FAIL;
}

static int copy_program(void)
{
    char name[256];
    UBYTE *buffer = AllocVec(65536, MEMF_ANY);
    BPTR in = BNULL, out = BNULL;
    LONG len = -1;

    if (buffer && GetProgramName((STRPTR)name, sizeof(name)))
    {
        char path[280];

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
    static STRPTR tooltypes[] = { (STRPTR)"CLI", NULL };
    struct DiskObject *icon = GetDefDiskObject(WBTOOL);
    STRPTR *old_tooltypes;
    LONG old_stack;
    BOOL ok;

    if (!icon)
        return 0;
    old_tooltypes = icon->do_ToolTypes;
    old_stack = icon->do_StackSize;
    icon->do_ToolTypes = tooltypes;
    icon->do_StackSize = STACK;
    ok = PutDiskObject((STRPTR)tool, icon);
    icon->do_ToolTypes = old_tooltypes;
    icon->do_StackSize = old_stack;
    FreeDiskObject(icon);
    return ok;
}

int main(int argc, char **argv)
{
    char icon[70], marker[70], line[60];
    LONG stack = -1, i;
    int ok = 0;
    BPTR lock, fh;

    /* The copy runs without arguments and finds the marker beside it. */
    if ((lock = Lock("PROGDIR:clitool.marker", SHARED_LOCK)))
    {
        UnLock(lock);
        return report();
    }

    snprintf(drawer, sizeof(drawer), "T:clitoolstack-%lx", (unsigned long)(IPTR)FindTask(NULL));
    snprintf(tool, sizeof(tool), "%s/clitool", drawer);
    snprintf(result, sizeof(result), "%s/result", drawer);
    snprintf(icon, sizeof(icon), "%s.info", tool);
    snprintf(marker, sizeof(marker), "%s.marker", tool);

    if (!(lock = CreateDir((STRPTR)drawer)))
    {
        printf("FAIL: cannot create %s\n", drawer);
        return RETURN_FAIL;
    }
    UnLock(lock);
    if ((fh = Open((STRPTR)marker, MODE_NEWFILE)))
        Close(fh);

    if (!fh || !copy_program() || !make_icon())
        printf("FAIL: cannot set up %s\n", drawer);
    else if (!OpenWorkbenchObject((STRPTR)tool, TAG_DONE))
        printf("FAIL: OpenWorkbenchObject() did not start the tool\n");
    else
    {
        /* The tool runs asynchronously. Allow 20 seconds. */
        for (i = 0, fh = BNULL; i < 200 && !fh; i++)
        {
            Delay(5);
            if ((lock = Lock((STRPTR)result, SHARED_LOCK)))
            {
                UnLock(lock);
                fh = Open((STRPTR)result, MODE_OLDFILE);
            }
        }
        if (!fh)
            printf("FAIL: the tool did not report\n");
        else
        {
            if (FGets(fh, (STRPTR)line, sizeof(line)))
                StrToLong((STRPTR)line, &stack);
            Close(fh);
            ok = stack >= STACK;
            printf("%s: stack %ld, expected at least %ld\n",
                   ok ? "PASS" : "FAIL", (long)stack, (long)STACK);
        }
        /* Let the shell of the tool unload it before the files go away. */
        Delay(50);
    }

    DeleteFile((STRPTR)result);
    DeleteFile((STRPTR)marker);
    DeleteFile((STRPTR)icon);
    DeleteFile((STRPTR)tool);
    if (!DeleteFile((STRPTR)drawer))
        printf("cannot remove %s\n", drawer);

    printf("%s\n", ok ? "PASS" : "FAIL");
    return ok ? RETURN_OK : RETURN_ERROR;
}
