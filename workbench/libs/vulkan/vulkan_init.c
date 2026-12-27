/*
    Copyright (C) 2026, The AROS Development Team. All rights reserved.

    vulkan.library: library set-up and the drivers.

    A driver is a vulkan.hidd object. There are two ways to one:

    - For drawing, the driver follows from where the application draws.
      The driver of a surface is the one its window's display makes when
      its CreateObject is asked for the hidd.vulkan class; when the display
      has none it is the software driver (lavapipe.hidd). It is found when
      the surface is created, and only it presents to the surface.

    - For computing, without a surface, the application chooses among the
      compute devices: the objects the device drivers have registered with
      the compute subsystem (compute.hidd). Each one that lists the
      hidd.vulkan class is asked, with its CreateObject, for its Vulkan
      driver object, which presents to nothing. With no such device the
      software driver is the one to compute with. These are the drivers
      every instance starts with.

    The VK_DRIVER variable changes the choice:

        VK_DRIVER=software  the software driver only, for surfaces too
        VK_DRIVER=all       the software driver as well, for computing

    A driver object is made when it is first needed and kept until the
    library is expunged.
*/

#include <aros/debug.h>
#include <aros/symbolsets.h>

#include <proto/exec.h>
#include <proto/dos.h>
#include <proto/oop.h>

#include <utility/hooks.h>
#include <hidd/gfx.h>
#include <hidd/compute.h>
#include <hidd/vulkan_hidd.h>

#include <string.h>

#include "vulkan_wsi.h"

#include LC_LIBDEFS_FILE

struct vkl_icd vkl_icds[VKL_MAX_ICDS];
ULONG vkl_icd_count;

static struct SignalSemaphore vkl_icd_lock;
static BOOL vkl_icd_done;
static BOOL vkl_icd_wanthw;             /* VK_DRIVER does not rule the displays' drivers out */
static struct Library *vkl_hiddbase;    /* vulkan.hidd, for its class */
static struct Library *vkl_swbase;      /* lavapipe.hidd */
static struct Library *vkl_computebase; /* compute.hidd, for the compute devices */
static OOP_Class *vkl_vkclass;
static OOP_AttrBase vkl_vkAttrBase, vkl_bmAttrBase;

APTR vkl_alloc(ULONG size)
{
    return AllocVec(size, MEMF_PUBLIC | MEMF_CLEAR);
}

void vkl_free(APTR mem)
{
    FreeVec(mem);
}

/* vulkan.hidd and what is needed of it; vkl_icd_lock held */
static BOOL vkl_hidd_open(void)
{
    if (!vkl_hiddbase)
        vkl_hiddbase = OpenLibrary("vulkan.hidd", 0);
    if (vkl_hiddbase && !vkl_vkclass)
        vkl_vkclass = OOP_FindClass(CLID_Hidd_Vulkan);
    if (!vkl_vkAttrBase)
        vkl_vkAttrBase = OOP_ObtainAttrBase(IID_Hidd_Vulkan);
    if (!vkl_bmAttrBase)
        vkl_bmAttrBase = OOP_ObtainAttrBase(IID_Hidd_BitMap);

    return vkl_vkclass && vkl_vkAttrBase && vkl_bmAttrBase;
}

/* a new entry for a driver object, which is disposed when it cannot be used; vkl_icd_lock held */
static struct vkl_icd *vkl_icd_add(OOP_Object *obj, OOP_Object *display, BOOL software)
{
    struct pHidd_Vulkan_GetInstanceProcAddr msg;
    PFN_vkGetInstanceProcAddr gipa;
    struct vkl_icd *icd;

    msg.mID = OOP_GetMethodID(IID_Hidd_Vulkan, moHidd_Vulkan_GetInstanceProcAddr);
    msg.instance = NULL;
    msg.pName = "vkGetInstanceProcAddr";
    gipa = (PFN_vkGetInstanceProcAddr)OOP_DoMethod(obj, (OOP_Msg)&msg);

    if (!gipa || vkl_icd_count >= VKL_MAX_ICDS)
    {
        D(bug("[Vulkan] driver object %p has no vkGetInstanceProcAddr, or there are too many\n", obj));
        OOP_DisposeObject(obj);
        return NULL;
    }

    /* the entry is complete before it counts: the list is read without the lock */
    icd = &vkl_icds[vkl_icd_count];
    icd->obj = obj;
    icd->display = display;
    icd->gipa = gipa;
    icd->software = software;
    icd->compute = FALSE;
    vkl_icd_count++;
    return icd;
}

