/*
    Copyright (C) 1995-2026, The AROS Development Team. All rights reserved.
*/

#include <aros/debug.h>
#include <exec/memory.h>
#include <resources/efi.h>
#include <proto/arossupport.h>
#include <proto/exec.h>
#include <proto/kernel.h>

#include "efi_intern.h"

static BOOL CheckTable(struct EFI_TableHeader *t, UQUAD sig)
{
    if (t->Signature != sig)
    {
        D(bug("[EFI] Table 0x%p bad signature (has 0x%016llX, wanted 0x%016llX)\n", t, t->Signature, sig));
        return FALSE;
    }

    /* TODO: Check CRC */
    
    return TRUE;
}

#if (__WORDSIZE == 64)
/* System table of 32-bit firmware, which can also start a 64-bit kernel */
struct EFI_SystemTable32
{
    struct EFI_TableHeader Hdr;

    ULONG Vendor;
    ULONG Revision;
    ULONG ConInHandle;
    ULONG ConIn;
    ULONG ConOutHandle;
    ULONG ConOut;
    ULONG StdErrHandle;
    ULONG StdErr;
    ULONG RuntimeServices;
    ULONG BootServices;
    ULONG NumEntries;
    ULONG ConfigTable;
};

struct EFI_Config32
{
    uuid_t VendorGUID;
    ULONG  Table;
};

/*
 * Build a native system table from a 32-bit one. The services and the console
 * are 32-bit code, which can't be called from here, so their pointers stay NULL.
 */
static struct EFI_SystemTable *ConvertTable32(const struct EFI_SystemTable32 *st32)
{
    const struct EFI_Config32 *conf32 = (const struct EFI_Config32 *)(IPTR)st32->ConfigTable;
    ULONG count = conf32 ? st32->NumEntries : 0;
    struct EFI_SystemTable *st;
    struct EFI_Config *conf;
    ULONG i;

    st = AllocMem(sizeof(struct EFI_SystemTable) + count * sizeof(struct EFI_Config), MEMF_PUBLIC | MEMF_CLEAR);
    if (!st)
    {
        return NULL;
    }

    conf = (struct EFI_Config *)(st + 1);
    for (i = 0; i < count; i++)
    {
        conf[i].VendorGUID = conf32[i].VendorGUID;
        conf[i].Table      = (void *)(IPTR)conf32[i].Table;
    }

    st->Hdr            = st32->Hdr;
    st->Hdr.HeaderSize = sizeof(struct EFI_SystemTable);
    st->Hdr.CRC32      = 0;
    st->Vendor         = (CHAR16 *)(IPTR)st32->Vendor;
    st->Revision       = st32->Revision;
    st->NumEntries     = count;
    st->ConfigTable    = count ? conf : NULL;

    return st;
}
#endif

AROS_INTH1(static ResetHandler, struct EFIBase *, EFIBase)
{
    AROS_INTFUNC_INIT

    UBYTE action = EFIBase->reset_handler.is_Node.ln_Type & SD_ACTION_MASK;
    IPTR efiAction;

    switch (action)
    {
    case SD_ACTION_COLDREBOOT:
    case SD_ACTION_REBOOT:      /* either reboot - cold is the preference */
        efiAction = EFI_Reset_Cold;
        break;

    case SD_ACTION_POWEROFF:
        efiAction = EFI_Reset_Shutdown;
        break;

    default:
        /* Unknown action */
        return FALSE;
    }

    /* Use EFI runtime services to perform the action */
    EFIBase->Runtime->ResetSystem(efiAction, 0, 0, NULL);

    /* Shut up the compiler, we should never reach this. */
    return FALSE;

    AROS_INTFUNC_EXIT
}

static int efi_Init(struct EFIBase *EFIBase)
{
    APTR KernelBase;
    struct TagItem *tag;

    D(bug("[EFI] Entered efi_Init() at 0x%p\n", efi_Init));

    KernelBase = OpenResource("kernel.resource");
    if (!KernelBase)
    {
        return FALSE;
    }

    tag = LibFindTagItem(KRN_EFISystemTable, KrnGetBootInfo());
    if (!tag)
    {
        D(bug("[EFI] No EFI system table from the bootstrap!\n"));

        return FALSE;
    }

    EFIBase->System = (struct EFI_SystemTable *)tag->ti_Data;
    D(bug("Found EFI system table at 0x%p\n", EFIBase->System));

    if (!CheckTable(&EFIBase->System->Hdr, EFI_SYSTEM_TABLE_SIGNATURE))
    {
        D(bug("[EFI] System table broken\n"));
        return FALSE;
    }

#if (__WORDSIZE == 64)
    /* The header is the same in both layouts, so the signature is already checked */
    if (LibGetTagData(KRN_EFI32BitFirmware, FALSE, KrnGetBootInfo()))
    {
        D(bug("[EFI] System table comes from 32-bit firmware\n"));

        EFIBase->System = ConvertTable32((const struct EFI_SystemTable32 *)EFIBase->System);
        if (!EFIBase->System)
        {
            return FALSE;
        }
    }
#endif

    if (EFIBase->System->BootServices)
        if (CheckTable(&EFIBase->System->BootServices->Hdr, EFI_BOOT_SERVICES_SIGNATURE))
        {
            EFIBase->Boot = EFIBase->System->BootServices;
            D(bug("[EFI] Valid Boot Services table at 0x%p\n", EFIBase->Boot));
        }

    if (EFIBase->System->RuntimeServices &&
        CheckTable(&EFIBase->System->RuntimeServices->Hdr, EFI_RUNTIME_SERVICES_SIGNATURE))
    {
        EFIBase->Runtime = EFIBase->System->RuntimeServices;
        D(bug("[EFI] Valid Runtime Services table at 0x%p\n", EFIBase->Runtime));

        /* Install EFI reset/power-off mechanism */
        EFIBase->reset_handler.is_Node.ln_Pri = -56;
        EFIBase->reset_handler.is_Node.ln_Name = "EFI reset";
        EFIBase->reset_handler.is_Code = (VOID_FUNC)ResetHandler;
        EFIBase->reset_handler.is_Data = EFIBase;
        AddResetCallback(&EFIBase->reset_handler);
    }

    return TRUE;
}

ADD2INITLIB(efi_Init, 0);
