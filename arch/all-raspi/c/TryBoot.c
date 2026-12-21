/*
    Copyright (C) 2026, The AROS Development Team. All rights reserved.

    Desc: TryBoot CLI command - one-shot firmware tryboot on Raspberry Pi
*/

/******************************************************************************

    NAME

        TryBoot

    FORMAT

        TryBoot [SET | CLEAR] [REBOOT] [QUIET]

    SYNOPSIS

        SET/S,CLEAR/S,REBOOT/S,QUIET/S

    LOCATION

        C:

    FUNCTION

        Shows or changes the Raspberry Pi firmware's tryboot flag. While
        the flag is set, the next reset boots the tryboot configuration:
        the [tryboot] section of autoboot.txt (with tryboot_a_b=1) or of
        config.txt. The firmware clears the flag when it acts on it, so
        the reset after that boots the normal configuration again. This
        is what Linux does with reboot "0 tryboot".

        Without arguments TryBoot only shows the current state.

    INPUTS

        SET    -- Set the flag.

        CLEAR  -- Clear the flag.

        REBOOT -- Restart the machine once the firmware has confirmed the
                  new state. Sets the flag unless CLEAR is given. The
                  restart can be stopped with Ctrl-C during the second
                  before it. TryBoot then restores the previous flag
                  and checks it with the firmware.

        QUIET  -- Do not show the state. Errors are still reported.

    RESULT

        RETURN_OK    -- The flag has the requested state.
        RETURN_WARN  -- Stopped with Ctrl-C and the old flag restored.
        RETURN_ERROR -- Not a Raspberry Pi, or the firmware does not know
                        the reboot flags, or bad arguments.
        RETURN_FAIL  -- Mailbox communication failed, a flag change or
                        restoration failed, or the restart failed.

    EXAMPLE

        1> TryBoot REBOOT

            Restarts into the tryboot configuration, once.

        1> TryBoot
        TryBoot: the next reset boots the normal configuration

    NOTES

        The flag survives a reset that goes through the firmware, not a
        power cycle. A restart that only restarts AROS (Reboot WARM) does
        not pass the firmware and leaves the flag pending.

        Which partition or files tryboot selects is configured in
        autoboot.txt or config.txt on the boot partition, not here.

    SEE ALSO

        Reboot, Shutdown

******************************************************************************/

#include <aros/kernel.h>
#include <aros/macros.h>

#include <exec/types.h>
#include <exec/memory.h>
#include <dos/dos.h>
#include <dos/dosasl.h>

#include <proto/exec.h>
#include <proto/kernel.h>
#include <proto/mbox.h>
#include <proto/dos.h>

#include <hardware/bcm2708.h>
#include <hardware/videocore.h>

const TEXT version[] = "$VER: TryBoot 1.0 (" ADATE ")";

int __nocommandline;

/* The mbox.resource stubs resolve the base from a symbol of this name. */
APTR MBoxBase;

#define VCMB_OFFSET_BCM2712     0x013880
#define VCTAG_GETREBOOTFLAGS    0x00030064
#define VCTAG_SETREBOOTFLAGS    0x00038064
#define REBOOT_FLAG_TRYBOOT     0x00000001

/* Reserve a complete cache line even after aligning the message. */
#define MSG_ALLOC_SIZE          (MBOX_MSG_ALIGN + (MBOX_MSG_ALIGN - 1))

struct Mailbox
{
    IPTR vcmb;
    ULONG *msg;
};

#define TEMPLATE "SET/S,CLEAR/S,REBOOT/S,QUIET/S"

enum { ARG_SET, ARG_CLEAR, ARG_REBOOT, ARG_QUIET, ARG_COUNT };

/* A SET acknowledgement need not carry the new flags. Always follow it
 * with a GET before reporting success or restarting the machine. */
static BOOL reboot_flags(struct Mailbox *box, ULONG tag, ULONG *flags)
{
    ULONG *mb = box->msg;
    ULONG response;

    mb[0] = AROS_LONG2LE(7 * sizeof(ULONG));
    mb[1] = AROS_LONG2LE(VCTAG_REQ);
    mb[2] = AROS_LONG2LE(tag);
    mb[3] = AROS_LONG2LE(sizeof(ULONG));
    mb[4] = 0;
    mb[5] = AROS_LONG2LE(*flags);
    mb[6] = 0;

    if (MBoxCall((void *)box->vcmb, VCMB_PROPCHAN, mb) != (volatile unsigned int *)mb)
    {
        /* A timeout does not cancel firmware access. Do not reuse or
         * free the buffer without a matching reply (see MBoxCall). */
        box->msg = NULL;
        return FALSE;
    }

    if (AROS_LE2LONG(mb[0]) != 7 * sizeof(ULONG) || AROS_LE2LONG(mb[1]) != VCTAG_RESP
        || AROS_LE2LONG(mb[2]) != tag || AROS_LE2LONG(mb[3]) != sizeof(ULONG)
        || mb[6] != 0)
        return FALSE;

    response = AROS_LE2LONG(mb[4]);
    if (tag == VCTAG_SETREBOOTFLAGS && response == VCTAG_RESP)
        return TRUE;
    if (response != (VCTAG_RESP | sizeof(ULONG)))
        return FALSE;

    *flags = AROS_LE2LONG(mb[5]);
    return TRUE;
}

static BOOL set_flags(struct Mailbox *box, ULONG want)
{
    ULONG value = want;
    ULONG actual = 0;

    return reboot_flags(box, VCTAG_SETREBOOTFLAGS, &value)
        && reboot_flags(box, VCTAG_GETREBOOTFLAGS, &actual)
        && actual == want;
}

