/* SPDX-License-Identifier: MIT */
/* Guigfx.mcc: a picture in a Zune object, scaled to it. A compatible
 * implementation of the interface in Guigfx_mcc.h, built on
 * zunekit: zk_picture reads files and bitmaps into A,R,G,B pixels and
 * zk_resample scales them; the class keeps the picture, places it and
 * draws it with WritePixelArray(Alpha). See API.md. */
#include <exec/memory.h>
#include <graphics/displayinfo.h>
#include <graphics/gfx.h>
#include <intuition/intuition.h>
#include <intuition/screens.h>
#include <libraries/mui.h>
#include <cybergraphx/cybergraphics.h>
#include <proto/exec.h>
#include <proto/graphics.h>
#include <proto/intuition.h>
#include <proto/utility.h>
#include <proto/muimaster.h>
#include <proto/cybergraphics.h>
#include <clib/alib_protos.h>
#include "guigfx_private.h"
#include "guigfx_core.h"
#include "guigfx_lib.h"
#include "zk_picture.h"
#include "zk_picture_core.h"
#include "zk_resample.h"

/* Only the Picture attribute needs the optional guigfx.library.
 * Keep the reference with the object that owns the picture. */
static BOOL open_guigfx(struct Data *d)
{
    if (!d->guiGfxBase)
        d->guiGfxBase = OpenLibrary((CONST_STRPTR)"guigfx.library", 15);
    return d->guiGfxBase != NULL;
}

/* ------------------------------------------------------------ picture */

static void free_render(struct Data *d)
{
    if (d->eff) FreeVec(d->eff);
    if (d->cache) FreeVec(d->cache);
    d->eff = d->cache = NULL;
    d->cache_w = d->cache_h = 0;
}

static void drop_gpic(struct Data *d)
{
    if (d->gpic && d->gpic_own && d->guiGfxBase)
        GG_DeletePicture(d->guiGfxBase, d->gpic);
    d->gpic = NULL;
    d->gpic_own = FALSE;
}

/* Takes px (AllocVec, w x h); the old picture goes. */
static void set_source(struct Data *d, UBYTE *px, LONG w, LONG h, BOOL alpha, LONG ax, LONG ay)
{
    if (d->src) FreeVec(d->src);
    drop_gpic(d);
    free_render(d);
    d->src = px;
    d->sw = w;
    d->sh = h;
    d->src_alpha = alpha;
    d->ax = ax > 0 ? ax : 1;
    d->ay = ay > 0 ? ay : 1;
    d->rect.MinX = d->rect.MinY = 0;
    d->rect.MaxX = w;
    d->rect.MaxY = h;
    d->gen++;
}

/* The natural size: the shown part, corrected for the screen's pixels
   when asked and known. */
static void natural_size(struct Data *d, Object *obj)
{
    LONG rw = d->rect.MaxX - d->rect.MinX, rh = d->rect.MaxY - d->rect.MinY;
    long cw, ch, rx = 0, ry = 0;

    if ((d->scalemode & NISMF_KEEPASPECT_SCREEN) && d->setup && _screen(obj)) {
        ULONG mode = GetVPModeID(&_screen(obj)->ViewPort);
        DisplayInfoHandle dih = mode != (ULONG)INVALID_ID ? FindDisplayInfo(mode) : NULL;
        struct DisplayInfo di;
        if (dih && GetDisplayInfoData(dih, (UBYTE *)&di, sizeof(di), DTAG_DISP, 0)) {
            rx = di.Resolution.x;
            ry = di.Resolution.y;
        }
    }
    gg_correct(rw, rh, d->ax, d->ay, rx, ry, &cw, &ch);
    d->cw = cw;
    d->ch = ch;
}

static BOOL palette_for(struct Data *d, Object *obj, ULONG *table, ULONG n, ULONG **pal)
{
    SIPTR kind = (SIPTR)table;
    struct Screen *scr;

    if (kind != MUIV_Guigfx_WBPalette && kind != MUIV_Guigfx_GreyPalette
        && kind != MUIV_Guigfx_CurrentPalette) {
        *pal = table;
        return table != NULL;
    }
    if (!(*pal = AllocVec(n * 3 * sizeof(ULONG), MEMF_CLEAR)))
        return FALSE;
    if (kind == MUIV_Guigfx_GreyPalette) {
        zk_picture_grey_rgb32((uint32_t *)*pal, n);
    } else if (kind == MUIV_Guigfx_CurrentPalette && d->setup && _screen(obj)) {
        GetRGB32(_screen(obj)->ViewPort.ColorMap, 0, n, *pal);
    } else if ((scr = LockPubScreen((CONST_STRPTR)"Workbench"))) {
        GetRGB32(scr->ViewPort.ColorMap, 0, n, *pal);
        UnlockPubScreen(NULL, scr);
    } else
        zk_picture_grey_rgb32((uint32_t *)*pal, n);
    return TRUE;
}

