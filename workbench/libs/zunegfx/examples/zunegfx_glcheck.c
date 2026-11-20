/*
    Copyright (C) 2026, The AROS Development Team. All rights reserved.

    zunegfx_glcheck - does the OpenGL backend draw what CyberGraphics draws?

    Draws each workload through both backends, into a DrawingBoard, into the
    window and into a locked DrawingBoard, reads the pixels back and compares
    them. The backends agree when no channel differs by more than 2/255.

    Usage: zunegfx_glcheck [LIB=<library>] [DUMP=<dir>]

    DUMP writes both backends' pixels of each failing case to <dir> as raw
    RGBA, 640 x 400.
*/

#include <cybergraphx/cybergraphics.h>
#include <dos/dos.h>
#include <exec/memory.h>
#include <intuition/intuition.h>
#include <libraries/zunegfx.h>

#include <proto/cybergraphics.h>
#include <proto/dos.h>
#include <proto/exec.h>
#include <proto/graphics.h>
#include <proto/intuition.h>
#include <proto/zunegfx.h>

#include <stdio.h>

struct Library *ZuneGfxBase = NULL;
struct Library *CyberGfxBase = NULL;

#include "zunegfx_workloads.h"

#define W  640
#define H  400
#define BG 0xFF404040
#define COVER 16    /* a strip right of the compared area, kept covered */

enum { B_CGX, B_GL };
enum { T_BOARD, T_WINDOW, T_LOCKED, TARGETS };
static const char *target_names[TARGETS] = { "board", "window", "locked" };

/*****************************************************************************/
/* Textures                                                                  */
/*****************************************************************************/

#define TEX_W 24
#define TEX_H 16
#define KNOWN 0xFF112233    /* texel (0, 0), read back to settle byte order */

static struct ZuneTexture *tex_alpha, *tex_opaque;    /* the backend's own */

/* ARGB32 texels are bytes A R G B; alpha rises across, colours vary */
static void texels(UBYTE *px, BOOL alpha)
{
    int x, y;

    for (y = 0; y < TEX_H; y++)
        for (x = 0; x < TEX_W; x++, px += 4)
        {
            px[0] = alpha ? 40 + x * 9 : 255;
            px[1] = x * 10;
            px[2] = 255 - y * 15;
            px[3] = (x ^ y) & 1 ? 200 : 60;
        }
}

static void w_texture(struct RenderContext *rctx)
{
    struct ZuneRect r;
    int i;

    for (i = 0; i < SHAPES; i++)
    {
        layout(i, &r);
        r.width = r.height = 0;     /* the texture's own size */
        ZuneDrawTextureStyled(rctx, i & 1 ? tex_opaque : tex_alpha, &r, NULL);
    }
}

static void w_texture_scaled(struct RenderContext *rctx)
{
    struct ZuneRect r;
    int i;

    for (i = 0; i < SHAPES; i++)
    {
        layout(i, &r);
        ZuneDrawTextureStyled(rctx, i & 1 ? tex_opaque : tex_alpha, &r,
                              ZUNE_TEXSTYLE(.tint = i & 2 ? 0xC0FF8040 : 0));
    }
}

static void w_texture_brush(struct RenderContext *rctx)
{
    struct ZuneBrush brush;
    struct ZuneRect r;
    int i;

    for (i = 0; i < SHAPES; i++)
    {
        layout(i, &r);
        memset(&brush, 0, sizeof brush);
        brush.type = ZUNE_BRUSH_TYPE_TEXTURE;
        brush.data.texture.texture = tex_opaque;
        brush.data.texture.wrap_u = ZUNE_BRUSH_WRAP_REPEAT;
        brush.data.texture.wrap_v = ZUNE_BRUSH_WRAP_MIRROR;
        ZuneDrawRect(rctx, &r, ZUNE_STYLE(.fill = &brush, .corner_radius = 8,
                                          .flags = i & 1 ? ZUNE_SHAPE_ANTIALIAS : 0));
    }
}

static const struct
{
    const char *name;
    void (*draw)(struct RenderContext *);
} textured[] =
{
    { "texture 1:1",              w_texture },
    { "texture scaled, tinted",   w_texture_scaled },
    { "texture brush r8",         w_texture_brush },
};
#define CASES (WORKLOADS + sizeof textured / sizeof textured[0])