static BOOL restore_flags(struct Mailbox *box, ULONG old)
{
    if (box->msg && set_flags(box, old))
        return TRUE;

    PutStr("TryBoot: cannot confirm restoration of the previous reboot flags\n");
    return FALSE;
}

static void show_state(LONG flag)
{
    Printf("TryBoot: the next reset boots the %s configuration\n",
           flag ? (IPTR)"tryboot" : (IPTR)"normal");
}

/* Wait about a second, in steps, for Ctrl-C. */
static BOOL break_pending(void)
{
    int i;

    for (i = 0; i < 10; i++)
    {
        if (CheckSignal(SIGBREAKF_CTRL_C))
            return TRUE;
        Delay(5);
    }
    return CheckSignal(SIGBREAKF_CTRL_C) ? TRUE : FALSE;
}

/* Find the firmware mailbox and an aligned message buffer. Returns the
 * buffer to free, or NULL with the error reported. */
static APTR open_mailbox(struct Mailbox *box, int *rc)
{
    APTR KernelBase = OpenResource("kernel.resource");
    UQUAD periiobase;
    APTR mbbuf;

    /* The generic kernel answers -1 where there is no SoC peripheral base. */
    periiobase = KernelBase ? (IPTR)KrnGetSystemAttr(KATTR_PeripheralBase) : 0;
    if (!periiobase || periiobase == (IPTR)-1
        || !(MBoxBase = OpenResource("mbox.resource")))
    {
        PutStr("TryBoot: no Raspberry Pi firmware mailbox\n");
        SetIoErr(ERROR_NOT_IMPLEMENTED);
        *rc = RETURN_ERROR;
        return NULL;
    }

    /* MBoxWrite truncates the buffer address to 32 bits, and the tag
     * buffer must own its cache lines - see <proto/mbox.h>. */
    mbbuf = AllocMem(MSG_ALLOC_SIZE, MEMF_31BIT | MEMF_CLEAR);
    if (!mbbuf)
    {
        PrintFault(ERROR_NO_FREE_STORE, "TryBoot");
        *rc = RETURN_FAIL;
        return NULL;
    }
    box->msg = (ULONG *)(((IPTR)mbbuf + MBOX_MSG_ALIGN - 1) & ~(IPTR)(MBOX_MSG_ALIGN - 1));
    box->vcmb = (IPTR)periiobase + (periiobase == BCM2712_PERIIOBASE
                                  ? VCMB_OFFSET_BCM2712 : VCMB_OFFSET);

    return mbbuf;
}

/* Restart through the firmware, unless Ctrl-C comes first. The flag is
 * put back to old if the restart does not happen. */
static int restart(struct Mailbox *box, ULONG old)
{
    if (break_pending())
    {
        PrintFault(ERROR_BREAK, "TryBoot");
        return restore_flags(box, old) ? RETURN_WARN : RETURN_FAIL;
    }

    /* Only a cold reboot passes the firmware, which acts on the flag. */
    ShutdownA(SD_ACTION_COLDREBOOT);

    restore_flags(box, old);
    PutStr("TryBoot: this machine cannot be restarted from here\n");
    return RETURN_FAIL;
}

/* Show or change the flag, and restart if asked. */
static int run(IPTR *args, struct Mailbox *box)
{
    BOOL quiet = args[ARG_QUIET] ? TRUE : FALSE;
    ULONG old = 0, want;

    if (!reboot_flags(box, VCTAG_GETREBOOTFLAGS, &old))
    {
        PutStr("TryBoot: cannot read firmware reboot flags\n");
        if (!box->msg)
            return RETURN_FAIL;
        SetIoErr(ERROR_NOT_IMPLEMENTED);
        return RETURN_ERROR;
    }

    if (!args[ARG_SET] && !args[ARG_CLEAR] && !args[ARG_REBOOT])
    {
        if (!quiet)
            show_state(old & REBOOT_FLAG_TRYBOOT);
        return RETURN_OK;
    }

    want = args[ARG_CLEAR] ? old & ~REBOOT_FLAG_TRYBOOT : old | REBOOT_FLAG_TRYBOOT;
    if (!set_flags(box, want))
    {
        PutStr("TryBoot: cannot confirm the new reboot flags\n");
        restore_flags(box, old);
        return RETURN_FAIL;
    }
    if (!quiet)
        show_state(want & REBOOT_FLAG_TRYBOOT);

    if (args[ARG_REBOOT])
        return restart(box, old);

    return RETURN_OK;
}

int main(void)
{
    IPTR args[ARG_COUNT] = { 0 };
    struct RDArgs *rda;
    APTR mbbuf;
    struct Mailbox box = { 0 };
    int rc = RETURN_ERROR;

    if (!(rda = ReadArgs(TEMPLATE, args, NULL)))
    {
        PrintFault(IoErr(), "TryBoot");
        return RETURN_ERROR;
    }

    if (args[ARG_SET] && args[ARG_CLEAR])
    {
        PutStr("TryBoot: SET and CLEAR exclude each other\n");
        SetIoErr(ERROR_TOO_MANY_ARGS);
    }
    else if ((mbbuf = open_mailbox(&box, &rc)) != NULL)
    {
        rc = run(args, &box);
        if (box.msg)
            FreeMem(mbbuf, MSG_ALLOC_SIZE);
    }

    FreeArgs(rda);
    return rc;
}
