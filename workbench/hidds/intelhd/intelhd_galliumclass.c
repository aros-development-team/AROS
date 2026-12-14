/*
    Copyright (C) 2026, The AROS Development Team. All rights reserved.

    Hidd_Gallium class for the IntelHD driver - bridges the Mesa "iris"
    (Intel Gen8+) Gallium driver into the AROS graphics HIDD.

    CreatePipeScreen builds the iris pipe_screen over the in-process AROS DRM
    (fd 0). DisplayResource copies a rendered resource into the destination
    bitmap using the generic AROS WritePixelArray(), exactly like the working
    softpipe driver, so it works for ANY destination bitmap class.

    Modeled on workbench/hidds/softpipe/softpipe_galliumclass.c.
*/

#include "intelhd_intern.h"

#include <aros/debug.h>

#include <proto/oop.h>
#include <proto/utility.h>
#include <proto/exec.h>
#include <proto/graphics.h>
#include <proto/cybergraphics.h>
#include <cybergraphx/cybergraphics.h>
#include <pthread.h>

#include <hidd/gallium.h>
#include <gallium/gallium.h>

#include <libdrm/arosdrm.h>

/* AROS chunky pixel format for the rendered 32bpp resource (as softpipe). */
#if AROS_BIG_ENDIAN
#define INTELHD_AROS_PIXFMT RECTFMT_RAW
#else
#define INTELHD_AROS_PIXFMT RECTFMT_BGRA32
#endif

/* Mesa's main/macros.h defines ALIGN() as a function; the AROS drm-compat
   layer (pulled in via intelhd_intern.h) defines it as a macro. Drop the
   macro so the Mesa headers below parse. */
#ifdef ALIGN
#undef ALIGN
#endif
#ifdef container_of
#undef container_of
#endif

#include "pipe/p_screen.h"
#include "pipe/p_state.h"
#include "pipe/p_context.h"
#include "pipe/p_format.h"
#include "state_tracker/winsys_handle.h"
#include "iris/iris_screen.h"
#include "iris/iris_resource.h"
#include "iris/iris_bufmgr.h"

#include "iris_drm_public.h"

#include "intel/dev/gen_debug.h"

#undef HiddGalliumAttrBase
#define HiddGalliumAttrBase   (SD(cl)->galliumAttrBase)

/* METHOD */
OOP_Object *METHOD(IntelHDGallium, Root, New)
{
    IPTR interfaceVers;

    bug("[IntelHD:Gallium] %s()\n", __func__);

    /*
     * Mesa's iris driver only supports Gen8 and later (Broadwell, AROS Gen
     * 75+). Sandy/Ivy/Haswell (AROS Gen 50/60/70, Mesa Gen 6/7/7.5) are not
     * supported, and iris_drm_screen_create() returns NULL, which leaves 3D
     * clients with "failed to create gallium pipe screen". Fail object
     * creation instead so gallium.library takes its softpipe fallback (3D
     * works, software-rendered).
     */
    if (SD(cl)->carddata.Generation < 75)
    {
        bug("[IntelHD:Gallium] Gen %lu is not supported by iris - using the "
            "softpipe fallback for 3D\n",
            (unsigned long)SD(cl)->carddata.Generation);
        return NULL;
    }

    interfaceVers = GetTagData(aHidd_Gallium_InterfaceVersion, -1, msg->attrList);
    if (interfaceVers != GALLIUM_INTERFACE_VERSION)
    {
        bug("[IntelHD:Gallium] %s: bad interface version %d (want %d)\n",
            __func__, (int)interfaceVers, GALLIUM_INTERFACE_VERSION);
        return NULL;
    }

    o = (OOP_Object *)OOP_DoSuperMethod(cl, o, (OOP_Msg)msg);
    return o;
}

VOID METHOD(IntelHDGallium, Root, Get)
{
    ULONG idx;

    if (IS_GALLIUM_ATTR(msg->attrID, idx))
    {
        switch (idx)
        {
            /* Overload the property */
            case aoHidd_Gallium_InterfaceVersion:
                *msg->storage = GALLIUM_INTERFACE_VERSION;
                return;
        }
    }

    /* Use parent class for all other properties */
    OOP_DoSuperMethod(cl, o, (OOP_Msg)msg);
}

/* Number of live iris pipe screens in this process.  Each GL context creates
 * its own pipe screen; only the first one resets the shared PPGTT (resetting
 * while another screen is rendering wipes its private mappings). */
static ULONG g_intelhd_pipe_screens;
/* The Iris worker has a pipe_screen but is not a GL client; it must not
 * change the 3D primary/extra-LRC policy. */
static BOOL g_iw_screen_active;
#if INTEL_IRIS_WORKER_SHOW
static void intelhd_iris_worker_stop(void);
#endif

