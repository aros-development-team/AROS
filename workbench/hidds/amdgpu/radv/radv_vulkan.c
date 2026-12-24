/*
    Copyright 2026, The AROS Development Team. All rights reserved.

    radv.amdd: the amdgpu driver's Vulkan part - Mesa's RADV - as a
    library the driver opens when its display is first asked for a Vulkan
    object (include/amdd/amdd.h). The class is a subclass of the
    vulkan.hidd base class amdgpu.hidd passes in (taken from the caller's
    CreateObject); this library never opens vulkan.hidd. RADV reaches the
    kernel driver through the DRM entry table in struct amdd_host, never
    by linking it.

    The driver may run several cards, and an object is for one of them:
    the instances made through it list that card only.

    New() fails for a card RADV cannot drive - which is how CreateObject
    learns the card has no Vulkan - since the object is only made once
    RADV's own physical device probe has succeeded. The base class serves
    every Vulkan method through the two proc-address methods overridden
    here, and its images are put on a RastPort by DisplayResource
    (radv_display.c).
*/

#include <aros/debug.h>
#include <aros/libcall.h>
#include <aros/symbolsets.h>
#include <proto/exec.h>
#include <proto/oop.h>
#include <proto/utility.h>
#include <proto/graphics.h>
#include <proto/cybergraphics.h>
#include <oop/oop.h>
#include <hidd/hidd.h>
#include <hidd/vulkan_hidd.h>
#include <amdd/amdd.h>
#include <libdrm/drm_entry.h>

#include "vulkan/vulkan_core.h"
#include "amdd_vulkan.h"

#include <stddef.h>
#include <string.h>

#include LC_LIBDEFS_FILE

OOP_AttrBase HiddVulkanAttrBase;

/* the driver's services and the class */
struct amdd_host amdd_host;
static OOP_Class *radv_class;
static LONG radv_objects;
static struct SignalSemaphore radv_lock;

/* The cards objects were asked for, by bus ID, with RADV's answer for each */
#define RADV_MAX_CARDS  8
static struct
{
    char busid[32];
    LONG probe;             /* 0 not tried, 1 RADV drives the card, -1 not */
} radv_cards[RADV_MAX_CARDS];
static LONG radv_ncards;
static LONG radv_new_card;  /* the card of the object being made (radv_lock held) */

/* An object's card */
struct RADVVulkanData
{
    LONG card;
};

/* The instances alive, each with the card of the object it was made through */
#define RADV_MAX_INSTANCES  64
static struct
{
    VkInstance instance;
    LONG card;
} radv_instances[RADV_MAX_INSTANCES];
static struct SignalSemaphore radv_instance_lock;
/* held around an enumeration: the device list is narrowed to one card for it */
static struct SignalSemaphore radv_enum_lock;

/* RADV's ICD entry point, and the runtime's device-level lookup it
   dispatches vkGetDeviceProcAddr to */
PFN_vkVoidFunction vk_icdGetInstanceProcAddr(VkInstance instance, const char *pName);
PFN_vkVoidFunction vk_common_GetDeviceProcAddr(VkDevice device, const char *pName);

static LONG radv_instance_card(VkInstance instance)
{
    LONG i, card = -1;

    ObtainSemaphoreShared(&radv_instance_lock);
    for (i = 0; i < RADV_MAX_INSTANCES; i++)
        if (radv_instances[i].instance == instance)
        {
            card = radv_instances[i].card;
            break;
        }
    ReleaseSemaphore(&radv_instance_lock);
    return instance ? card : -1;
}

/* vkCreateInstance for a card */
static VkResult radv_create_instance(LONG card, const VkInstanceCreateInfo *pCreateInfo,
    const VkAllocationCallbacks *pAllocator, VkInstance *pInstance)
{
    PFN_vkCreateInstance create = (PFN_vkCreateInstance)vk_icdGetInstanceProcAddr(NULL, "vkCreateInstance");
    VkResult res;
    LONG i;

    if (!create)
        return VK_ERROR_INITIALIZATION_FAILED;
    res = create(pCreateInfo, pAllocator, pInstance);
    if (res != VK_SUCCESS)
        return res;

    ObtainSemaphore(&radv_instance_lock);
    for (i = 0; i < RADV_MAX_INSTANCES; i++)
        if (!radv_instances[i].instance)
        {
            radv_instances[i].instance = *pInstance;
            radv_instances[i].card = card;
            break;
        }
    ReleaseSemaphore(&radv_instance_lock);

    if (i == RADV_MAX_INSTANCES)
    {
        PFN_vkDestroyInstance destroy =
            (PFN_vkDestroyInstance)vk_icdGetInstanceProcAddr(*pInstance, "vkDestroyInstance");

        if (destroy)
            destroy(*pInstance, pAllocator);
        *pInstance = VK_NULL_HANDLE;
        return VK_ERROR_OUT_OF_HOST_MEMORY;
    }
    return VK_SUCCESS;
}

