/*
    Copyright 2026, The AROS Development Team. All rights reserved.

    The driver's 3D part as on-demand libraries (include/amdd/amdd.h):
    radeonsi.amdd is opened the first time the display is asked for a
    gallium object, radv.amdd the first time it is asked for a Vulkan one,
    and each is given the base class the caller asked for - the driver
    never opens gallium.hidd or vulkan.hidd itself.

    The libraries have DRM clients of their own (through the entry table,
    drm_entry.c); buffers cross between them and the display's client by
    GEM name.
*/

#include <aros/debug.h>
#include <proto/exec.h>
#include <proto/oop.h>
#include <exec/memory.h>
#include <hidd/gfx.h>
#include <string.h>

#include <xf86drm.h>
#include <amdd/amdd.h>
#include <libdrm/drm_entry.h>

#include "amdgpu_intern.h"

#define RADEONSI_AMDD_NAME  "radeonsi.amdd"
#define RADV_AMDD_NAME      "radv.amdd"

void amdgpu_compat_log(const char *fmt, ...);
int amdgpu_aros_wait_vblank(int card, unsigned int crtc_id);
const char *amdgpu_aros_card_busid(int card);

/* the driver's static data, for the host services the library calls */
static struct Amdgpu_staticdata *amdd_sd;
static struct amdd_host amdd_host;

/* Whether gallium (radeonsi.amdd) can drive the card: the kernel driver
   brought it up. Asked before the library is loaded. */
BOOL HIDDAmdgpuGalliumSupported(struct Amdgpu_staticdata *sd)
{
    return sd->kms.has3d;
}

/* ---- host services ---- */

static struct BitmapData *amdd_bitmap_data(OOP_Object *bm)
{
    struct Amdgpu_staticdata *sd = amdd_sd;

    if (!sd || !bm || OOP_OCLASS(bm) != sd->amdgpuonbmclass)
        return NULL;
    return OOP_INST_DATA(OOP_OCLASS(bm), bm);
}

static BOOL amdd_bitmap_buffer(OOP_Object *bm, ULONG buffer, struct amdd_buffer *out)
{
    struct BitmapData *bmdata = amdd_bitmap_data(bm);
    struct Amdgpu_FB *fb;

    if (!bmdata || buffer != 0 || !bmdata->fb.handle)
        return FALSE;
    fb = &bmdata->fb;
    if (!fb->name)
    {
        struct drm_gem_flink flink = { .handle = fb->handle };

        if (drmIoctl(amdd_sd->kms.fd, DRM_IOCTL_GEM_FLINK, &flink) || !flink.name)
            return FALSE;
        fb->name = flink.name;
    }
    out->name   = fb->name;
    out->id     = fb->id;
    out->pitch  = fb->pitch;
    out->width  = fb->width;
    out->height = fb->height;
    out->stdfmt = vHidd_StdPixFmt_BGR032;
    return TRUE;
}

static void amdd_bitmap_lock(OOP_Object *bm, BOOL lock)
{
    struct BitmapData *bmdata = amdd_bitmap_data(bm);

    if (!bmdata)
        return;
    if (lock)
    {
        ObtainSemaphore(&bmdata->bmsem);
        Amdgpu_2D_Sync();
    }
    else
        ReleaseSemaphore(&bmdata->bmsem);
}

static BOOL amdd_wait_vblank(OOP_Object *bm)
{
    struct BitmapData *bmdata = amdd_bitmap_data(bm);

    if (!bmdata || amdd_sd->kms.curfb != &bmdata->fb)
        return FALSE;
    amdgpu_aros_wait_vblank(amdd_sd->kms.card, amdd_sd->kms.crtc_id);
    return TRUE;
}

static APTR amdd_decode_target(OOP_Object *bm, ULONG buffer)
{
    return amdd_sd ? HIDDAmdgpuVideoBMTarget(amdd_sd, bm, buffer) : NULL;
}

static const char *amdd_display_busid(void)
{
    return amdd_sd ? amdgpu_aros_card_busid(amdd_sd->kms.card) : NULL;
}

static void amdd_host_fill(void)
{
    memset(&amdd_host, 0, sizeof(amdd_host));
    amdd_host.size          = sizeof(amdd_host);
    amdd_host.version       = AMDD_INTERFACE_VERSION;
    amdd_host.drm           = HIDDAmdgpuDrmEntry();
    amdd_host.log           = amdgpu_compat_log;
    amdd_host.bitmap_buffer = amdd_bitmap_buffer;
    amdd_host.bitmap_lock   = amdd_bitmap_lock;
    amdd_host.wait_vblank   = amdd_wait_vblank;
    amdd_host.decode_target = amdd_decode_target;
    amdd_host.display_busid = amdd_display_busid;
}

#define AMDD_HAS(iface, entry) \
    ((iface)->size >= offsetof(struct amdd_interface, entry) + sizeof((iface)->entry) && (iface)->entry)

