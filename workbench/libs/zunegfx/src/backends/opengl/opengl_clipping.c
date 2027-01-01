/*
    Copyright (C) 2026, The AROS Development Team. All rights reserved.

    ZuneGfx Library - OpenGL Backend Clipping

    Drawing is clipped to the context's clip region and, in a window, to the
    layer's. The scissor holds their bounds, set again for every draw since
    all contexts share one GL context. A region of more than one rectangle
    is clipped exactly: by the rasteriser for shapes, and for what GL draws
    itself one draw per rectangle (OpenGL_ClipFirst/OpenGL_ClipNext).
*/

#include "opengl_intern.h"
#include "../../raster/zune_clip.h"

/* The scissor last set, so an unchanged one costs nothing */
static BOOL scissor_on;
static GLint scissor_box[4];

/* The pass loop's state, under the GL lock */
static struct
{
    struct RenderContext *rctx;
    const struct Region *a, *b;
    const struct RegionRectangle *ra, *rb;
} it;

/* Stands for "no region" in the pass loop */
static const struct RegionRectangle whole;

void OpenGL_ClipRegions(struct RenderContext *rctx, const struct Region **a,
                        const struct Region **b)
{
    struct Layer *layer = NULL;

    if (!rctx->target_board && rctx->target_rastport)
        layer = rctx->target_rastport->Layer;
    *a = rctx->clip_region;
    *b = layer ? layer->ClipRegion : NULL;
}

BOOL OpenGL_ClipIsComplex(struct RenderContext *rctx)
{
    const struct Region *a, *b;

    OpenGL_ClipRegions(rctx, &a, &b);
    return ZuneClip_IsComplex(a) || ZuneClip_IsComplex(b);
}

BOOL OpenGL_ClipContains(struct RenderContext *rctx, WORD x, WORD y)
{
    const struct Region *a, *b;

    OpenGL_ClipRegions(rctx, &a, &b);
    return ZuneClip_Contains(a, x, y) && ZuneClip_Contains(b, x, y);
}

/* The target, narrowed to a style's clip; FALSE when nothing is left */
static BOOL target_box(struct RenderContext *rctx, struct ZuneRasterClip *c)
{
    const struct ZuneRect *s = rctx->shape_clip;

    c->x0 = g_opengl_priv->origin_x;
    c->y0 = g_opengl_priv->origin_y;
    c->x1 = c->x0 + g_opengl_priv->current_width - 1;
    c->y1 = c->y0 + g_opengl_priv->current_height - 1;
    return !s || ZuneClip_Box(c, s->x, s->y, s->width, s->height);
}

/* Drawing coordinates to GL's, whose y runs up from the bottom */
static void set_scissor(struct RenderContext *rctx, BOOL on, const struct ZuneRasterClip *c)
{
    GLint box[4] = { 0, 0, 0, 0 };

    if (on && c->x0 <= c->x1 && c->y0 <= c->y1)
    {
        box[0] = c->x0 - g_opengl_priv->origin_x;
        box[1] = g_opengl_priv->current_height - (c->y1 + 1 - g_opengl_priv->origin_y);
        box[2] = c->x1 - c->x0 + 1;
        box[3] = c->y1 - c->y0 + 1;
    }
    if (on == scissor_on && (!on || !memcmp(box, scissor_box, sizeof(box))))
        return;

    /* Batched quads were recorded under the old one */
    OpenGL_BatchFlush(rctx);
    if (on)
    {
        glEnable(GL_SCISSOR_TEST);
        glScissor(box[0], box[1], box[2], box[3]);
    }
    else
        glDisable(GL_SCISSOR_TEST);
    scissor_on = on;
    memcpy(scissor_box, box, sizeof(box));
}

/* For the current target, which rctx has just switched to */
void OpenGL_ApplyClip(struct RenderContext *rctx)
{
    const struct Region *a, *b;
    struct ZuneRasterClip c;

    OpenGL_ClipRegions(rctx, &a, &b);
    if (!a && !b && !rctx->shape_clip)
    {
        set_scissor(rctx, FALSE, NULL);
        return;
    }
    if (!target_box(rctx, &c) || !ZuneClip_Bounds(&c, a) || !ZuneClip_Bounds(&c, b))
        c.x1 = c.x0 - 1;    /* nothing */
    set_scissor(rctx, TRUE, &c);
}

static const struct RegionRectangle *first_rect(const struct Region *r)
{
    return r ? r->RegionRectangle : &whole;
}

static void narrow(struct ZuneRasterClip *c, const struct Region *r,
                   const struct RegionRectangle *rr)
{
    WORD x0, y0, x1, y1;

    if (!r)
        return;
    x0 = rr->bounds.MinX + r->bounds.MinX;
    y0 = rr->bounds.MinY + r->bounds.MinY;
    x1 = rr->bounds.MaxX + r->bounds.MinX;
    y1 = rr->bounds.MaxY + r->bounds.MinY;
    if (x0 > c->x0) c->x0 = x0;
    if (y0 > c->y0) c->y0 = y0;
    if (x1 < c->x1) c->x1 = x1;
    if (y1 < c->y1) c->y1 = y1;
}

/*
 * The passes of one draw: for (p = OpenGL_ClipFirst(rctx); p; p = OpenGL_ClipNext()).
 * One under the scissor when both regions are rectangles, otherwise one per
 * piece of their intersection, which never overlap.
 */
BOOL OpenGL_ClipFirst(struct RenderContext *rctx)
{
    OpenGL_ClipRegions(rctx, &it.a, &it.b);
    if (!ZuneClip_IsComplex(it.a) && !ZuneClip_IsComplex(it.b))
    {
        it.rctx = NULL;
        return TRUE;
    }
    it.rctx = rctx;
    it.ra = first_rect(it.a);
    it.rb = first_rect(it.b);
    return OpenGL_ClipNext();
}

BOOL OpenGL_ClipNext(void)
{
    while (it.rctx && it.ra && it.rb)
    {
        struct ZuneRasterClip c;

        if (!target_box(it.rctx, &c))
            c.x1 = c.x0 - 1;
        narrow(&c, it.a, it.ra);
        narrow(&c, it.b, it.rb);
        if (!(it.rb = it.rb->Next))
        {
            it.ra = it.ra->Next;
            it.rb = first_rect(it.b);
        }
        if (c.x0 <= c.x1 && c.y0 <= c.y1)
        {
            set_scissor(it.rctx, TRUE, &c);
            return TRUE;
        }
    }
    if (it.rctx)
    {
        OpenGL_ApplyClip(it.rctx);
        it.rctx = NULL;
    }
    return FALSE;
}

/*
 * The region itself is read at every draw. A board also gets it on its
 * layer, for what CyberGraphics draws while its pixels are locked.
 */
BOOL OpenGLSetupClipping(struct RenderContext *rctx, struct Region *region)
{
    if (!rctx || !region)
        return FALSE;
    if (rctx->target_board)
        cybergfx_backend_ops.SetupClipping(rctx, region);
    return TRUE;
}

void OpenGLClearClipping(struct RenderContext *rctx)
{
    if (rctx)
        cybergfx_backend_ops.ClearClipping(rctx);
}
