/*
    Copyright (C) 2010-2026, The AROS Development Team. All rights reserved.
*/

#include "intelhd_intern.h"

#include <proto/oop.h>
#include <proto/exec.h>
#include <exec/memory.h>
#include <aros/debug.h>
#include <aros/symbolsets.h>

#include <hidd/gallium.h>

#include <libdrm/arosdrm.h>
#include <intel_bufmgr.h>

/* GLOBALS */
APTR IntelHDMemPool;
struct SignalSemaphore globalLock;
struct IntelHDCardData *globalcarddataptr;
#if INTEL_NO_GALLIUM
/* The ring diagnostics reference this counter, normally owned by the gallium
 * class. Provide it for the 2D-only build. */
int iris_aros_frame;
#endif
/* GLOBALS END */

static ULONG IntelHD_Init(LIBBASETYPEPTR LIBBASE)
{
    struct OOP_ABDescr attrbases[] = 
    {
    { IID_Hidd,                 &LIBBASE->sd.hiddAttrBase },
    { IID_Hidd_BitMap,          &LIBBASE->sd.bitMapAttrBase },
    { IID_Hidd_PixFmt,          &LIBBASE->sd.pixFmtAttrBase },
    { IID_Hidd_Sync,            &LIBBASE->sd.syncAttrBase },
    { IID_Hidd_Gfx,             &LIBBASE->sd.gfxAttrBase },
    { IID_Hidd_Gfx_IntelHD,       &LIBBASE->sd.gfxIntelHDAttrBase },
    { IID_Hidd_Display,         &LIBBASE->sd.displayAttrBase },
    { IID_Hidd_DMEnum,          &LIBBASE->sd.dmenumAttrBase },
    { IID_Hidd_PlanarBM,        &LIBBASE->sd.planarAttrBase },
    { IID_Hidd_GC,              &LIBBASE->sd.gcAttrBase },
    { IID_Hidd_Compositor,      &LIBBASE->sd.compositorAttrBase },
    { IID_Hidd_BitMap_IntelHD,    &LIBBASE->sd.bitMapIntelHDAttrBase },
    { IID_Hidd_Gallium,         &LIBBASE->sd.galliumAttrBase },
    { NULL, NULL }
    };

    InitSemaphore(&globalLock);

    if (!OOP_ObtainAttrBases(attrbases))
        return FALSE;

    LIBBASE->sd.basegc = OOP_FindClass(CLID_Hidd_GC);
    LIBBASE->sd.basebm = OOP_FindClass(CLID_Hidd_BitMap);
    LIBBASE->sd.basedisplay = OOP_FindClass(CLID_Hidd_Display);
    LIBBASE->sd.basedmenum = OOP_FindClass(CLID_Hidd_DMEnum);
    LIBBASE->sd.basei2c = OOP_FindClass(CLID_Hidd_I2C);
#if !INTEL_NO_GALLIUM
    LIBBASE->sd.basegallium = OOP_FindClass(CLID_Hidd_Gallium);
#else
    LIBBASE->sd.basegallium = NULL;   /* force gallium.library softpipe fallback */
#endif

    LIBBASE->sd.mid_CopyMemBox16    = OOP_GetMethodID(IID_Hidd_BitMap, moHidd_BitMap_CopyMemBox16);
    LIBBASE->sd.mid_CopyMemBox32    = OOP_GetMethodID(IID_Hidd_BitMap, moHidd_BitMap_CopyMemBox32);
    LIBBASE->sd.mid_PutMem32Image16 = OOP_GetMethodID(IID_Hidd_BitMap, moHidd_BitMap_PutMem32Image16);
    LIBBASE->sd.mid_GetMem32Image16 = OOP_GetMethodID(IID_Hidd_BitMap, moHidd_BitMap_GetMem32Image16);
    LIBBASE->sd.mid_PutMemTemplate16 = OOP_GetMethodID(IID_Hidd_BitMap, moHidd_BitMap_PutMemTemplate16);
    LIBBASE->sd.mid_PutMemTemplate32 = OOP_GetMethodID(IID_Hidd_BitMap, moHidd_BitMap_PutMemTemplate32);
    LIBBASE->sd.mid_PutMemPattern16  = OOP_GetMethodID(IID_Hidd_BitMap, moHidd_BitMap_PutMemPattern16);
    LIBBASE->sd.mid_PutMemPattern32  = OOP_GetMethodID(IID_Hidd_BitMap, moHidd_BitMap_PutMemPattern32);
    LIBBASE->sd.mid_ConvertPixels   = OOP_GetMethodID(IID_Hidd_BitMap, moHidd_BitMap_ConvertPixels);
    LIBBASE->sd.mid_GetPixFmt       = OOP_GetMethodID(IID_Hidd_DMEnum, moHidd_DMEnum_GetPixFmt);

    LIBBASE->sd.mid_BitMapPositionChange =
        OOP_GetMethodID(IID_Hidd_Compositor, moHidd_Compositor_BitMapPositionChange);
    LIBBASE->sd.mid_BitMapRectChanged =
        OOP_GetMethodID(IID_Hidd_Compositor, moHidd_Compositor_BitMapRectChanged);
    LIBBASE->sd.mid_BitMapStackChanged =
        OOP_GetMethodID(IID_Hidd_Compositor, moHidd_Compositor_BitMapStackChanged);

    InitSemaphore(&LIBBASE->sd.multibitmapsemaphore);

    if (!intelhd_timer_init())
        return FALSE;

    IntelHDMemPool = CreatePool(MEMF_PUBLIC | MEMF_CLEAR | MEMF_SEM_PROTECTED, 32 * 1024, 16 * 1024);
    if (!IntelHDMemPool)
    {
        intelhd_timer_exit();
        return FALSE;
    }

    globalcarddataptr = &LIBBASE->sd.carddata;
    return TRUE;
}