static BOOL from_file(struct Data *d, STRPTR name)
{
    struct zk_picture_info info;
    LONG w, h;
    UBYTE *px;
    if (!name || !(px = zk_picture_load_info((const char *)name, &w, &h, &info)))
        return FALSE;      /* the shown picture stays */
    set_source(d, px, w, h, info.transparent, info.aspect_x, info.aspect_y);
    return TRUE;
}

static BOOL from_bitmap(struct Data *d, Object *obj, struct MUIP_Guigfx_BitMapInfo *bmi)
{
    ULONG depth, n = 0, *pal = NULL;
    LONG w, h;
    UBYTE *px;
    BOOL ok;

    if (!bmi || !bmi->Version || !bmi->Bitmap)
        return FALSE;
    depth = GetBitMapAttr(bmi->Bitmap, BMA_DEPTH);
    w = GetBitMapAttr(bmi->Bitmap, BMA_WIDTH);
    h = GetBitMapAttr(bmi->Bitmap, BMA_HEIGHT);
    if (depth <= 8) {
        n = 1UL << depth;
        if (!palette_for(d, obj, bmi->ColorTable, n, &pal))
            return FALSE;
    }
    px = zk_picture_from_bitmap(bmi->Bitmap, w, h, pal, n);
    if (pal && pal != bmi->ColorTable)
        FreeVec(pal);
    if (!px)
        return FALSE;
    ok = bmi->Mask != NULL;
    if (ok)
        zk_picture_mask(px, w, h, bmi->Mask, ((w + 15) >> 4) << 1);
    set_source(d, px, w, h, ok, bmi->AspectX, bmi->AspectY);
    return TRUE;
}

static BOOL from_image(struct Data *d, Object *obj, struct MUIP_Guigfx_ImageInfo *ii)
{
    struct Image *img;
    ULONG n, *pal = NULL;
    UBYTE *pens, *px;
    LONG w, h;

    if (!ii || !(img = ii->Image) || img->Width <= 0 || img->Height <= 0
        || (img->PlanePick && !img->ImageData) || img->Depth <= 0 || img->Depth > 8)
        return FALSE;
    w = img->Width;
    h = img->Height;
    n = 1UL << img->Depth;
    if (!palette_for(d, obj, ii->ColorTable, n, &pal))
        return FALSE;
    pens = AllocVec((ULONG)w * h, MEMF_ANY);
    px = AllocVec((ULONG)w * h * 4, MEMF_ANY);
    if (pens && px) {
        zk_picture_image_pens((const uint16_t *)img->ImageData, w, h, img->Depth,
                              img->PlanePick, img->PlaneOnOff, pens);
        zk_picture_clut_to_argb(pens, w, h, w, (const uint32_t *)pal, n, px);
    }
    if (pal != ii->ColorTable)
        FreeVec(pal);
    if (pens)
        FreeVec(pens);
    if (!pens || !px) {
        if (px) FreeVec(px);
        return FALSE;
    }
    set_source(d, px, w, h, FALSE, 1, 1);
    return TRUE;
}

/* A guigfx.library picture: its pixels are read once, through a copy
   rendered to 32 bits. The picture stays the program's. */
static BOOL from_gpic(struct Data *d, APTR pic)
{
    IPTR w = 0, h = 0, ax = 0, ay = 0, alpha = 0, raw = 0;
    APTR copy;
    UBYTE *px = NULL;
    IPTR args[2] = { GG_PIXFMT_0RGB_32, TAG_DONE };

    if (pic && pic == d->gpic && d->gpic_own)
        return TRUE;
    if (!pic || !open_guigfx(d))
        return FALSE;
    {
        struct TagItem t[] = {
            { GG_PICATTR_Width, (IPTR)&w }, { GG_PICATTR_Height, (IPTR)&h },
            { GG_PICATTR_AspectX, (IPTR)&ax }, { GG_PICATTR_AspectY, (IPTR)&ay },
            { GG_PICATTR_AlphaPresent, (IPTR)&alpha }, { TAG_DONE, 0 } };
        GG_GetPictureAttrsA(d->guiGfxBase, pic, t);
    }
    if (!w || !h || w > 32767 || h > 32767 || !(copy = GG_ClonePictureA(d->guiGfxBase, pic, NULL)))
        return FALSE;
    if (GG_DoPictureMethodA(d->guiGfxBase, copy, GG_PICMTHD_RENDER, args)) {
        struct TagItem t[] = { { GG_PICATTR_RawData, (IPTR)&raw }, { TAG_DONE, 0 } };
        GG_GetPictureAttrsA(d->guiGfxBase, copy, t);
        if (raw && (px = AllocVec((ULONG)w * h * 4, MEMF_ANY))) {
            const ULONG *in = (const ULONG *)raw;
            ULONG i;
            for (i = 0; i < (ULONG)(w * h); i++) {
                ULONG v = in[i];
                px[4 * i] = alpha ? (UBYTE)(v >> 24) : 255;
                px[4 * i + 1] = (UBYTE)(v >> 16);
                px[4 * i + 2] = (UBYTE)(v >> 8);
                px[4 * i + 3] = (UBYTE)v;
            }
        }
    }
    GG_DeletePicture(d->guiGfxBase, copy);
    if (!px)
        return FALSE;
    set_source(d, px, w, h, alpha != 0, ax, ay);
    d->gpic = pic;
    d->gpic_own = FALSE;
    return TRUE;
}

