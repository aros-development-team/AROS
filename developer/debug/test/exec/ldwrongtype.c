/*
    Copyright (C) 2026, The AROS Development Team. All rights reserved.
*/

#include <aros/asmcall.h>
#include <aros/debug.h>
#include <aros/libcall.h>
#include <dos/dos.h>
#include <exec/devices.h>
#include <exec/errors.h>
#include <exec/execbase.h>
#include <exec/io.h>
#include <exec/resident.h>
#include <proto/exec.h>

#define NAME "ldwrongtype"
#define IMAGE "PROGDIR:" NAME

static struct ProbePort
{
    struct MsgPort port;
    APTR *vectors;
    struct IORequest *request;
    struct Library *base;
    BPTR seglist;
} test;

/* Keep a flush from removing the evidence before the list check. */
static BOOL canExpunge;

static AROS_LH3(void, ProbeOpen,
    AROS_LHA(struct IORequest *, io, A1),
    AROS_LHA(IPTR, unit, D0),
    AROS_LHA(ULONG, flags, D1),
    struct Library *, base, 1, Probe)
{
    AROS_LIBFUNC_INIT

    if (io != test.request || unit || flags)
        io->io_Error = IOERR_OPENFAIL;
    else
    {
        base->lib_OpenCnt++;
        io->io_Error = 0;
        io->io_Message.mn_Node.ln_Type = NT_REPLYMSG;
    }

    AROS_LIBFUNC_EXIT
}

static AROS_LH1(BPTR, ProbeClose,
    AROS_LHA(struct IORequest *, io, A1),
    struct Library *, base, 2, Probe)
{
    AROS_LIBFUNC_INIT

    (void)io;
    base->lib_OpenCnt--;
    return BNULL;

    AROS_LIBFUNC_EXIT
}

static AROS_LH1(BPTR, ProbeExpunge,
    AROS_LHA(struct Library *, dummy, D0),
    struct Library *, base, 3, Probe)
{
    AROS_LIBFUNC_INIT

    (void)dummy;
    if (base->lib_OpenCnt || !canExpunge)
        return BNULL;

    Remove(&base->lib_Node);
    FreeMem((char *)base - base->lib_NegSize, base->lib_NegSize + base->lib_PosSize);
    test.base = NULL;
    return test.seglist;

    AROS_LIBFUNC_EXIT
}

static APTR vectors[] =
{
    AROS_SLIB_ENTRY(ProbeOpen, Probe, 1),
    AROS_SLIB_ENTRY(ProbeClose, Probe, 2),
    AROS_SLIB_ENTRY(ProbeExpunge, Probe, 3),
    (APTR)-1
};

static AROS_UFH3(struct Library *, ProbeInit,
    AROS_UFHA(struct Library *, base, D0),
    AROS_UFHA(BPTR, seglist, A0),
    AROS_UFHA(struct ExecBase *, SysBase, A6))
{
    AROS_USERFUNC_INIT

    struct ProbePort *p = (struct ProbePort *)FindPort(NAME);

    if (!p || p->base)
    {
        FreeMem((char *)base - base->lib_NegSize, base->lib_NegSize + base->lib_PosSize);
        return NULL;
    }

    /* The old loader unloads this copy before OpenLibrary returns. Use the
       running program's strings and vectors. Only OpenDevice keeps the segment. */
    base->lib_Node.ln_Name = p->port.mp_Node.ln_Name;
    base->lib_IdString = base->lib_Node.ln_Name;
    MakeFunctions(base, p->vectors, NULL);
    p->seglist = p->request ? seglist : BNULL;
    p->base = base;
    return base;

    AROS_USERFUNC_EXIT
}

static const struct
{
    ULONG size;
    APTR vectors;
    APTR data;
    ULONG_FUNC init;
} initTable = { sizeof(struct Device), vectors, NULL, (ULONG_FUNC)ProbeInit };

static const struct Resident probe __attribute__((used)) =
{
    RTC_MATCHWORD, &probe, (APTR)(&probe + 1), RTF_AUTOINIT, 1, NT_DEVICE, 0,
    NAME, NAME, (APTR)&initTable
};

int main(void)
{
    struct IORequest io = {0};
    struct Library *lib;
    struct Node *node;
    LONG error;
    int result = RETURN_OK;

    test.port.mp_Node.ln_Name = NAME;
    test.port.mp_Flags = PA_IGNORE;
    test.vectors = vectors;
    Forbid();
    if (FindPort(NAME) || FindResident(NAME) ||
        FindName(&SysBase->DeviceList, NAME) || FindName(&SysBase->LibList, NAME))
    {
        Permit();
        return RETURN_FAIL;
    }
    AddPort(&test.port);
    Permit();

    lib = OpenLibrary(IMAGE, 0);
    Forbid();
    node = FindName(&SysBase->DeviceList, NAME);
    if (lib || node)
    {
        bug("ldwrongtype: OpenLibrary opened or installed a device\n");
        result = RETURN_FAIL;
    }
    if (test.base && node == &test.base->lib_Node)
    {
        canExpunge = TRUE;
        RemDevice((struct Device *)test.base);
        canExpunge = FALSE;
    }
    Permit();
    if (lib)
        CloseLibrary(lib);

    /* A missing image or resident must not pass the test. */
    io.io_Message.mn_ReplyPort = &test.port;
    io.io_Message.mn_Length = sizeof(io);
    test.request = &io;
    error = OpenDevice(IMAGE, 0, &io, 0);
    Forbid();
    if (error || !test.base || !test.seglist ||
        io.io_Device != (struct Device *)test.base || test.base->lib_OpenCnt != 1)
    {
        bug("ldwrongtype: OpenDevice did not open the probe\n");
        result = RETURN_FAIL;
    }
    if (!error)
        CloseDevice(&io);
    canExpunge = TRUE;
    if (test.base)
        RemDevice((struct Device *)test.base);
    if (FindName(&SysBase->DeviceList, NAME))
    {
        bug("ldwrongtype: device still present after expunge\n");
        result = RETURN_FAIL;
    }
    Permit();

    RemPort(&test.port);
    return result;
}