static VOID IntelHD_Exit(LIBBASETYPEPTR LIBBASE)
{
    intelhd_timer_exit();

    if (IntelHDMemPool)
    {
        DeletePool(IntelHDMemPool);
        IntelHDMemPool = NULL;
    }
}

APTR HIDDIntelHDAlloc(ULONG size)
{
    return AllocVecPooled(IntelHDMemPool, size);
}

VOID HIDDIntelHDFree(APTR memory)
{
    FreeVecPooled(IntelHDMemPool, memory);
}

IPTR HIDDIntelHDAllocSize(CONST_APTR memory)
{
    (void)memory;
    return 0;
}

int intelhd_init(void)
{
    struct IntelHDCardData *carddata = globalcarddataptr;

    carddata->fd = 0;
    carddata->bufmgr = drm_intel_bufmgr_gem_init(0, 4096 * 4);
    if (!carddata->bufmgr)
        return -1;

    /* Initialize PCI and detect the GPU */
    if (intelhd_drm_pci_init())
    {
        intellog("[IntelHD] PCI/GPU probe failed\n");
        /* No IntelHD GPU found - do not register this driver, otherwise
           it would hijack default_monitor on machines using another
           display adapter (e.g. NVIDIA) */
        return -1;
    }
    intellog("[IntelHD] init: GPU probe + framebuffer setup complete (gen %lu)\n",
        (unsigned long)carddata->Generation);

    /*
     * Optional command-ring selftest. Off by default: the normal driver never
     * touches the RCS ring. Build with -DINTEL_RING_TEST=1 to bring up the
     * execlists RCS ring and run the MI_STORE_DWORD test once at init.
     */
#if defined(INTEL_RING_TEST)
    {
        ULONG ring_result = 0;
        int ring_rc = intelhd_ring_selftest(carddata, &ring_result);
        intellog("[IntelHD] RING SELFTEST rc=%d result=0x%08lx\n", ring_rc, ring_result);
    }
#endif

    /*
     * Set up the batch engine. With the execbuffer path in arosdrm.c now real
     * (relocations resolved + BLT commands executed), the accelerated
     * CopyBox/FillRect/Clear/PutImage/GetImage paths run through the batch
     * buffer instead of permanently falling back to CPU rendering. If the batch
     * buffer cannot be allocated, batch->batch_bo stays NULL and the first
     * submit fails -> force_fallback -> everything uses the CPU path (unchanged,
     * safe behavior).
     *
     * INTEL_NO_BATCH compiles the batch path out entirely, so all bitmap
     * operations use the CPU path.
     */
#if !defined(INTEL_NO_BATCH)
    intellog("[IntelHD] init: batch engine setup...\n");
    HIDDIntelHDBatchInit(carddata);
#endif
    intellog("[IntelHD] init: complete\n");

    /*
     * Real hardware EXECBUFFER2 (opt-in, INTEL_GPU_EXECBUF=1): bring up the
     * RCS+BCS rings and register the GPU-submit hook so 2D BLT batches run on
     * the blitter engine instead of the software interpreter.
     */
#if INTEL_GPU_EXECBUF
    if (intelhd_ring_register_gpu_submit(carddata))
        intellog("[IntelHD] GPU execbuf hook registration failed\n");
#endif

    return 0;
}

ADD2INITLIB(IntelHD_Init, 0);
ADD2EXPUNGELIB(IntelHD_Exit, 0);

/* The generic gallium class (base of the IntelHD gallium class) lives in
 * gallium.hidd; load it so OOP_FindClass(CLID_Hidd_Gallium) succeeds. */
ADD2LIBS((STRPTR)"gallium.hidd", 7, static struct Library *, GalliumHiddBase);