APTR METHOD(IntelHDGallium, Hidd_Gallium, CreatePipeScreen)
{
    struct pipe_screen *screen;

    bug("[IntelHD:Gallium] BUILD %s %s\n", __DATE__, __TIME__);
    bug("[IntelHD:Gallium] %s()\n", __func__);

    LOCK_ENGINE

    /* A GL/3D screen is starting: retire the Iris worker screen/context so
     * the 3D client gets exactly the stable first-screen reset and primary
     * LRC path (the idle worker screen otherwise disturbs its FPS). */
#if INTEL_IRIS_WORKER_SHOW
    if (g_iw_screen_active)
        intelhd_iris_worker_stop();
#endif

    /* First pipe screen in this process: clear stale softpin mappings and
     * set up the dynamic GT frequency.  Do NOT do this for additional
     * contexts/windows: it would wipe the live screen's private PPGTT
     * mappings (and re-program forcewake concurrently). */
    if (g_intelhd_pipe_screens == 0)
    {
        extern void intelhd_ring_reset_ppgtt(struct IntelHDCardData *);

        intelhd_exec_lock();
        intelhd_ring_reset_ppgtt(&SD(cl)->carddata);
        intelhd_exec_unlock();

        intelhd_gt_rps_init(&SD(cl)->carddata);
    }
    screen = iris_drm_screen_create(SD(cl)->carddata.fd, NULL);
    if (screen)
    {
        g_intelhd_pipe_screens++;
        intelhd_ring_set_pipe_screens(g_intelhd_pipe_screens);
    }

    UNLOCK_ENGINE

    if (screen)
    {
        struct iris_screen *is = (struct iris_screen *)screen;
        bug("[IntelHD:Gallium] %s: pipe_screen @ 0x%p bufmgr @ 0x%p (%lu screens)\n",
            __func__, screen, is->bufmgr, (unsigned long)g_intelhd_pipe_screens);
    }
    else
        bug("[IntelHD:Gallium] %s: pipe_screen creation FAILED\n", __func__);

    /* Load-base marker: lets a crash's encoded allocation-site code address be
     * decoded to a function (subtract this symbol's nm offset). */
    bug("[IntelHD:Gallium] HIDDBASE iris_drm_screen_create=%p\n",
        (void *)&iris_drm_screen_create);

    arosdrm_gem_check_all("after CreatePipeScreen");

#if defined(AROS_MG)
    { extern void aros_mg_report(const char *); aros_mg_report("CreatePipeScreen"); }
#endif

    return screen;
}

VOID METHOD(IntelHDGallium, Hidd_Gallium, DestroyPipeScreen)
{
    struct pipe_screen *screen = (struct pipe_screen *)msg->screen;

    LOCK_ENGINE
    if (g_intelhd_pipe_screens > 0)
        g_intelhd_pipe_screens--;
    intelhd_ring_set_pipe_screens(g_intelhd_pipe_screens);
    UNLOCK_ENGINE

    if (screen)
    {
        struct iris_screen *is = (struct iris_screen *)screen;
        bug("[IntelHD:Gallium] %s: pipe_screen @ 0x%p bufmgr @ 0x%p (%lu left)\n",
            __func__, screen, is->bufmgr, (unsigned long)g_intelhd_pipe_screens);
    }

#if INTEL_ASYNC_SUBMIT
    /* Any queued 3D batches on this screen's contexts must complete before the
     * screen/bufmgr (and its BOs/PPGTT) are destroyed. */
    intelhd_ring_wait_3d(&SD(cl)->carddata);
#endif

    /* The layer above never freed the iris screen before (the base method is a
     * no-op); release it here so bufmgr/context resources go away too. */
    if (screen && screen->destroy)
        screen->destroy(screen);
}

#if INTEL_IRIS_GLAMOR
/*
 * Minimal glamor present: the GL resource already lives on the iris screen.
 * Import the destination HIDD window bitmap BO as a pipe_resource on the same
 * screen and blit the GL resource into it on the RCS engine, in the GL task.
 * CPU WritePixelArray remains the fallback.
 */
static struct pipe_screen *g_glamor_screen;
static struct pipe_context *g_glamor_ctx;

static struct pipe_resource *intelhd_glamor_import(struct pipe_screen *screen,
    drm_intel_bo *bo, ULONG w, ULONG h, ULONG pitch)
{
    struct pipe_resource templ;
    struct winsys_handle wh;
    uint32_t name = 0;

    if (!bo || !w || !h || !pitch || drm_intel_bo_flink(bo, &name))
        return NULL;

    memset(&templ, 0, sizeof(templ));
    templ.target = PIPE_TEXTURE_2D;
    templ.format = PIPE_FORMAT_B8G8R8X8_UNORM;
    templ.width0 = w;
    templ.height0 = h;
    templ.depth0 = 1;
    templ.array_size = 1;
    templ.last_level = 0;
    templ.nr_samples = 1;
    templ.usage = PIPE_USAGE_DEFAULT;
    templ.bind = PIPE_BIND_RENDER_TARGET | PIPE_BIND_LINEAR;

    memset(&wh, 0, sizeof(wh));
    wh.type = WINSYS_HANDLE_TYPE_SHARED;
    wh.handle = name;
    wh.stride = pitch;
    wh.offset = 0;
    wh.format = templ.format;
    wh.modifier = 0;

    return screen->resource_from_handle(screen, &templ, &wh, 0);
}