/* the driver of a display, made when there is none yet; NULL when the
   display has no Vulkan driver. vkl_icd_lock held */
static struct vkl_icd *vkl_icd_display(OOP_Object *display)
{
    struct TagItem tags[] =
    {
        { vkl_vkAttrBase + aoHidd_Vulkan_InterfaceVersion, VULKAN_INTERFACE_VERSION },
        { TAG_DONE, 0 }
    };
    struct pHidd_Display_CreateObject msg;
    OOP_Object *obj;
    ULONG i;

    for (i = 0; i < vkl_icd_count; i++)
        if (!vkl_icds[i].software && vkl_icds[i].display == display)
            return &vkl_icds[i];

    msg.mID = OOP_GetMethodID(IID_Hidd_Display, moHidd_Display_CreateObject);
    msg.cl = vkl_vkclass;
    msg.attrList = tags;
    obj = (OOP_Object *)OOP_DoMethod(display, (OOP_Msg)&msg);

    return obj ? vkl_icd_add(obj, display, FALSE) : NULL;
}

/* the software driver, made when there is none yet; vkl_icd_lock held */
static struct vkl_icd *vkl_icd_sw(void)
{
    struct TagItem tags[] =
    {
        { vkl_vkAttrBase + aoHidd_Vulkan_InterfaceVersion, VULKAN_INTERFACE_VERSION },
        { TAG_DONE, 0 }
    };
    OOP_Object *obj;
    ULONG i;

    for (i = 0; i < vkl_icd_count; i++)
        if (vkl_icds[i].software)
            return &vkl_icds[i];

    if (!vkl_swbase)
        vkl_swbase = OpenLibrary("lavapipe.hidd", 0);
    if (!vkl_swbase)
        return NULL;

    obj = OOP_NewObject(NULL, "hidd.vulkan.lavapipe", tags);

    return obj ? vkl_icd_add(obj, NULL, TRUE) : NULL;
}

/* the display a bitmap is on, or NULL */
static OOP_Object *vkl_bitmap_display(struct BitMap *bm)
{
    OOP_Object *display = NULL;

    if (bm && IS_HIDD_BM(bm) && HIDD_BM_OBJ(bm))
        OOP_GetAttr(HIDD_BM_OBJ(bm), vkl_bmAttrBase + aoHidd_BitMap_Display, (IPTR *)&display);
    return display;
}

/* the driver of a bitmap: its display's, or the software driver; vkl_icd_lock held */
static struct vkl_icd *vkl_icd_bitmap(struct BitMap *bm)
{
    struct vkl_icd *icd = NULL;

    if (vkl_icd_wanthw)
    {
        OOP_Object *display = vkl_bitmap_display(bm);

        if (display)
            icd = vkl_icd_display(display);
    }
    /* no Vulkan from the display: the software driver, as gallium.library does */
    if (!icd)
        icd = vkl_icd_sw();
    return icd;
}

/* ---- the compute devices ---- */

struct vkl_compute_enum
{
    OOP_Object *devices[VKL_MAX_ICDS];
    ULONG count;
};

/* note the compute devices that make Vulkan objects; nothing is loaded for it */
AROS_UFH3S(BOOL, vkl_compute_hook,
    AROS_UFHA(struct Hook *, hook, A0),
    AROS_UFHA(OOP_Object *, device, A2),
    AROS_UFHA(struct vkl_compute_enum *, data, A1))
{
    AROS_USERFUNC_INIT

    CONST_STRPTR ids[16];
    ULONG n, i;

    n = HIDD_Compute_GetObjectClasses(device, ids, 16);
    if (n > 16)
        n = 16;
    for (i = 0; i < n; i++)
        if (!strcmp(ids[i], CLID_Hidd_Vulkan))
        {
            if (data->count < VKL_MAX_ICDS)
                data->devices[data->count++] = device;
            break;
        }

    return FALSE;

    AROS_USERFUNC_EXIT
}