/* Open an .amdd on first use (sd->amddLock held), once */
static const struct amdd_interface *amdd_open(const char *name, struct Library **lib,
    const struct amdd_interface **iface, BOOL *failed)
{
    if (!*lib && !*failed)
    {
        const struct amdd_interface *fn = NULL;

        *lib = OpenLibrary(name, 1);
        if (*lib)
        {
            fn = AMDD_Interface(*lib);
            if (!fn || fn->version != AMDD_INTERFACE_VERSION
                || fn->size < offsetof(struct amdd_interface, free_class) + sizeof(fn->free_class))
            {
                bug("[Amdgpu] %s: interface does not fit\n", name);
                CloseLibrary(*lib);
                *lib = NULL;
                fn = NULL;
            }
            else if (AMDD_HAS(fn, init) && !fn->init(&amdd_host))
            {
                bug("[Amdgpu] %s: host interface does not fit\n", name);
                CloseLibrary(*lib);
                *lib = NULL;
                fn = NULL;
            }
        }
        else
            bug("[Amdgpu] no %s\n", name);
        *iface = fn;
        *failed = !fn;
    }
    return *iface;
}

/* Drop an .amdd when none of its objects is left (sd->amddLock held) */
static void amdd_close(const char *name, struct Library **lib, const struct amdd_interface **iface)
{
    if (*lib)
    {
        if (!(*iface)->free_class())
            bug("[Amdgpu] %s: objects still exist; library kept open\n", name);
        else
        {
            CloseLibrary(*lib);
            *lib = NULL;
            *iface = NULL;
        }
    }
}

/*
 * A gallium object of the card's gallium driver (radeonsi.amdd), NULL
 * where there is none. Called from the display's CreateObject with no
 * driver lock held: opening the library may load it from disk.
 */
OOP_Object *HIDDAmdgpuAMDDGalliumObject(struct Amdgpu_staticdata *sd, OOP_Class *base,
    OOP_Object *display, struct TagItem *attrs)
{
    OOP_Object *obj = NULL;
    OOP_Class *cl = NULL;

    ObtainSemaphore(&sd->amddLock);
    if (amdd_open(RADEONSI_AMDD_NAME, &sd->radeonsiAmdd, &sd->radeonsiIface, &sd->radeonsiAmddFailed))
    {
        cl = sd->radeonsiIface->init_class(base, &amdd_host);
        if (!cl)
            bug("[Amdgpu] gallium: " RADEONSI_AMDD_NAME " has no class for this interface\n");
    }
    ReleaseSemaphore(&sd->amddLock);

    if (cl)
        obj = sd->radeonsiIface->new_object(display, attrs);
    return obj;
}

/*
 * A Vulkan object of the Vulkan driver (radv.amdd) for one of the driver's
 * cards, NULL where there is none. Called as the gallium one is.
 */
OOP_Object *HIDDAmdgpuAMDDVulkanObject(struct Amdgpu_staticdata *sd, int card, OOP_Class *base,
    OOP_Object *display, struct TagItem *attrs)
{
    OOP_Object *obj = NULL;
    OOP_Class *cl = NULL;

    ObtainSemaphore(&sd->amddLock);
    if (amdd_open(RADV_AMDD_NAME, &sd->radvAmdd, &sd->radvIface, &sd->radvAmddFailed))
    {
        cl = sd->radvIface->init_class(base, &amdd_host);
        if (!cl)
            bug("[Amdgpu] Vulkan: " RADV_AMDD_NAME " has no class for this interface\n");
    }
    ReleaseSemaphore(&sd->amddLock);

    if (cl && AMDD_HAS(sd->radvIface, new_object_on))
        obj = sd->radvIface->new_object_on(amdgpu_aros_card_busid(card), display, attrs);
    else if (cl && card == sd->kms.card)
        obj = sd->radvIface->new_object(display, attrs);
    return obj;
}

/* ---- video decoding ---- */

/* A decode session: the library's vector table and its session data */
struct AmdgpuDecode
{
    const struct HIDD_DecodeInterface   *vec;
    APTR                                data;
    ULONG                               datasize;
};

static const struct amdd_interface *amdd_decoder_iface(struct Amdgpu_staticdata *sd)
{
    const struct amdd_interface *iface;

    if (!sd->kms.has3d)
        return NULL;
    ObtainSemaphore(&sd->amddLock);
    iface = amdd_open(RADEONSI_AMDD_NAME, &sd->radeonsiAmdd, &sd->radeonsiIface, &sd->radeonsiAmddFailed);
    ReleaseSemaphore(&sd->amddLock);
    if (iface && AMDD_HAS(iface, decoder) && AMDD_HAS(iface, decoder_open) && AMDD_HAS(iface, decoder_close)
        && AMDD_HAS(iface, target_alloc) && AMDD_HAS(iface, target_free)
        && AMDD_HAS(iface, target_lock) && AMDD_HAS(iface, target_unlock))
        return iface;
    return NULL;
}

ULONG HIDDAmdgpuDecodeQuery(struct Amdgpu_staticdata *sd, LONG profile, ULONG width, ULONG height,
    struct HIDD_DecodeCaps *caps)
{
    const struct amdd_interface *iface = amdd_decoder_iface(sd);
    struct HIDD_DecodeCaps tmp;

