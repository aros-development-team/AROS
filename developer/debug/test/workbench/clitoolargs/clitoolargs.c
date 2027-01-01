/*
    Copyright (C) 2026, The AROS Development Team. All rights reserved.

    OpenWorkbenchObject() starts a tool with the ToolType CLI in a shell and
    passes the names of the files on the command line. Every name has to reach
    the tool unchanged, also if it contains characters that are special in the
    shell: '"', '*', '$' and '`'.

    The test copies itself to a drawer in T:, gives the copy a tool icon and
    opens it once for each file. The copy writes the name that it got, once
    from argv[] and once from ReadArgs(), to a file in the same drawer. All the
    files at once would not fit in the 256 characters that ReadArgs() reads.
*/

#include <dos/dos.h>
#include <dos/dosextens.h>
#include <dos/var.h>
#include <exec/memory.h>
#include <workbench/workbench.h>
#include <proto/dos.h>
#include <proto/exec.h>
#include <proto/icon.h>
#include <proto/wb.h>

#include <stdio.h>
#include <string.h>

/* With this variable set, "$clitoolargs" in a name must still stay as it is. */
#define VARIABLE "clitoolargs"

static const char *const names[] =
{
    "plain", "two words", "semi;colon", "quo\"te", "st*ar", "end*",
    "dollar$" VARIABLE, "tick`Echo x`tick"
};
#define NAMES ((int)(sizeof(names) / sizeof(names[0])))

static char drawer[40], tool[60], result[60];

/* The tool: one name on each line, first those of argv[], then ReadArgs(). */
static int report(int argc, char **argv)
{
    IPTR args[1] = { 0 };
    struct RDArgs *rda;
    BPTR fh = Open("PROGDIR:result.new", MODE_NEWFILE);
    STRPTR *file;
    int i;

    if (!fh)
        return RETURN_FAIL;
    for (i = 1; i < argc; i++)
        FPrintf(fh, "argv %s\n", (IPTR)FilePart((STRPTR)argv[i]));
    if ((rda = ReadArgs("FILES/M", args, NULL)))
    {
        for (file = (STRPTR *)args[0]; file && *file; file++)
            FPrintf(fh, "ReadArgs %s\n", (IPTR)FilePart(*file));
        FreeArgs(rda);
    }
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
    BOOL ok;

    if (!icon)
        return 0;
    old_tooltypes = icon->do_ToolTypes;
    icon->do_ToolTypes = tooltypes;
    ok = PutDiskObject((STRPTR)tool, icon);
    icon->do_ToolTypes = old_tooltypes;
    FreeDiskObject(icon);
    return ok;
}

static int make_file(const char *path)
{
    BPTR fh = Open((STRPTR)path, MODE_NEWFILE);

    if (fh)
        Close(fh);
    return fh != BNULL;
}

/* Compare one line of the result with the name that the tool should get. */
static int check(BPTR fh, const char *source, const char *name)
{
    char line[160], expected[160];

    snprintf(expected, sizeof(expected), "%s %s", source, name);
    if (!FGets(fh, (STRPTR)line, sizeof(line)))
        line[0] = '\0';
    line[strcspn(line, "\n")] = '\0';
    if (strcmp(line, expected))
    {
        printf("FAIL: expected <%s>, got <%s>\n", expected, line);
        return 0;
    }
    printf("PASS: <%s>\n", line);
    return 1;
}

/* Open the tool with one file and check what it reports. */
static int open_with(const char *name, BPTR dir)
{
    struct TagItem tags[] =
    {
        { WBOPENA_ArgLock, (IPTR)dir  },
        { WBOPENA_ArgName, (IPTR)name },
        { TAG_DONE,        0          }
    };
    BPTR lock, fh = BNULL;
    int i, ok;

    if (!OpenWorkbenchObjectA((STRPTR)tool, tags))
    {
        printf("FAIL: OpenWorkbenchObject() did not start the tool\n");
        return 0;
    }
    /* The tool runs asynchronously. Allow 20 seconds. */
    for (i = 0; i < 200 && !fh; i++)
    {
        Delay(5);
        if ((lock = Lock((STRPTR)result, SHARED_LOCK)))
        {
            UnLock(lock);
            fh = Open((STRPTR)result, MODE_OLDFILE);
        }
    }
    if (!fh)
    {
        printf("FAIL: the tool did not report <%s>\n", name);
        return 0;
    }
    ok = check(fh, "argv", name);
    ok = check(fh, "ReadArgs", name) && ok;
    Close(fh);
    DeleteFile((STRPTR)result);
    return ok;
}

int main(int argc, char **argv)
{
    char icon[70], marker[70], path[100];
    int i, ok = 1;
    BPTR lock, dir;

    if ((lock = Lock("PROGDIR:clitool.marker", SHARED_LOCK)))
    {
        UnLock(lock);
        return report(argc, argv);
    }

    snprintf(drawer, sizeof(drawer), "T:clitoolargs-%lx", (unsigned long)(IPTR)FindTask(NULL));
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
    dir = Lock((STRPTR)drawer, SHARED_LOCK);

    for (i = 0; i < NAMES; i++)
    {
        snprintf(path, sizeof(path), "%s/%s", drawer, names[i]);
        ok = ok && make_file(path);
    }
    ok = ok && dir && make_file(marker) && copy_program() && make_icon();
    SetVar(VARIABLE, (STRPTR)"-expanded", -1, GVF_GLOBAL_ONLY);

    if (!ok)
        printf("FAIL: cannot set up %s\n", drawer);
    else
    {
        for (i = 0; i < NAMES; i++)
            ok = open_with(names[i], dir) && ok;
        /* Let the shell of the last tool unload it before the files go away. */
        Delay(50);
    }

    DeleteVar(VARIABLE, GVF_GLOBAL_ONLY);
    for (i = 0; i < NAMES; i++)
    {
        snprintf(path, sizeof(path), "%s/%s", drawer, names[i]);
        DeleteFile((STRPTR)path);
    }
    DeleteFile((STRPTR)result);
    DeleteFile((STRPTR)marker);
    DeleteFile((STRPTR)icon);
    DeleteFile((STRPTR)tool);
    if (dir)
        UnLock(dir);
    if (!DeleteFile((STRPTR)drawer))
        printf("cannot remove %s\n", drawer);

    printf("%s\n", ok ? "PASS" : "FAIL");
    return ok ? RETURN_OK : RETURN_ERROR;
}
