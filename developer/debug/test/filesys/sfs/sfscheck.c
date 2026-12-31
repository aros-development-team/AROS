/*
    Copyright (C) 2026, The AROS Development Team. All rights reserved.

    Checks that SFSCheck returns 20 and prints the reason when it does not
    check a disk. The devices are made up: this program answers their packets,
    and no case gets as far as reading a disk.

    Usage: sfscheck [path of SFSCheck], default C:SFSCheck

    Do not run it on SFSCheck 1.3 or older, which can crash the system on
    devices without a FileSysStartupMsg.
*/

#include <aros/macros.h>
#include <dos/dos.h>
#include <dos/dosextens.h>
#include <dos/dostags.h>
#include <dos/filehandler.h>
#include <exec/memory.h>
#include <exec/ports.h>
#include <utility/tagitem.h>
#include <proto/dos.h>
#include <proto/exec.h>

#include <stdio.h>
#include <string.h>

#define OUTFILE "T:sfscheck-test.out"
#define DEVICE  "SFSCHECKTEST"

/* see rom/filesys/SFS/FS/packets.h and query.h */
#define ACTION_SFS_QUERY 0xf00001
#define ASQ_VERSION      (TAG_USER + 5001)

static struct MsgPort *handlerport;
static struct Process *mainproc;
static BOOL sfs;            /* let the handler answer as SFS does */
static int failures;

/* The handler of all devices of this test: a filesystem that can do nothing */
static void handler(void)
{
    struct MsgPort *port = &((struct Process *)FindTask(NULL))->pr_MsgPort;
    BOOL running = TRUE;

    handlerport = port;
    Signal(&mainproc->pr_Task, SIGF_SINGLE);

    while (running)
    {
        struct Message *msg;

        WaitPort(port);
        while (running && (msg = GetMsg(port)))
        {
            struct DosPacket *dp = (struct DosPacket *)msg->mn_Node.ln_Name;

            switch (dp->dp_Type)
            {
            case ACTION_IS_FILESYSTEM:
                ReplyPkt(dp, DOSTRUE, 0);
                break;
            case ACTION_SFS_QUERY:
                if (sfs)
                {
                    struct TagItem *tag = (struct TagItem *)dp->dp_Arg1;

                    for (; tag->ti_Tag != TAG_DONE; tag++)
                        if (tag->ti_Tag == ASQ_VERSION)
                            tag->ti_Data = (1 << 16) + 84;
                    ReplyPkt(dp, DOSTRUE, 0);
                }
                else
                    ReplyPkt(dp, DOSFALSE, ERROR_ACTION_NOT_KNOWN);
                break;
            case ACTION_DIE:
                /* do not let the main program unload this code before the end */
                Forbid();
                ReplyPkt(dp, DOSTRUE, 0);
                running = FALSE;
                break;
            default:
                ReplyPkt(dp, DOSFALSE, ERROR_ACTION_NOT_KNOWN);
                break;
            }
        }
    }
}

/* The length comes from the literal; the "" keeps anything else from compiling */
#define MAKEBSTR(literal) makebstr("" literal, sizeof(literal) - 1)

static BSTR makebstr(CONST_STRPTR text, ULONG len)
{
    BSTR str = MKBADDR(AllocVec(AROS_BSTR_MEMSIZE4LEN(len), MEMF_PUBLIC | MEMF_CLEAR));

    if (str)
    {
        CopyMem(text, AROS_BSTR_ADDR(str), len);
        AROS_BSTR_setstrlen(str, len);
    }
    return str;
}

/* Run SFSCheck and expect return code 20 and the text in its output */
static void run(CONST_STRPTR what, CONST_STRPTR command, CONST_STRPTR args, CONST_STRPTR text)
{
    char line[256], output[512];
    LONG rc, len = 0;
    BPTR fh;

    snprintf(line, sizeof(line), "%s >" OUTFILE " %s", command, args);
    rc = SystemTags(line, TAG_DONE);

    if ((fh = Open(OUTFILE, MODE_OLDFILE)))
    {
        len = Read(fh, output, sizeof(output) - 1);
        Close(fh);
        DeleteFile(OUTFILE);
    }
    output[len > 0 ? len : 0] = '\0';

    if (rc == RETURN_FAIL && strstr(output, text))
        printf("PASS: %s\n", what);
    else
    {
        printf("FAIL: %s: return code %ld (want %d), output (want \"%s\"):\n%s\n",
            what, (long)rc, RETURN_FAIL, text, output);
        failures++;
    }
}