/* OM_GET of MUIA_Guigfx_Picture when the picture came from elsewhere. */
static APTR make_gpic(struct Data *d)
{
    ULONG *a, i, n = (ULONG)(d->sw * d->sh);
    if (d->gpic || !d->src || !open_guigfx(d))
        return d->gpic;
    if ((a = AllocVec(n * 4, MEMF_ANY))) {
        struct TagItem t[] = {
            { GG_GGFX_PixelFormat, GG_PIXFMT_0RGB_32 }, { GG_GGFX_Independent, TRUE },
            { GG_GGFX_AspectX, d->ax }, { GG_GGFX_AspectY, d->ay }, { TAG_DONE, 0 } };
        for (i = 0; i < n; i++)
            a[i] = (ULONG)d->src[4 * i] << 24 | (ULONG)d->src[4 * i + 1] << 16
                 | (ULONG)d->src[4 * i + 2] << 8 | d->src[4 * i + 3];
        d->gpic = GG_MakePictureA(d->guiGfxBase, a, (UWORD)d->sw, (UWORD)d->sh, t);
        d->gpic_own = d->gpic != NULL;
        FreeVec(a);
    }
    return d->gpic;
}

/* ------------------------------------------------------------ drawing */

static BOOL make_eff(struct Data *d)
{
    ULONG n = (ULONG)(d->sw * d->sh), i;
    BOOL mask = (d->transparency & NITRF_MASK) && d->src_alpha;

    if (d->eff && d->eff_gen == d->gen)
        return TRUE;
    if (d->eff) FreeVec(d->eff);
    if (!(d->eff = AllocVec(n * 4, MEMF_ANY)))
        return FALSE;
    CopyMem(d->src, d->eff, n * 4);
    if (!mask)
        for (i = 0; i < n; i++)
            d->eff[4 * i] = 255;
    if (!mask && (d->transparency & NITRF_RGB))
        zk_picture_key(d->eff, (long)n, d->transcolor);
    d->eff_blend = d->transparency && zk_picture_has_alpha(d->eff, (long)n);
    d->eff_gen = d->gen;
    return TRUE;
}

static BOOL make_cache(struct Data *d, LONG w, LONG h)
{
    int filter = d->quality == MUIV_Guigfx_Quality_Low ? ZK_RESAMPLE_NEAREST : ZK_RESAMPLE_SMOOTH;

    if (d->cache && d->cache_gen == d->gen && d->cache_w == w && d->cache_h == h
        && d->cache_filter == filter)
        return TRUE;
    if (!make_eff(d))
        return FALSE;
    if (d->cache && (d->cache_w * d->cache_h < w * h)) {
        FreeVec(d->cache);
        d->cache = NULL;
    }
    if (!d->cache && !(d->cache = AllocVec((ULONG)w * h * 4, MEMF_ANY)))
        return FALSE;
    if (!zk_resample_argb_rect(d->eff, d->sw, d->sh, d->sw * 4, d->rect.MinX, d->rect.MinY,
                               d->rect.MaxX - d->rect.MinX, d->rect.MaxY - d->rect.MinY,
                               d->cache, w, h, filter)) {
        FreeVec(d->cache);
        d->cache = NULL;
        return FALSE;
    }
    d->cache_w = w;
    d->cache_h = h;
    d->cache_gen = d->gen;
    d->cache_filter = filter;
    return TRUE;
}