static const char *case_name(int w)
{
    return w < (int)WORKLOADS ? workloads[w].name : textured[w - WORKLOADS].name;
}

/*****************************************************************************/

/* The workload's pixels on one backend, as RGBA bytes */
static BOOL render(struct RenderContext *rctx, struct DrawingBoard *board, struct Window *win,
                   int w, int t, UBYTE *out)
{
    struct RastPort *rp;
    struct ZuneRect all, mark;
    ULONG pitch;
    WORD x = 0, y = 0;

    if (t == T_WINDOW)
        board = NULL;
    ZuneSetTarget(rctx, board);
    origin_x = board ? 0 : win->BorderLeft;
    origin_y = board ? 0 : win->BorderTop;
    all.x = origin_x;
    all.y = origin_y;
    all.width = W;
    all.height = H;
    ZuneDrawRect(rctx, &all, ZUNE_STYLE(.fill = ZUNE_BRUSH_SOLID(BG)));

    /* Locked: what was drawn before must be there, and what is drawn after
     * must land on top */
    if (t == T_LOCKED && !ZuneLockDrawingBoardPixels(rctx, &pitch))
        return FALSE;
    if (w < (int)WORKLOADS)
        workloads[w].draw(rctx);
    else
        textured[w - WORKLOADS].draw(rctx);
    if (t == T_LOCKED)
    {
        ZuneUnlockDrawingBoardPixels(rctx);
        mark.x = W - 20;
        mark.y = H - 20;
        mark.width = mark.height = 12;
        ZuneDrawRect(rctx, &mark, ZUNE_STYLE(.fill = ZUNE_BRUSH_SOLID(0xFFFF2020)));
    }
    if (board)
    {
        ZuneSync(rctx);
        rp = ZuneGetBoardRastPort(board);
    }
    else
    {
        rp = win->RPort;
        x = win->BorderLeft;
        y = win->BorderTop;
        ZunePresent(rctx, x, y, x, y, W, H);
    }
    WaitBlit();
    return rp && ReadPixelArray(out, 0, 0, W * 4, rp, x, y, W, H, RECTFMT_RGBA) > 0;
}

/*
 * Whether GL itself draws into the target, or hands the draw to
 * CyberGraphics: a batched rectangle is not there yet until the batch ends,
 * unless the CPU drew it straight away. Matching pixels alone cannot tell.
 * GL may also show a window by other means than its bitmap; then nothing
 * of it can be read back, and comparing would read stale pixels.
 */
enum { P_CPU, P_GL, P_UNREADABLE, P_FAILED };
static const char *probe_names[] = { "CyberGraphics", "GL", "GL, but not readable", "nothing (probe failed)" };

static BOOL pixel_is(struct RastPort *rp, WORD x, WORD y, ULONG rgb)
{
    UBYTE p[4];

    WaitBlit();
    ReadPixelArray(p, 0, 0, 4, rp, x, y, 1, 1, RECTFMT_RGBA);
    return p[0] == ((rgb >> 16) & 0xFF) && p[1] == ((rgb >> 8) & 0xFF) && p[2] == (rgb & 0xFF);
}

static int who_draws(struct RenderContext *rctx, struct DrawingBoard *board, struct Window *win)
{
    struct RastPort *rp = board ? ZuneGetBoardRastPort(board) : win->RPort;
    struct ZuneRect r;
    WORD x = board ? 0 : win->BorderLeft, y = board ? 0 : win->BorderTop;
    BOOL drawn_now;

    ZuneSetTarget(rctx, board);
    r.x = x;
    r.y = y;
    r.width = r.height = 4;

    /* A marker the CPU writes; the backend's black must replace it */
    FillPixelArray(rp, x, y, 4, 4, 0xFF5A5A5A);
    ZuneDrawRect(rctx, &r, ZUNE_STYLE(.fill = ZUNE_BRUSH_SOLID(0xFF000000)));
    if (board)
        ZuneSync(rctx);
    else
        ZunePresent(rctx, x, y, x, y, 4, 4);
    if (!pixel_is(rp, x + 1, y + 1, 0x000000))
        return P_UNREADABLE;

    ZuneBeginBatch(rctx);
    ZuneDrawRect(rctx, &r, ZUNE_STYLE(.fill = ZUNE_BRUSH_SOLID(0xFF12AB34)));
    drawn_now = pixel_is(rp, x + 1, y + 1, 0x12AB34);
    ZuneEndBatch(rctx);
    if (board)
        ZuneSync(rctx);
    else
        ZunePresent(rctx, x, y, x, y, 4, 4);
    if (!pixel_is(rp, x + 1, y + 1, 0x12AB34))
        return P_FAILED;
    return drawn_now ? P_CPU : P_GL;
}