static BOOL intelhd_glamor_present(OOP_Class *cl,
    struct pHidd_Gallium_DisplayResource *msg, struct iris_resource *res)
{
    OOP_Object *bmobj;
    struct HIDDIntelHDBitMapData *bmdata;
    struct pipe_screen *screen;
    struct pipe_resource *dst = NULL;
    struct pipe_box box;
    BOOL ok = FALSE;

    bug("[Glamor] enter bm=%p res=%p src=%lu,%lu dst=%lu,%lu %lux%lu\n",
        msg->bitmap, res, (unsigned long)msg->srcx, (unsigned long)msg->srcy,
        (unsigned long)msg->dstx, (unsigned long)msg->dsty,
        (unsigned long)msg->width, (unsigned long)msg->height);

    if (!res || !msg->bitmap || !msg->width || !msg->height)
        return FALSE;

    bmobj = HIDD_BM_OBJ(msg->bitmap);
    if (!bmobj)
        return FALSE;
    if (_OOP_OBJ(bmobj)->o_Class != SD(cl)->bmclass)
    {
        bug("[Glamor] destination class %p is not IntelHD %p\n",
            _OOP_OBJ(bmobj)->o_Class, SD(cl)->bmclass);
        return FALSE;
    }
    bmdata = OOP_INST_DATA(SD(cl)->bmclass, bmobj);
    if (!bmdata || !bmdata->bo || bmdata->bytesperpixel != 4)
        return FALSE;
    bug("[Glamor] bmdata pitch=%lu %lux%lu bo=%p\n",
        (unsigned long)bmdata->pitch,
        (unsigned long)bmdata->drawable.width,
        (unsigned long)bmdata->drawable.height, bmdata->bo);

    screen = res->base.screen;
    if (g_glamor_screen != screen)
    {
        if (g_glamor_ctx)
        {
            g_glamor_ctx->destroy(g_glamor_ctx);
            g_glamor_ctx = NULL;
        }
        g_glamor_screen = screen;
        bug("[Glamor] create ctx screen=%p\n", screen);
        g_glamor_ctx = screen->context_create(screen, NULL, 0);
        if (!g_glamor_ctx)
        {
            g_glamor_screen = NULL;
            return FALSE;
        }
        bug("[IntelHD:Gallium] glamor ctx screen=%p ctx=%p\n",
            screen, g_glamor_ctx);
    }

    bug("[Glamor] import dst bo=%p\n", bmdata->bo);
    dst = intelhd_glamor_import(screen, bmdata->bo,
        bmdata->drawable.width, bmdata->drawable.height, bmdata->pitch);
    bug("[Glamor] dst res=%p\n", dst);
    if (!dst)
        return FALSE;

    memset(&box, 0, sizeof(box));
    box.x = msg->srcx;
    box.y = msg->srcy;
    box.width = msg->width;
    box.height = msg->height;
    box.depth = 1;

    bug("[Glamor] copy src=%p dst=%p %lux%lu\n", res, dst,
        (unsigned long)box.width, (unsigned long)box.height);
    g_glamor_ctx->resource_copy_region(g_glamor_ctx, dst, 0,
        msg->dstx, msg->dsty, 0, (struct pipe_resource *)res, 0, &box);
    bug("[Glamor] copy queued; flush\n");
    g_glamor_ctx->flush(g_glamor_ctx, NULL, 0);
    bug("[Glamor] flush done\n");
#if INTEL_ASYNC_SUBMIT
    intelhd_ring_wait_3d(&SD(cl)->carddata);
#endif
    ok = TRUE;

    pipe_resource_reference(&dst, NULL);
    return ok;
}
#endif /* INTEL_IRIS_GLAMOR */