/* One entry point per card: vkCreateInstance has no argument to carry it */
#define RADV_CREATE_INSTANCE(n) \
static VKAPI_ATTR VkResult VKAPI_CALL radv_create_instance_##n(const VkInstanceCreateInfo *pCreateInfo, \
    const VkAllocationCallbacks *pAllocator, VkInstance *pInstance) \
{ \
    return radv_create_instance(n, pCreateInfo, pAllocator, pInstance); \
}
RADV_CREATE_INSTANCE(0) RADV_CREATE_INSTANCE(1) RADV_CREATE_INSTANCE(2) RADV_CREATE_INSTANCE(3)
RADV_CREATE_INSTANCE(4) RADV_CREATE_INSTANCE(5) RADV_CREATE_INSTANCE(6) RADV_CREATE_INSTANCE(7)

static const PFN_vkCreateInstance radv_create_instance_for[RADV_MAX_CARDS] =
{
    radv_create_instance_0, radv_create_instance_1, radv_create_instance_2, radv_create_instance_3,
    radv_create_instance_4, radv_create_instance_5, radv_create_instance_6, radv_create_instance_7
};

static VKAPI_ATTR void VKAPI_CALL radv_aros_DestroyInstance(VkInstance instance, const VkAllocationCallbacks *pAllocator)
{
    PFN_vkDestroyInstance destroy;
    LONG i;

    if (!instance)
        return;
    destroy = (PFN_vkDestroyInstance)vk_icdGetInstanceProcAddr(instance, "vkDestroyInstance");

    ObtainSemaphore(&radv_instance_lock);
    for (i = 0; i < RADV_MAX_INSTANCES; i++)
        if (radv_instances[i].instance == instance)
            radv_instances[i].instance = VK_NULL_HANDLE;
    ReleaseSemaphore(&radv_instance_lock);

    if (destroy)
        destroy(instance, pAllocator);
}

/* The runtime lists the physical devices on the first of these two calls:
   the list is that of the instance's card */
static VKAPI_ATTR VkResult VKAPI_CALL radv_aros_EnumeratePhysicalDevices(VkInstance instance,
    uint32_t *pPhysicalDeviceCount, VkPhysicalDevice *pPhysicalDevices)
{
    PFN_vkEnumeratePhysicalDevices enumerate =
        (PFN_vkEnumeratePhysicalDevices)vk_icdGetInstanceProcAddr(instance, "vkEnumeratePhysicalDevices");
    LONG card = radv_instance_card(instance);
    VkResult res;

    if (!enumerate)
        return VK_ERROR_INITIALIZATION_FAILED;
    ObtainSemaphore(&radv_enum_lock);
    amdd_drm_select(card >= 0 ? radv_cards[card].busid : NULL);
    res = enumerate(instance, pPhysicalDeviceCount, pPhysicalDevices);
    amdd_drm_select(NULL);
    ReleaseSemaphore(&radv_enum_lock);
    return res;
}

static VKAPI_ATTR VkResult VKAPI_CALL radv_aros_EnumeratePhysicalDeviceGroups(VkInstance instance,
    uint32_t *pPhysicalDeviceGroupCount, VkPhysicalDeviceGroupProperties *pPhysicalDeviceGroupProperties)
{
    PFN_vkEnumeratePhysicalDeviceGroups enumerate =
        (PFN_vkEnumeratePhysicalDeviceGroups)vk_icdGetInstanceProcAddr(instance, "vkEnumeratePhysicalDeviceGroups");
    LONG card = radv_instance_card(instance);
    VkResult res;

    if (!enumerate)
        return VK_ERROR_INITIALIZATION_FAILED;
    ObtainSemaphore(&radv_enum_lock);
    amdd_drm_select(card >= 0 ? radv_cards[card].busid : NULL);
    res = enumerate(instance, pPhysicalDeviceGroupCount, pPhysicalDeviceGroupProperties);
    amdd_drm_select(NULL);
    ReleaseSemaphore(&radv_enum_lock);
    return res;
}

/* Create an instance for the card and count its physical devices: RADV
   accepts the card, or there is nothing for an object of it to serve. */