/* a driver of every compute device that has one; vkl_icd_lock held */
static void vkl_icds_compute(void)
{
    struct TagItem tags[] =
    {
        { vkl_vkAttrBase + aoHidd_Vulkan_InterfaceVersion, VULKAN_INTERFACE_VERSION },
        { TAG_DONE, 0 }
    };
    struct vkl_compute_enum data;
    struct Hook hook;
    OOP_Object *root;
    ULONG i;

    /* no compute.hidd: no device driver has registered anything */
    if (!vkl_computebase)
        vkl_computebase = OpenLibrary("compute.hidd", 0);
    if (!vkl_computebase || !(root = OOP_NewObject(NULL, CLID_HW_Compute, NULL)))
        return;

    data.count = 0;
    hook.h_Entry = (HOOKFUNC)vkl_compute_hook;
    hook.h_SubEntry = NULL;
    hook.h_Data = NULL;
    HW_EnumDrivers(root, &hook, &data);

    /* the devices' drivers are loaded here, not while the list is walked */
    for (i = 0; i < data.count; i++)
    {
        OOP_Object *obj = HIDD_Compute_CreateObject(data.devices[i], vkl_vkclass, tags);
        struct vkl_icd *icd;

        if (obj && (icd = vkl_icd_add(obj, NULL, FALSE)))
            icd->compute = TRUE;
    }
}

/*
 * The drivers an instance starts with, which are the ones offered for
 * computing. FALSE when there is none.
 */
BOOL vkl_icds_init(void)
{
    char mode[16];
    BOOL wantsw = FALSE, any = FALSE;
    ULONG i;

    ObtainSemaphore(&vkl_icd_lock);
    if (!vkl_icd_done)
    {
        vkl_icd_done = TRUE;
        vkl_icd_wanthw = TRUE;

        mode[0] = 0;
        if (GetVar("VK_DRIVER", mode, sizeof(mode), 0) > 0)
        {
            if (!stricmp(mode, "software"))
                vkl_icd_wanthw = FALSE;
            else if (!stricmp(mode, "all"))
                wantsw = TRUE;
        }

        if (vkl_hidd_open())
        {
            struct vkl_icd *icd;

            if (vkl_icd_wanthw)
                vkl_icds_compute();

            /* no device to compute with: the software driver */
            if ((wantsw || vkl_icd_count == 0) && (icd = vkl_icd_sw()))
                icd->compute = TRUE;
        }
    }

    for (i = 0; i < vkl_icd_count; i++)
        if (vkl_icds[i].compute)
            any = TRUE;

    D(bug("[Vulkan] %lu driver(s)\n", (unsigned long)vkl_icd_count));

    ReleaseSemaphore(&vkl_icd_lock);
    return any;
}

/*
 * The driver that presents to a bitmap: the one of the bitmap's display,
 * and the software driver when the display has none.
 */
struct vkl_icd *vkl_icd_for_bitmap(struct BitMap *bm)
{
    struct vkl_icd *icd = NULL;

    vkl_icds_init();

    ObtainSemaphore(&vkl_icd_lock);
    if (vkl_hidd_open())
        icd = vkl_icd_bitmap(bm);
    ReleaseSemaphore(&vkl_icd_lock);
    return icd;
}

struct vkl_icd *vkl_icd_software(void)
{
    struct vkl_icd *icd = NULL;

    ObtainSemaphore(&vkl_icd_lock);
    if (vkl_hidd_open())
        icd = vkl_icd_sw();
    ReleaseSemaphore(&vkl_icd_lock);
    return icd;
}

void vkl_icds_exit(void)
{
    ULONG i;

    for (i = 0; i < vkl_icd_count; i++)
        OOP_DisposeObject(vkl_icds[i].obj);
    vkl_icd_count = 0;
    vkl_icd_done = FALSE;

    if (vkl_bmAttrBase)
        OOP_ReleaseAttrBase(IID_Hidd_BitMap);
    vkl_bmAttrBase = 0;
    if (vkl_vkAttrBase)
        OOP_ReleaseAttrBase(IID_Hidd_Vulkan);
    vkl_vkAttrBase = 0;
    vkl_vkclass = NULL;

    if (vkl_swbase)
        CloseLibrary(vkl_swbase);
    vkl_swbase = NULL;
    if (vkl_computebase)
        CloseLibrary(vkl_computebase);
    vkl_computebase = NULL;
    if (vkl_hiddbase)
        CloseLibrary(vkl_hiddbase);
    vkl_hiddbase = NULL;
}

static int Vulkan_Init(LIBBASETYPEPTR LIBBASE)
{
    InitSemaphore(&vkl_icd_lock);
    InitSemaphore(&vkl_wsi_lock);
    NEWLIST((struct List *)&vkl_wsi_surfaces);
    vkl_flip_init();
    return TRUE;
}

static int Vulkan_Expunge(LIBBASETYPEPTR LIBBASE)
{
    vkl_flip_exit();
    vkl_icds_exit();
    return TRUE;
}

ADD2INITLIB(Vulkan_Init, 0)
ADD2EXPUNGELIB(Vulkan_Expunge, 0)