VOID METHOD(IntelHDGallium, Hidd_Gallium, DisplayResource)
{
    struct iris_resource *res = (struct iris_resource *)msg->resource;
    struct iris_bo *bo;
    APTR map;

    if (!res)
        return;

    bo = res->bo;
    if (!bo)
        return;

#if INTEL_IRIS_GLAMOR
    if (intelhd_glamor_present(cl, msg, res))
    {
        intelhd_gt_rps_idle(&SD(cl)->carddata);
        return;
    }
#endif

#if INTEL_ASYNC_SUBMIT
    /* The 3D submit returned before the GPU finished; make sure the render
     * target this resource lives in is complete before the CPU readback. */
    intelhd_ring_wait_3d(&SD(cl)->carddata);
#endif

#if INTELHD_DIAG
    /* 3D present diagnostics keyed by resource (one per GL window).  Both
     * windows usually share the screen bitmap, so keying by bitmap alone hid
     * which window stopped presenting. */
    {
        static struct { void *res; unsigned long count; unsigned long last_dst; } _seen[8];
        static int _seen_n;
        int i, idx = -1;
        for (i = 0; i < _seen_n; i++)
            if (_seen[i].res == res) { idx = i; break; }
        if (idx < 0 && _seen_n < 8)
        {
            idx = _seen_n++;
            _seen[idx].res = res;
            _seen[idx].count = 0;
            bug("[IntelHD:Gallium] present first res=0x%p bo=0x%p bm=0x%p "
                "src=%lu,%lu dst=%lu,%lu %lux%lu pitch=%lu off=%u screens=%lu\n",
                res, bo, msg->bitmap,
                (unsigned long)msg->srcx, (unsigned long)msg->srcy,
                (unsigned long)msg->dstx, (unsigned long)msg->dsty,
                (unsigned long)msg->width, (unsigned long)msg->height,
                (unsigned long)res->surf.row_pitch_B,
                (unsigned)res->offset,
                (unsigned long)g_intelhd_pipe_screens);
        }
        if (idx >= 0)
        {
            unsigned long c = _seen[idx].count++;
            unsigned long dst = ((unsigned long)msg->dsty << 16) |
                                ((unsigned long)msg->dstx & 0xffff);
            if (c < 8 || (c & 2047) == 0 || dst != _seen[idx].last_dst)
            {
                bug("[IntelHD:Gallium] present res=0x%p #%lu dst=%lu,%lu "
                    "%lux%lu bm=0x%p\n",
                    res, c, (unsigned long)msg->dstx, (unsigned long)msg->dsty,
                    (unsigned long)msg->width, (unsigned long)msg->height,
                    msg->bitmap);
            }
            _seen[idx].last_dst = dst;
        }
    }

#endif

    if (res->surf.tiling != ISL_TILING_LINEAR)
        bug("[IntelHD:Gallium] %s: WARNING non-linear surface tiling=%d\n",
            __func__, res->surf.tiling);

    map = iris_bo_map(NULL, bo, MAP_READ);
    if (!map)
        return;

    /* GPU->CPU coherency: invalidate the CPU cache lines for the rectangle
       we are about to read back, so WritePixelArray sees what the GPU wrote.
       Only the visible region is touched (not the whole BO). */
    {
        char *first = (char *)map + res->offset +
                      (unsigned long)msg->srcy * res->surf.row_pitch_B +
                      (unsigned long)msg->srcx * 4;
        unsigned long pitch = res->surf.row_pitch_B;
        unsigned long bytes = (unsigned long)msg->width * 4;

        if (bytes && msg->height && pitch == bytes)
        {
            /* Linear/tightly-packed surface: one contiguous flush pass. */
            unsigned long total = bytes * (unsigned long)msg->height;
            unsigned long off;
            for (off = 0; off < total; off += 64)
                arosdrm_clflush_stream(first + off);
            __asm__ __volatile__("sfence" ::: "memory");
        }
        else
        {
            unsigned long row;
            for (row = 0; row < (unsigned long)msg->height; row++) {
                char *p = first + row * pitch;
                unsigned long off;
                for (off = 0; off < bytes; off += 64)
                    arosdrm_clflush_stream(p + off);
                __asm__ __volatile__("sfence" ::: "memory");
            }
        }
        __asm__ __volatile__("mfence" ::: "memory");
    }

    /*
     * Present via the generic AROS WritePixelArray() into a temporary RastPort
     * on the destination bitmap - exactly as softpipe does. This works for ANY
     * destination bitmap class. (Requiring IS_INTEL_BM_CLASS here made every
     * present a no-op whenever the window bitmap was not the driver's own
     * hidd.bitmap.intelhd class - e.g. with the compositor active - which left
     * every gallium window empty.)
     */
    {
        /* A stack RastPort (CreateRastPort is just AllocMem + InitRastPort)
         * avoids two allocations on every presented frame. */
        struct RastPort rp;

        InitRastPort(&rp);
        rp.BitMap = msg->bitmap;

        WritePixelArray(
            (APTR)((IPTR)map + res->offset),
            msg->srcx,
            msg->srcy,
            res->surf.row_pitch_B,
            &rp,
            msg->dstx,
            msg->dsty,
            msg->width,
            msg->height,
            INTELHD_AROS_PIXFMT);
    }

    /* Frame presented; the GPU is idle during the CPU readback/copy and the
     * next frame's CPU draw building, so drop the frequency request.  The
     * next batch submit boosts it back to RP0. */
    intelhd_gt_rps_idle(&SD(cl)->carddata);
}