static BOOL radv_probe(LONG card)
{
    VkApplicationInfo appInfo = {
        .sType = VK_STRUCTURE_TYPE_APPLICATION_INFO,
        .pApplicationName = "radv.amdd",
        .apiVersion = VK_API_VERSION_1_3,
    };
    VkInstanceCreateInfo createInfo = {
        .sType = VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO,
        .pApplicationInfo = &appInfo,
    };
    VkInstance instance = VK_NULL_HANDLE;
    uint32_t count = 0;
    VkResult res;

    res = radv_create_instance(card, &createInfo, NULL, &instance);
    if (res != VK_SUCCESS)
    {
        amdd_log("[RADV] vkCreateInstance failed (%d)\n", (int)res);
        return FALSE;
    }

    res = radv_aros_EnumeratePhysicalDevices(instance, &count, NULL);
    if (res != VK_SUCCESS)
        count = 0;
    radv_aros_DestroyInstance(instance, NULL);

    return count > 0;
}

/* vkDestroyDevice, ahead of RADV's: what DisplayResource made on the
   device goes with it */
static void VKAPI_CALL radv_aros_DestroyDevice(VkDevice device, const VkAllocationCallbacks *pAllocator)
{
    PFN_vkDestroyDevice destroy;

    if (!device)
        return;
    radv_aros_device_gone(device);
    destroy = (PFN_vkDestroyDevice)vk_common_GetDeviceProcAddr(device, "vkDestroyDevice");
    if (destroy)
        destroy(device, pAllocator);
}

static PFN_vkVoidFunction VKAPI_CALL radv_aros_GetDeviceProcAddr(VkDevice device, const char *pName)
{
    if (pName && strcmp(pName, "vkDestroyDevice") == 0)
        return (PFN_vkVoidFunction)radv_aros_DestroyDevice;
    if (pName && strcmp(pName, "vkGetDeviceProcAddr") == 0)
        return (PFN_vkVoidFunction)radv_aros_GetDeviceProcAddr;
    return vk_common_GetDeviceProcAddr(device, pName);
}

static PFN_vkVoidFunction VKAPI_CALL radv_aros_GetInstanceProcAddr(VkInstance instance, const char *pName)
{
    if (pName)
    {
        if (strcmp(pName, "vkEnumeratePhysicalDevices") == 0)
            return (PFN_vkVoidFunction)radv_aros_EnumeratePhysicalDevices;
        if (strcmp(pName, "vkEnumeratePhysicalDeviceGroups") == 0)
            return (PFN_vkVoidFunction)radv_aros_EnumeratePhysicalDeviceGroups;
        if (strcmp(pName, "vkDestroyInstance") == 0)
            return (PFN_vkVoidFunction)radv_aros_DestroyInstance;
        if (strcmp(pName, "vkGetInstanceProcAddr") == 0)
            return (PFN_vkVoidFunction)radv_aros_GetInstanceProcAddr;
        if (strcmp(pName, "vkGetDeviceProcAddr") == 0)
            return (PFN_vkVoidFunction)radv_aros_GetDeviceProcAddr;
        if (strcmp(pName, "vkDestroyDevice") == 0)
            return (PFN_vkVoidFunction)radv_aros_DestroyDevice;
    }
    return vk_icdGetInstanceProcAddr(instance, pName);
}

/* The lookup of a card's object: instances made by what it hands out are
   of that card, whichever way vkCreateInstance is asked for */
static PFN_vkVoidFunction radv_instance_proc_for(LONG card, VkInstance instance, const char *pName);

#define RADV_INSTANCE_PROC(n) \
static PFN_vkVoidFunction VKAPI_CALL radv_instance_proc_##n(VkInstance instance, const char *pName) \
{ \
    return radv_instance_proc_for(n, instance, pName); \
}
RADV_INSTANCE_PROC(0) RADV_INSTANCE_PROC(1) RADV_INSTANCE_PROC(2) RADV_INSTANCE_PROC(3)
RADV_INSTANCE_PROC(4) RADV_INSTANCE_PROC(5) RADV_INSTANCE_PROC(6) RADV_INSTANCE_PROC(7)

static const PFN_vkGetInstanceProcAddr radv_instance_proc[RADV_MAX_CARDS] =
{
    radv_instance_proc_0, radv_instance_proc_1, radv_instance_proc_2, radv_instance_proc_3,
    radv_instance_proc_4, radv_instance_proc_5, radv_instance_proc_6, radv_instance_proc_7
};

