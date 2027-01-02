/*
    Copyright (C) 1995-2027, The AROS Development Team. All rights reserved.

    Desc: AMDGPU Hidd initialisation code
*/

#ifdef DEBUG
#undef DEBUG
#endif
#define DEBUG 0
#include <aros/debug.h>

#define __OOP_NOATTRBASES__

#include <proto/exec.h>
#include <proto/dos.h>
#include <dos/dostags.h>
#include <proto/oop.h>
#include <exec/types.h>
#include <exec/lists.h>
#include <hidd/gfx.h>
#include <oop/oop.h>
#include <utility/utility.h>
#include <aros/symbolsets.h>

#include "amdgpu_intern.h"

#include LC_LIBDEFS_FILE

static OOP_AttrBase HiddPixFmtAttrBase; // = 0;

static struct OOP_ABDescr abd[] =
{
    { IID_Hidd_PixFmt,  &HiddPixFmtAttrBase },
    { NULL,             NULL                }
};

struct Amdgpu_KMS_Start
{
    struct Amdgpu_KMS   *kms;
    struct Task         *parent;
    LONG                sigbit;
    BOOL                ok;
    volatile BOOL       done;
};

static void Amdgpu_KMS_StartMain(void)
{
    struct Amdgpu_KMS_Start *ks = FindTask(NULL)->tc_UserData;

    ks->ok = Amdgpu_KMS_Init(ks->kms);
    ks->done = TRUE;
    Signal(ks->parent, 1UL << ks->sigbit);
}

/*
 * A library loaded from disk is initialised under Forbid(). Bringing the
 * card up waits for the driver's own tasks, so it is done in a process.
 */
static BOOL Amdgpu_KMS_Start(struct Amdgpu_KMS *kms)
{
    struct Amdgpu_KMS_Start ks;

    ks.kms = kms;
    ks.parent = FindTask(NULL);
    ks.ok = FALSE;
    ks.done = FALSE;
    ks.sigbit = AllocSignal(-1);
    if (ks.sigbit < 0)
        return FALSE;

    if (CreateNewProcTags(
            NP_Name, (IPTR)"amdgpu start",
            NP_Entry, (IPTR)Amdgpu_KMS_StartMain,
            NP_StackSize, 512 * 1024,
            NP_UserData, (IPTR)&ks,
            TAG_DONE))
    {
        while (!ks.done)
            Wait(1UL << ks.sigbit);
    }
    FreeSignal(ks.sigbit);

    return ks.ok;
}

static int Amdgpu_Init(LIBBASETYPEPTR LIBBASE)
{
    struct Amdgpu_staticdata *xsd = &LIBBASE->vsd;

    D(bug("[amdgpu.hidd] %s: code @ 0x%p\n", __func__, Amdgpu_KMS_Init);)

    xsd->AmdgpuCyberGfxBase = OpenLibrary((STRPTR)"cybergraphics.library",0);
    if (xsd->AmdgpuCyberGfxBase == NULL)
        goto failure;

    if (!OOP_ObtainAttrBases(abd))
        goto failure;

    xsd->basebm = OOP_FindClass(CLID_Hidd_BitMap);

    HIDDAmdgpuAMDDInit(xsd);
    Amdgpu_2D_Init(xsd);

    /*
     * The amdgpu driver finds the card, brings it up and owns it from
     * here on; the hidd talks to it as a DRM client.
     */
    if (!Amdgpu_KMS_Start(&xsd->kms))
    {
        /* with its tasks up the driver cannot be unloaded; the class just declines */
        if (xsd->kms.started)
            return TRUE;
        goto failure;
    }

    D(bug("[amdgpu.hidd] %s: Suitable adaptor found\n", __func__);)
    return TRUE;

failure:
    D(bug("[amdgpu.hidd] %s: No suitable adaptors found\n", __func__);)

    if (xsd->AmdgpuCyberGfxBase)
        CloseLibrary(xsd->AmdgpuCyberGfxBase);

    OOP_ReleaseAttrBases(abd);

    return FALSE;
}

static int Amdgpu_Exit(LIBBASETYPEPTR LIBBASE)
{
    Amdgpu_2D_Exit();
    HIDDAmdgpuAMDDExit(&LIBBASE->vsd);
    return TRUE;
}

ADD2INITLIB(Amdgpu_Init, 0)
ADD2EXPUNGELIB(Amdgpu_Exit, 0)

ADD2LIBS((STRPTR)"pci.hidd", 0, static struct Library *, PciHiddBase);