#if INTEL_IRIS_2D_SHOW
/*
 * Experimental Iris/RCS Show copy: import the HIDD window bitmap BO and the
 * GEM-backed scanout as pipe_resources on a hidden iris context, then
 * resource_copy_region() the same-size rectangle on the RCS engine.
 */
static struct pipe_screen *g_iris_show_screen;
static struct pipe_context *g_iris_show_ctx;
static ULONG g_iris_show_dbg;

#define IRIS2D_BUG(...) do { if (g_iris_show_dbg <= 16) bug(__VA_ARGS__); } while (0)

static BOOL intelhd_iris_show_ensure(struct IntelHDCardData *carddata)
{
    if (g_iris_show_ctx)
        return TRUE;
    if (!carddata || carddata->Generation < 75)
        return FALSE;

    IRIS2D_BUG("[Iris2D] ensure enter screens=%lu\n",
        (unsigned long)g_intelhd_pipe_screens);
    if (g_intelhd_pipe_screens == 0 && !INTEL_IRIS_2D_NO_RESET)
    {
        extern void intelhd_ring_reset_ppgtt(struct IntelHDCardData *);

        IRIS2D_BUG("[Iris2D] ensure reset ppgtt\n");
        intelhd_exec_lock();
        intelhd_ring_reset_ppgtt(carddata);
        intelhd_exec_unlock();
        intelhd_gt_rps_init(carddata);
        IRIS2D_BUG("[Iris2D] ensure reset done\n");
    }

#if INTEL_IRIS_2D_OPEN_MESA
    {
        static struct Library *g_iris_mesa_lib;
        if (!g_iris_mesa_lib)
        {
            g_iris_mesa_lib = OpenLibrary((STRPTR)"mesa3dgl.library", 0);
            IRIS2D_BUG("[Iris2D] mesa3dgl.library=%p\n", g_iris_mesa_lib);
        }
    }
#endif
    IRIS2D_BUG("[Iris2D] ensure screen create\n");
    g_iris_show_screen = iris_drm_screen_create(carddata->fd, NULL);
    if (!g_iris_show_screen)
        return FALSE;
    IRIS2D_BUG("[Iris2D] ensure screen=%p\n", g_iris_show_screen);

    g_intelhd_pipe_screens++;
    intelhd_ring_set_pipe_screens(g_intelhd_pipe_screens);
    IRIS2D_BUG("[Iris2D] ensure context create\n");
    g_iris_show_ctx = g_iris_show_screen->context_create(g_iris_show_screen,
        NULL, 0);
    if (!g_iris_show_ctx)
    {
        g_intelhd_pipe_screens--;
        intelhd_ring_set_pipe_screens(g_intelhd_pipe_screens);
        g_iris_show_screen->destroy(g_iris_show_screen);
        g_iris_show_screen = NULL;
        return FALSE;
    }
    bug("[IntelHD:Gallium] Iris 2D Show screen=%p ctx=%p\n",
        g_iris_show_screen, g_iris_show_ctx);
    return TRUE;
}

static struct pipe_resource *intelhd_iris_import_bo(struct pipe_screen *screen,
    drm_intel_bo *bo, ULONG w, ULONG h, ULONG pitch, unsigned bind)
{
    struct pipe_resource templ;
    struct winsys_handle wh;
    uint32_t name = 0;

    if (!bo || !w || !h || !pitch || drm_intel_bo_flink(bo, &name))
        return NULL;

    IRIS2D_BUG("[Iris2D] import bo=%p name=%u %lux%lu pitch=%lu bind=0x%x\n",
        bo, (unsigned)name, (unsigned long)w, (unsigned long)h,
        (unsigned long)pitch, bind);

    memset(&templ, 0, sizeof(templ));
    templ.target = PIPE_TEXTURE_2D;
    templ.format = PIPE_FORMAT_B8G8R8X8_UNORM;
    templ.width0 = w;
    templ.height0 = h;
    templ.depth0 = 1;
    templ.array_size = 1;
    templ.last_level = 0;
    templ.nr_samples = 1;
    templ.usage = PIPE_USAGE_DEFAULT;
    templ.bind = bind;

    memset(&wh, 0, sizeof(wh));
    wh.type = WINSYS_HANDLE_TYPE_SHARED;
    wh.handle = name;
    wh.stride = pitch;
    wh.offset = 0;
    wh.format = templ.format;
    wh.modifier = 0;      /* linear */

    {
        struct pipe_resource *res =
            screen->resource_from_handle(screen, &templ, &wh, 0);
        IRIS2D_BUG("[Iris2D] import bo=%p -> res=%p\n", bo, res);
        return res;
    }
}

BOOL intelhd_iris_show_copy(struct IntelHDCardData *carddata,
    struct HIDDIntelHDBitMapData *bmdata, ULONG dstx, ULONG dsty)
{
    struct pipe_resource *src = NULL, *dst = NULL;
    struct pipe_box box;
    ULONG dw, dh, w, h, pitch;
    BOOL ok = FALSE;