static PFN_vkVoidFunction radv_instance_proc_for(LONG card, VkInstance instance, const char *pName)
{
    if (!pName)
        return NULL;
    if (strcmp(pName, "vkCreateInstance") == 0)
        return (PFN_vkVoidFunction)radv_create_instance_for[card];
    if (strcmp(pName, "vkGetInstanceProcAddr") == 0)
        return (PFN_vkVoidFunction)radv_instance_proc[card];
    return radv_aros_GetInstanceProcAddr(instance, pName);
}

/* ---- the class ---- */

static OOP_Object *RADVVulkan__Root__New(OOP_Class *cl, OOP_Object *o, struct pRoot_New *msg)
{
    IPTR interfaceVers;
    OOP_Object *obj;
    LONG card = radv_new_card;      /* amdd_new_object_on() holds radv_lock */

    interfaceVers = GetTagData(aHidd_Vulkan_InterfaceVersion, -1, msg->attrList);
    if (interfaceVers != VULKAN_INTERFACE_VERSION)
        return NULL;

    /* the probe's answer holds for the card: ask RADV once */
    if (radv_cards[card].probe == 0)
    {
        radv_cards[card].probe = radv_probe(card) ? 1 : -1;
        amdd_log("[RADV] %s%s%s\n", (radv_cards[card].probe > 0) ?
                 "RADV drives the card" : "RADV cannot drive the card",
                 radv_cards[card].busid[0] ? " at " : "", radv_cards[card].busid);
    }
    if (radv_cards[card].probe < 0)
        return NULL;

    obj = (OOP_Object *)OOP_DoSuperMethod(cl, o, (OOP_Msg)msg);
    if (obj)
    {
        struct RADVVulkanData *data = OOP_INST_DATA(cl, obj);

        data->card = card;
        __sync_fetch_and_add(&radv_objects, 1);
    }
    return obj;
}

static VOID RADVVulkan__Root__Dispose(OOP_Class *cl, OOP_Object *o, OOP_Msg msg)
{
    __sync_fetch_and_sub(&radv_objects, 1);
    OOP_DoSuperMethod(cl, o, msg);
}

/* ---- ICD-style function lookup ---- */

static APTR RADVVulkan__Hidd_Vulkan__GetInstanceProcAddr(OOP_Class *cl, OOP_Object *o,
    struct pHidd_Vulkan_GetInstanceProcAddr *msg)
{
    struct RADVVulkanData *data = OOP_INST_DATA(cl, o);

    if (msg->pName == NULL)
        return NULL;
    return (APTR)radv_instance_proc_for(data->card, (VkInstance)msg->instance, msg->pName);
}

static APTR RADVVulkan__Hidd_Vulkan__GetDeviceProcAddr(OOP_Class *cl, OOP_Object *o,
    struct pHidd_Vulkan_GetDeviceProcAddr *msg)
{
    if (msg->device == NULL || msg->pName == NULL)
        return NULL;
    return (APTR)radv_aros_GetDeviceProcAddr((VkDevice)msg->device, msg->pName);
}

/* ---- display ---- */

static VOID RADVVulkan__Hidd_Vulkan__DisplayResource(OOP_Class *cl, OOP_Object *o,
    struct pHidd_Vulkan_DisplayResource *msg)
{
    radv_aros_display(msg->image, msg->srcx, msg->srcy, msg->rastPort,
                      msg->dstx, msg->dsty, msg->width, msg->height);
}

/* ---- library interface (include/amdd/amdd.h) ---- */