static void background(Object *obj, LONG x, LONG y, LONG w, LONG h)
{
    if (w > 0 && h > 0)
        DoMethod(obj, MUIM_DrawBackground, x, y, w, h, x, y, 0);
}

IPTR Guigfx__MUIM_Draw(struct IClass *cl, Object *obj, struct MUIP_Draw *msg)
{
    struct Data *d = INST_DATA(cl, obj);
    struct gg_place p;
    LONG l = _mleft(obj), t = _mtop(obj), mw = _mwidth(obj), mh = _mheight(obj);

    DoSuperMethodA(cl, obj, (Msg)msg);
    if (!(msg->flags & MADF_DRAWOBJECT) || !d->src || mw <= 0 || mh <= 0)
        return 0;
    gg_place(d->scalemode, d->cw, d->ch, mw, mh, &p);
    if (p.w > mw) p.w = mw;
    if (p.h > mh) p.h = mh;
    if (p.w > 16383 || p.h > 32767 || !make_cache(d, p.w, p.h)) {
        background(obj, l, t, mw, mh);
        return 0;
    }
    if (d->eff_blend) {
        background(obj, l, t, mw, mh);
        WritePixelArrayAlpha(d->cache, 0, 0, p.w * 4, _rp(obj), l + p.x, t + p.y, p.w, p.h, 0xffffffff);
    } else {
        /* Only around the picture: no flicker under it. */
        background(obj, l, t, mw, p.y);
        background(obj, l, t + p.y + p.h, mw, mh - p.y - p.h);
        background(obj, l, t + p.y, p.x, p.h);
        background(obj, l + p.x + p.w, t + p.y, mw - p.x - p.w, p.h);
        WritePixelArray(d->cache, 0, 0, p.w * 4, _rp(obj), l + p.x, t + p.y, p.w, p.h, RECTFMT_ARGB);
    }
    return 0;
}

/* ------------------------------------------------------- attributes */

/* After a new picture or a new shown part on a live object: its size may
   differ, so the window lays out again. */
static void relayout(struct Data *d, Object *obj)
{
    Object *parent = NULL;
    natural_size(d, obj);
    if (!d->setup)
        return;
    get(obj, MUIA_Parent, &parent);
    if (parent && DoMethod(parent, MUIM_Group_InitChange))
        DoMethod(parent, MUIM_Group_ExitChange);
}

static void set_attrs(struct IClass *cl, Object *obj, struct TagItem *tags, BOOL init)
{
    struct Data *d = INST_DATA(cl, obj);
    struct TagItem *tag, *state = tags;
    BOOL redraw = FALSE, layout = FALSE;

    while ((tag = NextTagItem(&state))) {
        switch (tag->ti_Tag) {
        case MUIA_Guigfx_Picture:
            if (tag->ti_Data && (APTR)tag->ti_Data != d->gpic && from_gpic(d, (APTR)tag->ti_Data))
                layout = redraw = TRUE;
            break;
        case MUIA_Guigfx_FileName:
            if (from_file(d, (STRPTR)tag->ti_Data))
                layout = redraw = TRUE;
            break;
        case MUIA_Guigfx_BitmapInfo:
            if (from_bitmap(d, obj, (struct MUIP_Guigfx_BitMapInfo *)tag->ti_Data))
                layout = redraw = TRUE;
            break;
        case MUIA_Guigfx_ImageInfo:
            if (from_image(d, obj, (struct MUIP_Guigfx_ImageInfo *)tag->ti_Data))
                layout = redraw = TRUE;
            break;
        case MUIA_Guigfx_Transparency:
            if (d->transparency != tag->ti_Data) {
                d->transparency = tag->ti_Data;
                d->gen++;
                redraw = TRUE;
            }
            break;
        case MUIA_Guigfx_TransparentColor:
            if (d->transcolor != (tag->ti_Data & 0xffffff)) {
                d->transcolor = tag->ti_Data & 0xffffff;
                d->gen++;
                redraw = TRUE;
            }
            break;
        case MUIA_Guigfx_Quality:
            if (d->quality != tag->ti_Data) {
                d->quality = tag->ti_Data;
                redraw = TRUE;
            }
            break;
        case MUIA_Guigfx_ScaleMode:
            d->scalemode = tag->ti_Data & NISMF_SCALEMASK;
            layout = redraw = TRUE;
            break;
        case MUIA_Guigfx_ShowRect:
            if (tag->ti_Data && d->src) {
                const struct Rect32 *r = (const struct Rect32 *)tag->ti_Data;
                long x0 = r->MinX, y0 = r->MinY, x1 = r->MaxX, y1 = r->MaxY;
                gg_clip_rect(d->sw, d->sh, &x0, &y0, &x1, &y1);
                d->rect.MinX = x0; d->rect.MinY = y0;
                d->rect.MaxX = x1; d->rect.MaxY = y1;
                d->gen++;
                layout = redraw = TRUE;
            }
            break;
        }
    }
    if (layout && !init)
        relayout(d, obj);
    if (redraw && !init && d->setup)
        MUI_Redraw(obj, MADF_DRAWOBJECT);
}