    if (!carddata || !bmdata || !carddata->scanout_bo ||
        bmdata->bytesperpixel != 4 || !bmdata->bo ||
        (INTELHD_NOWRITE & INTELHD_NW_SHOWCOPY))
        return FALSE;

    if (g_iris_show_dbg < 16)
        g_iris_show_dbg++;
    IRIS2D_BUG("[Iris2D] show_copy enter bm=%p bo=%p %lux%lu pitch=%lu "
        "dst=%lu,%lu caller_fb=%p\n", bmdata, bmdata->bo,
        (unsigned long)bmdata->drawable.width,
        (unsigned long)bmdata->drawable.height,
        (unsigned long)bmdata->pitch,
        (unsigned long)dstx, (unsigned long)dsty, carddata->gtt_fb);

    if (!intelhd_iris_show_ensure(carddata))
        return FALSE;

    w = bmdata->drawable.width;
    h = bmdata->drawable.height;
    pitch = bmdata->pitch;
    if (!w || !h || !pitch || !carddata->gtt_fb_pitch)
        return FALSE;

    dw = carddata->gtt_fb_pitch / 4;
    dh = carddata->mode_height ? carddata->mode_height :
         ((16UL * 1024 * 1024) / carddata->gtt_fb_pitch);
    if (dstx + w > dw || dsty + h > dh)
        return FALSE;

    IRIS2D_BUG("[Iris2D] import source\n");
    src = intelhd_iris_import_bo(g_iris_show_screen, bmdata->bo,
        w, h, pitch, PIPE_BIND_SAMPLER_VIEW);
    IRIS2D_BUG("[Iris2D] import dest\n");
    dst = intelhd_iris_import_bo(g_iris_show_screen, carddata->scanout_bo,
        dw, dh, carddata->gtt_fb_pitch,
        PIPE_BIND_RENDER_TARGET | PIPE_BIND_SCANOUT | PIPE_BIND_LINEAR);
    if (!src || !dst)
        goto out;

    memset(&box, 0, sizeof(box));
    box.width = w;
    box.height = h;
    box.depth = 1;
    IRIS2D_BUG("[Iris2D] copy %lux%lu src=%p dst=%p\n",
        (unsigned long)w, (unsigned long)h, src, dst);
    g_iris_show_ctx->resource_copy_region(g_iris_show_ctx, dst, 0,
        dstx, dsty, 0, src, 0, &box);
    IRIS2D_BUG("[Iris2D] copy queued; flush\n");
    g_iris_show_ctx->flush(g_iris_show_ctx, NULL, 0);
    IRIS2D_BUG("[Iris2D] flush done\n");
#if INTEL_ASYNC_SUBMIT
    intelhd_ring_wait_3d(carddata);
#endif
    ok = TRUE;

out:
    if (src)
        pipe_resource_reference(&src, NULL);
    if (dst)
        pipe_resource_reference(&dst, NULL);
    return ok;
}
#endif /* INTEL_IRIS_2D_SHOW */

#if INTEL_IRIS_WORKER_SHOW
/*
 * Dedicated Iris worker. The compositor task cannot create an iris screen
 * (page fault in iris_drm_screen_create), so the screen/context live in this
 * pthread and every Show copy is submitted to it synchronously.
 */
static pthread_mutex_t g_iw_lock = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t  g_iw_cond = PTHREAD_COND_INITIALIZER;
static pthread_t       g_iw_thread;
static int  g_iw_started, g_iw_ready, g_iw_fail;
static int  g_iw_req, g_iw_done, g_iw_ok, g_iw_stop;
static struct IntelHDCardData *g_iw_cd;
static drm_intel_bo *g_iw_src, *g_iw_dst;
static ULONG g_iw_sw, g_iw_sh, g_iw_spitch;
static ULONG g_iw_dw, g_iw_dh, g_iw_dpitch, g_iw_dx, g_iw_dy;
static struct pipe_screen  *g_iw_screen;
static struct pipe_context *g_iw_ctx;

static struct pipe_resource *intelhd_iw_import(struct pipe_screen *screen,
    drm_intel_bo *bo, ULONG w, ULONG h, ULONG pitch, unsigned bind)
{
    struct pipe_resource templ;
    struct winsys_handle wh;
    uint32_t name = 0;

    if (!bo || !w || !h || !pitch || drm_intel_bo_flink(bo, &name))
        return NULL;

    memset(&templ, 0, sizeof(templ));
    templ.target = PIPE_TEXTURE_2D;
    templ.format = PIPE_FORMAT_B8G8R8X8_UNORM;
    templ.width0 = w;
    templ.height0 = h;
    templ.depth0 = 1;
    templ.array_size = 1;
    templ.last_level = 0;
    templ.nr_samples = 1;
    templ.usage = PIPE_USAGE_DEFAULT;
    templ.bind = bind;

    memset(&wh, 0, sizeof(wh));
    wh.type = WINSYS_HANDLE_TYPE_SHARED;
    wh.handle = name;
    wh.stride = pitch;
    wh.offset = 0;
    wh.format = templ.format;
    wh.modifier = 0;
    return screen->resource_from_handle(screen, &templ, &wh, 0);
}