static OOP_Class *amdd_init_class(OOP_Class *base, const struct amdd_host *host)
{
    OOP_Class *cl;

    if (!base || !host || host->version != AMDD_INTERFACE_VERSION || !host->drm)
        return NULL;

    ObtainSemaphore(&radv_lock);
    if (!radv_class)
    {
        struct OOP_MethodDescr root_descr[] =
        {
            {(OOP_MethodFunc)RADVVulkan__Root__New, moRoot_New},
            {(OOP_MethodFunc)RADVVulkan__Root__Dispose, moRoot_Dispose},
            {NULL, 0}
        };
        struct OOP_MethodDescr vulkan_descr[] =
        {
            {(OOP_MethodFunc)RADVVulkan__Hidd_Vulkan__GetInstanceProcAddr, moHidd_Vulkan_GetInstanceProcAddr},
            {(OOP_MethodFunc)RADVVulkan__Hidd_Vulkan__GetDeviceProcAddr, moHidd_Vulkan_GetDeviceProcAddr},
            {(OOP_MethodFunc)RADVVulkan__Hidd_Vulkan__DisplayResource, moHidd_Vulkan_DisplayResource},
            {NULL, 0}
        };
        struct OOP_InterfaceDescr ifdescr[] =
        {
            {root_descr, IID_Root, 2},
            {vulkan_descr, IID_Hidd_Vulkan, 3},
            {NULL, NULL, 0}
        };
        OOP_AttrBase MetaAttrBase = OOP_GetAttrBase(IID_Meta);
        struct TagItem tags[] =
        {
            {aMeta_SuperPtr, (IPTR)base},
            {aMeta_InterfaceDescr, (IPTR)ifdescr},
            {aMeta_InstSize, sizeof(struct RADVVulkanData)},
            {TAG_DONE, 0}
        };

        /* the driver's services: copy what this library knows of */
        memset(&amdd_host, 0, sizeof(amdd_host));
        CopyMem((APTR)host, &amdd_host, (host->size < sizeof(amdd_host)) ? host->size : sizeof(amdd_host));
        amdd_host.size = sizeof(amdd_host);
        amdd_drm = amdd_host.drm;

        if (!HiddVulkanAttrBase)
            HiddVulkanAttrBase = OOP_ObtainAttrBase(IID_Hidd_Vulkan);
        if (HiddVulkanAttrBase)
            radv_class = (OOP_Class *)OOP_NewObject(NULL, CLID_HiddMeta, tags);
    }
    cl = radv_class;
    ReleaseSemaphore(&radv_lock);

    return cl;
}

/* An object for the card of a bus ID; "" is the driver's first card */
static OOP_Object *amdd_new_object_on(const char *busid, OOP_Object *display, struct TagItem *attrList)
{
    OOP_Object *obj = NULL;
    LONG card;

    char first[32];

    (void)display;
    if (!radv_class)
        return NULL;
    /* no card named: the driver's first, by its own name */
    if (!busid || !*busid)
    {
        first[0] = 0;
        if (amdd_drm && amdd_drm->size >= offsetof(struct amdgpu_drm_entry, card_busid) + sizeof(amdd_drm->card_busid)
            && amdd_drm->card_busid)
            amdd_drm->card_busid(0, first, sizeof(first));
        busid = first;
    }

    ObtainSemaphore(&radv_lock);
    for (card = 0; card < radv_ncards; card++)
        if (!strcmp(radv_cards[card].busid, busid))
            break;
    if (card == radv_ncards && card < RADV_MAX_CARDS && strlen(busid) < sizeof(radv_cards[0].busid))
    {
        strcpy(radv_cards[card].busid, busid);
        radv_cards[card].probe = 0;
        radv_ncards++;
    }
    if (card < radv_ncards)
    {
        radv_new_card = card;
        obj = OOP_NewObject(radv_class, NULL, attrList);
    }
    ReleaseSemaphore(&radv_lock);
    return obj;
}

static OOP_Object *amdd_new_object(OOP_Object *display, struct TagItem *attrList)
{
    return amdd_new_object_on("", display, attrList);
}

static BOOL amdd_free_class(void)
{
    BOOL freed = FALSE;

    ObtainSemaphore(&radv_lock);
    if (radv_objects == 0)
    {
        if (radv_class)
            OOP_DisposeObject((OOP_Object *)radv_class);
        radv_class = NULL;
        /* RADV is asked about each card again; the cards keep their
           places, instances that are still alive name them */
        for (LONG card = 0; card < radv_ncards; card++)
            radv_cards[card].probe = 0;
        if (HiddVulkanAttrBase)
            OOP_ReleaseAttrBase(IID_Hidd_Vulkan);
        HiddVulkanAttrBase = 0;
        freed = TRUE;
    }
    ReleaseSemaphore(&radv_lock);

    return freed;
}

static const struct amdd_interface amdd_interface =
{
    sizeof(struct amdd_interface),
    AMDD_INTERFACE_VERSION,
    amdd_init_class,
    amdd_new_object,
    amdd_free_class,
    .new_object_on = amdd_new_object_on
};

AROS_LH0(const struct amdd_interface *, AMDDInterface,
    LIBBASETYPEPTR, LIBBASE, 5, RADV)
{
    AROS_LIBFUNC_INIT

    return &amdd_interface;

    AROS_LIBFUNC_EXIT
}

static int RADV_Init(LIBBASETYPEPTR LIBBASE)
{
    InitSemaphore(&radv_lock);
    InitSemaphore(&radv_instance_lock);
    InitSemaphore(&radv_enum_lock);
    radv_aros_display_init();
    return TRUE;
}

ADD2INITLIB(RADV_Init, 0)
ADD2LIBS((STRPTR)"cybergraphics.library", 0, struct Library *, CyberGfxBase);