static void dump(const char *dir, int w, int t, const char *backend, const UBYTE *px)
{
    char path[256];
    BPTR f;

    snprintf(path, sizeof path, "%s/%02d_%s_%s.rgba", dir, w, target_names[t], backend);
    if ((f = Open(path, MODE_NEWFILE)))
    {
        Write(f, (APTR)px, W * H * 4);
        Close(f);
    }
}

int main(void)
{
    static const char *names[2] = { "CyberGraphics", "OpenGL" };
    struct RenderContext *rctx[2] = { NULL, NULL };
    struct DrawingBoard *board[2] = { NULL, NULL }, *locked[2] = { NULL, NULL };
    struct ZuneTexture *tex[2][2] = { { NULL, NULL }, { NULL, NULL } };
    struct Window *win = NULL, *cover = NULL;
    UBYTE *px[2] = { NULL, NULL };
    IPTR args[2] = { (IPTR)"zunegfx.library", 0 };
    BOOL window_readable = TRUE;
    struct RDArgs *rda;
    int b, w, t, failures = 0, rc = RETURN_FAIL;

    if (!(rda = ReadArgs("LIB/K,DUMP/K", args, NULL)))
    {
        PrintFault(IoErr(), "zunegfx_glcheck");
        return RETURN_FAIL;
    }

    ZuneGfxBase = OpenLibrary((CONST_STRPTR)args[0], 1);
    CyberGfxBase = OpenLibrary("cybergraphics.library", 41);
    if (!ZuneGfxBase || !CyberGfxBase)
    {
        printf("cannot open zunegfx.library or cybergraphics.library\n");
        goto out;
    }

    win = OpenWindowTags(NULL, WA_InnerWidth, W + COVER, WA_InnerHeight, H, WA_Title, (IPTR)"zunegfx_glcheck",
                         WA_DragBar, TRUE, WA_DepthGadget, TRUE, WA_Activate, TRUE, TAG_DONE);
    px[0] = AllocVec(W * H * 4, MEMF_ANY);
    px[1] = AllocVec(W * H * 4, MEMF_ANY);
    if (!win || !px[0] || !px[1])
    {
        printf("cannot open the window\n");
        goto out;
    }

    /* Partly covered, the window cannot be a display overlay: GL blits it
     * into the bitmap, where it can be read back */
    cover = OpenWindowTags(NULL, WA_Left, win->LeftEdge + win->BorderLeft + W + COVER / 4,
                           WA_Top, win->TopEdge + win->BorderTop + 20, WA_Width, COVER / 2,
                           WA_Height, 40, WA_Borderless, TRUE, TAG_DONE);

    texels(px[0], TRUE);
    texels(px[1], FALSE);
    px[1][0] = (KNOWN >> 24) & 0xFF;
    px[1][1] = (KNOWN >> 16) & 0xFF;
    px[1][2] = (KNOWN >> 8) & 0xFF;
    px[1][3] = KNOWN & 0xFF;
    for (b = 0; b < 2; b++)
    {
        rctx[b] = ZuneCreateRenderContextForWindow(win, win->WScreen->ViewPort.ColorMap,
                                                   b == B_GL ? BACKEND_OPENGL : BACKEND_CYBERGFX);
        if (rctx[b])
        {
            board[b] = ZuneCreateDrawingBoardForRenderContext(rctx[b], W, H, 0);
            locked[b] = ZuneCreateDrawingBoardForRenderContext(rctx[b], W, H, ZUNE_DRAWINGBOARD_LINEARMEM);
            tex[b][0] = ZuneCreateTextureFromData(rctx[b], px[0], TEX_W, TEX_H, 32, ZUNE_TEXTURE_FORMAT_ARGB32,
                                                  TEX_W * 4, ZUNE_TEXTURE_ALPHA);
            tex[b][1] = ZuneCreateTextureFromData(rctx[b], px[1], TEX_W, TEX_H, 32, ZUNE_TEXTURE_FORMAT_ARGB32,
                                                  TEX_W * 4, 0);
        }
        if (!rctx[b] || !board[b] || !locked[b] || !tex[b][0] || !tex[b][1])
        {
            printf("no %s RenderContext, DrawingBoards or textures\n", names[b]);
            goto out;
        }
    }
    printf("OpenGL master context %s\n", ZuneGetMasterGLContext() ? "present" : "MISSING");
    for (b = 0; b < 2; b++)
    {
        int pb = who_draws(rctx[b], board[b], win), pw = who_draws(rctx[b], NULL, win);

        printf("%s backend: board drawn by %s, window drawn by %s\n", names[b], probe_names[pb],
               probe_names[pw]);
        window_readable &= pw != P_UNREADABLE;
    }
    printf("\n");

    printf("%-26s %-7s %9s %12s\n", "workload", "target", "max diff", "pixels > 2");
    for (w = 0; w < (int)CASES; w++)
        for (t = 0; t < TARGETS; t++)
        {
            ULONG i, over = 0;
            int worst = 0;

            /* Not readable: draw it with GL anyway, half a second, to be looked at */
            if (t == T_WINDOW && !window_readable)
            {
                tex_alpha = tex[B_GL][0];
                tex_opaque = tex[B_GL][1];
                render(rctx[B_GL], NULL, win, w, t, px[B_GL]);
                Delay(25);
                printf("%-26s %-7s drawn by GL, not readable to compare\n", case_name(w), target_names[t]);
                continue;
            }

            for (b = 0; b < 2; b++)
            {
                tex_alpha = tex[b][0];
                tex_opaque = tex[b][1];
                if (!render(rctx[b], t == T_LOCKED ? locked[b] : board[b], win, w, t, px[b]))
                {
                    printf("%-26s %-7s cannot draw or read %s\n", case_name(w), target_names[t], names[b]);
                    failures++;
                    goto next;
                }
            }
            /* The second shape is the opaque texture, its first texel at (86, 8) */
            if (w == (int)WORKLOADS && t == T_BOARD)
            {
                UBYTE *k = px[B_CGX] + (8 * W + 86) * 4;

                if (k[0] != ((KNOWN >> 16) & 0xFF) || k[1] != ((KNOWN >> 8) & 0xFF) || k[2] != (KNOWN & 0xFF))
                {
                    printf("texel 0xFF112233 came out as %02x%02x%02x\n", k[0], k[1], k[2]);
                    failures++;
                }
            }
            for (i = 0; i < W * H * 4; i++)
            {
                int d = px[0][i] > px[1][i] ? px[0][i] - px[1][i] : px[1][i] - px[0][i];

                if ((i & 3) == 3)
                    continue;   /* alpha: the window has none to speak of */
                if (d > worst)
                    worst = d;
                if (d > 2)
                    over++;
            }
            printf("%-26s %-7s %6d/255 %12lu  %s\n", case_name(w), target_names[t], worst,
                   (unsigned long)over, worst <= 2 ? "ok" : "FAIL");
            failures += worst > 2;
            if (worst > 2 && args[1])
            {
                dump((const char *)args[1], w, t, "cgx", px[B_CGX]);
                dump((const char *)args[1], w, t, "gl", px[B_GL]);
            }
        next:;
        }

    printf("\n%s (%d failure%s)\n", failures ? "FAILED" : "backends agree", failures, failures == 1 ? "" : "s");
    rc = failures ? RETURN_WARN : RETURN_OK;

out:
    for (b = 0; b < 2; b++)
    {
        if (tex[b][0])
            ZuneDestroyTexture(rctx[b], tex[b][0]);
        if (tex[b][1])
            ZuneDestroyTexture(rctx[b], tex[b][1]);
        if (locked[b])
            ZuneDestroyDrawingBoard(rctx[b], locked[b]);
        if (board[b])
            ZuneDestroyDrawingBoard(rctx[b], board[b]);
        if (rctx[b])
            ZuneDestroyRenderContext(rctx[b]);
        FreeVec(px[b]);
    }
    if (win)
        CloseWindow(win);
    if (cover)
        CloseWindow(cover);
    if (CyberGfxBase)
        CloseLibrary(CyberGfxBase);
    if (ZuneGfxBase)
        CloseLibrary(ZuneGfxBase);
    FreeArgs(rda);
    return rc;
}