    if (!caps)
        caps = &tmp;
    if (!iface || !iface->decoder(profile, width, height, caps, NULL))
    {
        memset(caps, 0, sizeof(*caps));
        return 0;
    }
    return caps->Flags;
}

BOOL HIDDAmdgpuDecodeOpen(struct Amdgpu_staticdata *sd, APTR obj, LONG profile, ULONG width, ULONG height,
    struct Hook *resolve)
{
    const struct amdd_interface *iface = amdd_decoder_iface(sd);
    struct AmdgpuDecode *dec = obj;
    struct HIDD_DecodeCaps caps;

    if (!iface)
        return FALSE;
    dec->vec = iface->decoder(profile, width, height, &caps, &dec->datasize);
    if (!dec->vec)
        return FALSE;
    dec->data = AllocMem(dec->datasize, MEMF_PUBLIC | MEMF_CLEAR);
    if (dec->data)
    {
        if (iface->decoder_open(dec->data, obj, profile, width, height, resolve))
            return TRUE;
        FreeMem(dec->data, dec->datasize);
        dec->data = NULL;
    }
    dec->vec = NULL;
    return FALSE;
}

VOID HIDDAmdgpuDecodeClose(struct Amdgpu_staticdata *sd, APTR obj)
{
    struct AmdgpuDecode *dec = obj;

    if (dec->data)
    {
        sd->radeonsiIface->decoder_close(dec->data);
        FreeMem(dec->data, dec->datasize);
        dec->data = NULL;
    }
    dec->vec = NULL;
}

APTR HIDDAmdgpuDecodeTargetAlloc(struct Amdgpu_staticdata *sd, ULONG videofmt, ULONG width, ULONG height)
{
    const struct amdd_interface *iface = amdd_decoder_iface(sd);

    return iface ? iface->target_alloc(videofmt, width, height) : NULL;
}

VOID HIDDAmdgpuDecodeTargetFree(struct Amdgpu_staticdata *sd, APTR target)
{
    sd->radeonsiIface->target_free(target);
}

BOOL HIDDAmdgpuDecodeTargetLock(struct Amdgpu_staticdata *sd, APTR target, UBYTE **addr, ULONG *pitch, ULONG *offsets)
{
    return sd->radeonsiIface->target_lock(target, addr, pitch, offsets);
}

VOID HIDDAmdgpuDecodeTargetUnlock(struct Amdgpu_staticdata *sd, APTR target, BOOL written)
{
    sd->radeonsiIface->target_unlock(target, written);
}

#define DEC ((struct AmdgpuDecode *)obj)

static BOOL amdd_dec_begin(APTR obj, OOP_Object *bitmap, ULONG buffer)
{
    return DEC->vec->di_BeginFrame ? DEC->vec->di_BeginFrame(DEC->data, bitmap, buffer) : FALSE;
}

static BOOL amdd_dec_params(APTR obj, ULONG type, APTR data, ULONG size, ULONG count)
{
    return DEC->vec->di_SubmitParams ? DEC->vec->di_SubmitParams(DEC->data, type, data, size, count) : FALSE;
}

static BOOL amdd_dec_bitstream(APTR obj, APTR data, ULONG size)
{
    return DEC->vec->di_SubmitBitstream ? DEC->vec->di_SubmitBitstream(DEC->data, data, size) : FALSE;
}

static BOOL amdd_dec_end(APTR obj)
{
    return DEC->vec->di_EndFrame ? DEC->vec->di_EndFrame(DEC->data) : FALSE;
}

static ULONG amdd_dec_sync(APTR obj, OOP_Object *bitmap, ULONG buffer, ULONG timeoutms)
{
    return DEC->vec->di_Sync ? DEC->vec->di_Sync(DEC->data, bitmap, buffer, timeoutms) : vHidd_DecodeStatus_Error;
}

static ULONG amdd_dec_status(APTR obj, OOP_Object *bitmap, ULONG buffer)
{
    return DEC->vec->di_Status ? DEC->vec->di_Status(DEC->data, bitmap, buffer) : vHidd_DecodeStatus_Error;
}

const struct HIDD_DecodeInterface HIDDAmdgpuDecodeVectors =
{
    sizeof(struct HIDD_DecodeInterface),
    amdd_dec_begin,
    amdd_dec_params,
    amdd_dec_bitstream,
    amdd_dec_end,
    amdd_dec_sync,
    amdd_dec_status
};

const ULONG HIDDAmdgpuDecodeDataSize = sizeof(struct AmdgpuDecode);

/* ---- driver init and exit ---- */

VOID HIDDAmdgpuAMDDInit(struct Amdgpu_staticdata *sd)
{
    InitSemaphore(&sd->amddLock);
    amdd_sd = sd;
    amdd_host_fill();
}

VOID HIDDAmdgpuAMDDExit(struct Amdgpu_staticdata *sd)
{
    ObtainSemaphore(&sd->amddLock);
    amdd_close(RADV_AMDD_NAME, &sd->radvAmdd, &sd->radvIface);
    amdd_close(RADEONSI_AMDD_NAME, &sd->radeonsiAmdd, &sd->radeonsiIface);
    ReleaseSemaphore(&sd->amddLock);
}