/* The same for a device with the given startup value */
static void rundevice(CONST_STRPTR what, CONST_STRPTR command, CONST_STRPTR args,
    BPTR startup, BOOL answerassfs, CONST_STRPTR text)
{
    struct DosList *dl = MakeDosEntry(DEVICE, DLT_DEVICE);
    BOOL removed;

    if (!dl)
    {
        printf("FAIL: %s: no memory\n", what);
        failures++;
        return;
    }
    dl->dol_Task = handlerport;
    dl->dol_misc.dol_handler.dol_Startup = startup;
    sfs = answerassfs;

    if (!AddDosEntry(dl))
    {
        printf("FAIL: %s: cannot add " DEVICE ":, error %ld\n", what, (long)IoErr());
        failures++;
        FreeDosEntry(dl);
        return;
    }

    run(what, command, args, text);

    LockDosList(LDF_DEVICES | LDF_WRITE);
    removed = RemDosEntry(dl);
    UnLockDosList(LDF_DEVICES | LDF_WRITE);
    if (removed)
        FreeDosEntry(dl);
    else
    {
        printf("FAIL: %s: cannot remove " DEVICE ":\n", what);
        failures++;
    }
}

int main(int argc, char **argv)
{
    CONST_STRPTR command = argc > 1 ? argv[1] : "C:SFSCheck";
    struct FileSysStartupMsg *fssm;
    struct DosEnvec *de;
    BSTR string, timer, nosuch;

    fssm   = AllocVec(sizeof(*fssm), MEMF_PUBLIC | MEMF_CLEAR);
    de     = AllocVec(sizeof(*de), MEMF_PUBLIC | MEMF_CLEAR);
    string = MAKEBSTR("a startup string that is longer than a FileSysStartupMsg");
    timer  = MAKEBSTR("timer.device");      /* opens, but is not a disk */
    nosuch = MAKEBSTR("nosuch.device");

    mainproc = (struct Process *)FindTask(NULL);
    SetSignal(0, SIGF_SINGLE);

    if (fssm && de && string && timer && nosuch
        && CreateNewProcTags(NP_Entry, (IPTR)handler, NP_Name, (IPTR)DEVICE, TAG_DONE))
    {
        Wait(SIGF_SINGLE);

        fssm->fssm_Device     = timer;
        fssm->fssm_Environ    = MKBADDR(de);
        de->de_TableSize      = DE_BOOTBLOCKS;
        de->de_SizeBlock      = 128;
        de->de_Surfaces       = 1;
        de->de_SectorPerBlock = 1;
        de->de_BlocksPerTrack = 32;
        de->de_Reserved       = 2;
        de->de_LowCyl         = 1;
        de->de_HighCyl        = 1000;
        de->de_BufMemType     = MEMF_PUBLIC;
        de->de_MaxTransfer    = 0x10000;
        de->de_Mask           = 0x7ffffffe;

        run("no arguments", command, "", "SFSCheck: ");
        run("unknown device", command, "NOSUCH" DEVICE ":", "Unknown device");

        rundevice("no startup", command, DEVICE ":", BNULL, FALSE, "is not a disk");
        rundevice("startup number 2", command, DEVICE ":", (BPTR)2, FALSE, "is not a disk");
        rundevice("startup number 255", command, DEVICE ":", (BPTR)255, FALSE, "is not a disk");
        rundevice("startup string", command, DEVICE ":", string, FALSE, "is not a disk");
        rundevice("another filesystem", command, DEVICE ":", MKBADDR(fssm), FALSE, "is not a disk");

        rundevice("LOCK refused", command, DEVICE ": LOCK", MKBADDR(fssm), TRUE,
            "error while locking the drive");

        de->de_Surfaces = 0;
        rundevice("bad geometry", command, DEVICE ":", MKBADDR(fssm), TRUE,
            "error while opening the drive");
        de->de_Surfaces = 1;

        de->de_HighCyl = 0x100000;          /* 16 GB */
        rundevice("no 64-bit support", command, DEVICE ":", MKBADDR(fssm), TRUE,
            "no 64-bit support");
        de->de_HighCyl = 1000;

        fssm->fssm_Device = nosuch;
        rundevice("missing exec device", command, DEVICE ":", MKBADDR(fssm), TRUE,
            "error while opening the drive");

        DoPkt(handlerport, ACTION_DIE, 0, 0, 0, 0, 0);
    }
    else
    {
        printf("FAIL: cannot set up the test\n");
        failures++;
    }

    FreeVec(BADDR(nosuch));
    FreeVec(BADDR(timer));
    FreeVec(BADDR(string));
    FreeVec(de);
    FreeVec(fssm);

    printf("%s\n", failures ? "SFSCHECK FAIL" : "SFSCHECK PASS");
    return failures ? RETURN_FAIL : RETURN_OK;
}