#define IW_CACHE_MAX 8
struct iw_cache_entry
{
    int handle;
    ULONG w, h, pitch;
    unsigned bind;
    struct pipe_resource *res;
    ULONG tick;
};
static struct iw_cache_entry g_iw_cache[IW_CACHE_MAX];
static ULONG g_iw_tick;

static void intelhd_iw_cache_flush(void)
{
    int i;
    for (i = 0; i < IW_CACHE_MAX; i++)
    {
        if (g_iw_cache[i].res)
            pipe_resource_reference(&g_iw_cache[i].res, NULL);
    }
    memset(g_iw_cache, 0, sizeof(g_iw_cache));
    g_iw_tick = 0;
}

static struct pipe_resource *intelhd_iw_cache_get(struct pipe_screen *screen,
    drm_intel_bo *bo, ULONG w, ULONG h, ULONG pitch, unsigned bind)
{
    int i, slot = -1;
    struct pipe_resource *res;

    if (!bo)
        return NULL;
    for (i = 0; i < IW_CACHE_MAX; i++)
    {
        if (g_iw_cache[i].res && g_iw_cache[i].handle == bo->handle &&
            g_iw_cache[i].w == w && g_iw_cache[i].h == h &&
            g_iw_cache[i].pitch == pitch && g_iw_cache[i].bind == bind)
        {
            g_iw_cache[i].tick = ++g_iw_tick;
            return g_iw_cache[i].res;
        }
    }
    for (i = 0; i < IW_CACHE_MAX; i++)
    {
        if (!g_iw_cache[i].res)
        {
            slot = i;
            break;
        }
    }
    if (slot < 0)
    {
        slot = 0;
        for (i = 1; i < IW_CACHE_MAX; i++)
            if (g_iw_cache[i].tick < g_iw_cache[slot].tick)
                slot = i;
        pipe_resource_reference(&g_iw_cache[slot].res, NULL);
        memset(&g_iw_cache[slot], 0, sizeof(g_iw_cache[slot]));
    }

    res = intelhd_iw_import(screen, bo, w, h, pitch, bind);
    if (res)
    {
        g_iw_cache[slot].handle = bo->handle;
        g_iw_cache[slot].w = w;
        g_iw_cache[slot].h = h;
        g_iw_cache[slot].pitch = pitch;
        g_iw_cache[slot].bind = bind;
        g_iw_cache[slot].res = res;
        g_iw_cache[slot].tick = ++g_iw_tick;
    }
    return res;
}

static void *intelhd_iris_worker(void *arg)
{
    struct IntelHDCardData *carddata = (struct IntelHDCardData *)arg;
    struct pipe_screen *screen;
    struct pipe_context *ctx;

    screen = iris_drm_screen_create(carddata->fd, NULL);
    ctx = screen ? screen->context_create(screen, NULL, 0) : NULL;

    pthread_mutex_lock(&g_iw_lock);
    g_iw_screen = screen;
    g_iw_ctx = ctx;
    g_iw_screen_active = (screen && ctx);
    g_iw_fail = (!screen || !ctx);
    g_iw_ready = 1;
    pthread_cond_broadcast(&g_iw_cond);

    if (g_iw_fail)
    {
        pthread_mutex_unlock(&g_iw_lock);
        return NULL;
    }
    bug("[IntelHD:Gallium] Iris worker screen=%p ctx=%p\n", screen, ctx);
    pthread_mutex_unlock(&g_iw_lock);

    for (;;)
    {
        drm_intel_bo *src, *dst;
        ULONG sw, sh, spitch, dw, dh, dpitch, dx, dy;
        struct pipe_resource *sres = NULL, *dres = NULL;
        struct pipe_box box;
        BOOL ok = FALSE;

        pthread_mutex_lock(&g_iw_lock);
        while (!g_iw_req && !g_iw_stop)
            pthread_cond_wait(&g_iw_cond, &g_iw_lock);
        if (g_iw_stop)
        {
            pthread_mutex_unlock(&g_iw_lock);
            break;
        }
        src = g_iw_src; dst = g_iw_dst;
        sw = g_iw_sw; sh = g_iw_sh; spitch = g_iw_spitch;
        dw = g_iw_dw; dh = g_iw_dh; dpitch = g_iw_dpitch;
        dx = g_iw_dx; dy = g_iw_dy;
        g_iw_req = 0;
        pthread_mutex_unlock(&g_iw_lock);

        sres = intelhd_iw_cache_get(screen, src, sw, sh, spitch,
            PIPE_BIND_SAMPLER_VIEW);
        dres = intelhd_iw_cache_get(screen, dst, dw, dh, dpitch,
            PIPE_BIND_RENDER_TARGET | PIPE_BIND_SCANOUT | PIPE_BIND_LINEAR);
        if (sres && dres)
        {
            memset(&box, 0, sizeof(box));
            box.width = sw;
            box.height = sh;
            box.depth = 1;
            ctx->resource_copy_region(ctx, dres, 0, dx, dy, 0, sres, 0, &box);
            ctx->flush(ctx, NULL, 0);
#if INTEL_ASYNC_SUBMIT
            intelhd_ring_wait_3d(carddata);
#endif
            ok = TRUE;
        }

        pthread_mutex_lock(&g_iw_lock);
        g_iw_ok = ok;
        g_iw_done = 1;
        pthread_cond_broadcast(&g_iw_cond);
        pthread_mutex_unlock(&g_iw_lock);
    }

    intelhd_iw_cache_flush();
    if (g_iw_ctx)
    {
        g_iw_ctx->destroy(g_iw_ctx);
        g_iw_ctx = NULL;
    }
    if (g_iw_screen)
    {
        g_iw_screen->destroy(g_iw_screen);
        g_iw_screen = NULL;
    }
    pthread_mutex_lock(&g_iw_lock);
    g_iw_screen_active = FALSE;
    pthread_cond_broadcast(&g_iw_cond);
    pthread_mutex_unlock(&g_iw_lock);
    return NULL;
}