/* ---------------------------------------------------------- methods */

IPTR Guigfx__OM_NEW(struct IClass *cl, Object *obj, struct opSet *msg)
{
    struct Data *d;
    if (!(obj = (Object *)DoSuperMethodA(cl, obj, (Msg)msg)))
        return 0;
    d = INST_DATA(cl, obj);
    d->self = obj;
    set_attrs(cl, obj, msg->ops_AttrList, TRUE);
    if (!d->src) {
        /* As Guigfx.mcc always did: no object without a picture. */
        CoerceMethod(cl, obj, OM_DISPOSE);
        return 0;
    }
    natural_size(d, obj);
    set(obj, MUIA_FillArea, FALSE);
    return (IPTR)obj;
}

IPTR Guigfx__OM_DISPOSE(struct IClass *cl, Object *obj, Msg msg)
{
    struct Data *d = INST_DATA(cl, obj);
    free_render(d);
    drop_gpic(d);
    if (d->guiGfxBase)
        CloseLibrary(d->guiGfxBase);
    if (d->src) FreeVec(d->src);
    d->src = NULL;
    return DoSuperMethodA(cl, obj, msg);
}

IPTR Guigfx__OM_GET(struct IClass *cl, Object *obj, struct opGet *msg)
{
    struct Data *d = INST_DATA(cl, obj);
    IPTR *store = msg->opg_Storage;

    switch (msg->opg_AttrID) {
    case MUIA_Guigfx_Picture:          *store = (IPTR)make_gpic(d); return TRUE;
    case MUIA_Guigfx_Quality:          *store = d->quality; return TRUE;
    case MUIA_Guigfx_Transparency:     *store = d->transparency; return TRUE;
    case MUIA_Guigfx_TransparentColor: *store = d->transcolor; return TRUE;
    case MUIA_Guigfx_ScaleMode:        *store = d->scalemode; return TRUE;
    case MUIA_Guigfx_ShowRect:         *store = (IPTR)&d->rect; return TRUE;
    case MUIA_Version:                 *store = GG_VERSION; return TRUE;
    case MUIA_Revision:                *store = GG_REVISION; return TRUE;
    }
    return DoSuperMethodA(cl, obj, (Msg)msg);
}

IPTR Guigfx__MUIM_Setup(struct IClass *cl, Object *obj, Msg msg)
{
    struct Data *d = INST_DATA(cl, obj);
    if (!DoSuperMethodA(cl, obj, msg))
        return FALSE;
    d->setup = TRUE;
    natural_size(d, obj);
    return TRUE;
}

IPTR Guigfx__MUIM_Cleanup(struct IClass *cl, Object *obj, Msg msg)
{
    struct Data *d = INST_DATA(cl, obj);
    d->setup = FALSE;
    return DoSuperMethodA(cl, obj, msg);
}

IPTR Guigfx__MUIM_Hide(struct IClass *cl, Object *obj, Msg msg)
{
    struct Data *d = INST_DATA(cl, obj);
    free_render(d);            /* the memory of a hidden object */
    return DoSuperMethodA(cl, obj, msg);
}

IPTR Guigfx__MUIM_AskMinMax(struct IClass *cl, Object *obj, struct MUIP_AskMinMax *msg)
{
    struct Data *d = INST_DATA(cl, obj);
    long minw, minh, defw, defh, maxw, maxh;

    DoSuperMethodA(cl, obj, (Msg)msg);
    gg_minmax(d->scalemode, d->cw, d->ch, MUI_MAXMAX, &minw, &minh, &defw, &defh, &maxw, &maxh);
    msg->MinMaxInfo->MinWidth += minw;
    msg->MinMaxInfo->MinHeight += minh;
    msg->MinMaxInfo->DefWidth += defw;
    msg->MinMaxInfo->DefHeight += defh;
    msg->MinMaxInfo->MaxWidth += maxw;
    msg->MinMaxInfo->MaxHeight += maxh;
    return 0;
}

IPTR Guigfx__OM_SET(struct IClass *cl, Object *obj, struct opSet *msg)
{
    set_attrs(cl, obj, msg->ops_AttrList, FALSE);
    return DoSuperMethodA(cl, obj, (Msg)msg);
}