static void intelhd_iris_worker_stop(void)
{
    if (!g_iw_started)
        return;

    pthread_mutex_lock(&g_iw_lock);
    g_iw_stop = 1;
    pthread_cond_broadcast(&g_iw_cond);
    while (g_iw_screen_active)
        pthread_cond_wait(&g_iw_cond, &g_iw_lock);
    pthread_mutex_unlock(&g_iw_lock);

    pthread_join(g_iw_thread, NULL);

    pthread_mutex_lock(&g_iw_lock);
    g_iw_started = 0;
    g_iw_ready = 0;
    g_iw_fail = 0;
    g_iw_stop = 0;
    g_iw_req = 0;
    g_iw_done = 0;
    g_iw_ctx = NULL;
    g_iw_screen = NULL;
    g_iw_screen_active = FALSE;
    pthread_mutex_unlock(&g_iw_lock);
}

BOOL intelhd_iris_worker_allowed(void)
{
    /* The worker is not counted in g_intelhd_pipe_screens.  Any GL screen
     * means a 3D client: keep Show on CPU to preserve its primary LRC path. */
    return g_intelhd_pipe_screens == 0;
}

BOOL intelhd_iris_worker_show(struct IntelHDCardData *carddata,
    struct HIDDIntelHDBitMapData *bmdata, ULONG dstx, ULONG dsty)
{
    ULONG dw, dh;
    BOOL ok;

    if (!carddata || !bmdata || !bmdata->bo || !carddata->scanout_bo ||
        bmdata->bytesperpixel != 4 || !carddata->gtt_fb_pitch ||
        (INTELHD_NOWRITE & INTELHD_NW_SHOWCOPY))
        return FALSE;

    dw = carddata->gtt_fb_pitch / 4;
    dh = carddata->mode_height ? carddata->mode_height :
         ((16UL * 1024 * 1024) / carddata->gtt_fb_pitch);
    if (dstx + bmdata->drawable.width > dw ||
        dsty + bmdata->drawable.height > dh)
        return FALSE;

    pthread_mutex_lock(&g_iw_lock);
    if (!g_iw_started)
    {
        g_iw_cd = carddata;
        g_iw_started = 1;
        if (pthread_create(&g_iw_thread, NULL, intelhd_iris_worker, carddata))
        {
            g_iw_fail = 1;
            g_iw_ready = 1;
        }
        while (!g_iw_ready)
            pthread_cond_wait(&g_iw_cond, &g_iw_lock);
    }
    if (g_iw_fail)
    {
        pthread_mutex_unlock(&g_iw_lock);
        return FALSE;
    }

    g_iw_src = bmdata->bo;
    g_iw_dst = carddata->scanout_bo;
    g_iw_sw = bmdata->drawable.width;
    g_iw_sh = bmdata->drawable.height;
    g_iw_spitch = bmdata->pitch;
    g_iw_dw = dw;
    g_iw_dh = dh;
    g_iw_dpitch = carddata->gtt_fb_pitch;
    g_iw_dx = dstx;
    g_iw_dy = dsty;
    g_iw_done = 0;
    g_iw_req = 1;
    pthread_cond_broadcast(&g_iw_cond);
    while (!g_iw_done)
        pthread_cond_wait(&g_iw_cond, &g_iw_lock);
    ok = g_iw_ok;
    g_iw_done = 0;
    pthread_mutex_unlock(&g_iw_lock);
    return ok;
}
#endif /* INTEL_IRIS_WORKER_SHOW */
