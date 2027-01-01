/*
    Copyright (C) 2026, The AROS Development Team. All rights reserved.

    ZuneGfx Library - Sync/Interop Demo

    Tests OpenGL/CyberGfx synchronization and blitting:
    - ZuneSync (FBO -> bitmap)
    - ZuneReload (bitmap -> FBO)
    - ZunePresent
    - ZuneBlit
    - ZuneCapture

    Best tested with OpenGL backend: demo_sync opengl

    Usage: demo_sync [cybergfx|opengl]
*/

#include "demo_common.h"

static void RunSyncDemo(struct DemoContext *ctx)
{
    struct RenderContext *rctx = ctx->rctx;

    ZuneSetFont(rctx, ctx->window->RPort->Font);

    /* Test 1: Pure ZuneGfx rendering + Present */
    ZuneClearDrawingBoard(rctx, ZUNE_COLOR_RGB24(30, 30, 40));
    ZuneDrawTextAt(rctx, 20, 10, "Test 1: ZuneGfx only", 20,
                   ZUNE_TEXTSTYLE(.color = ZUNE_WHITE));

    ZuneDrawRect(rctx, ZUNE_RECT_PTR(50, 30, 100, 80),
                 ZUNE_STYLE(.fill = ZUNE_BRUSH_SOLID(ZUNE_RED),
                            .corner_radius = 15,
                            .flags = ZUNE_SHAPE_ANTIALIAS));
    ZuneDrawRect(rctx, ZUNE_RECT_PTR(170, 30, 100, 80),
                 ZUNE_STYLE(.fill = ZUNE_BRUSH_SOLID(ZUNE_GREEN),
                            .corner_radius = 15,
                            .flags = ZUNE_SHAPE_ANTIALIAS));
    ZuneDrawRect(rctx, ZUNE_RECT_PTR(290, 30, 100, 80),
                 ZUNE_STYLE(.fill = ZUNE_BRUSH_SOLID(ZUNE_BLUE),
                            .corner_radius = 15,
                            .flags = ZUNE_SHAPE_ANTIALIAS));

    DemoPresent(ctx);
    printf("  Test 1 done (pure ZuneGfx). Press ENTER...\n");
    getchar();

    /* Test 2: ZuneSync - copy FBO to bitmap, then CyberGfx draws */
    ZuneClearDrawingBoard(rctx, ZUNE_COLOR_RGB24(30, 30, 40));
    ZuneDrawTextAt(rctx, 20, 10, "Test 2: ZuneSync + CyberGfx", 27,
                   ZUNE_TEXTSTYLE(.color = ZUNE_WHITE));
    ZuneDrawRect(rctx, ZUNE_RECT_PTR(50, 30, 100, 80),
                 ZUNE_STYLE(.fill = ZUNE_BRUSH_SOLID(ZUNE_RED),
                            .corner_radius = 15,
                            .flags = ZUNE_SHAPE_ANTIALIAS));

    printf("  Calling ZuneSync...\n");
    ZuneSync(rctx);

    /* Direct CyberGfx access after sync */
    if (ZuneGetBoardRastPort(ctx->board) && ctx->CyberGfxBase) {
        FillPixelArray(ZuneGetBoardRastPort(ctx->board), 200, 40, 100, 60, 0xFFFFFF00);
        printf("  CyberGfx FillPixelArray done\n");
    }

    /* Reload bitmap back to FBO */
    printf("  Calling ZuneReload...\n");
    ZuneReload(rctx);

    /* More ZuneGfx drawing on top */
    ZuneDrawRect(rctx, ZUNE_RECT_PTR(350, 30, 100, 80),
                 ZUNE_STYLE(.fill = ZUNE_BRUSH_SOLID(ZUNE_CYAN),
                            .corner_radius = 15,
                            .flags = ZUNE_SHAPE_ANTIALIAS));

    DemoPresent(ctx);
    printf("  Test 2 done (Sync+CyberGfx+Reload). Press ENTER...\n");
    getchar();

    /* Test 3: ZuneBlit between DrawingBoards */
    ZuneClearDrawingBoard(rctx, ZUNE_COLOR_RGB24(30, 30, 40));
    ZuneDrawTextAt(rctx, 20, 10, "Test 3: ZuneBlit", 16,
                   ZUNE_TEXTSTYLE(.color = ZUNE_WHITE));

    /* A second context draws the source board; ZuneBlit copies between targets */
    struct RenderContext *src_rctx = ZuneCreateRenderContextForWindow(ctx->window,
                                         ctx->screen->ViewPort.ColorMap, ctx->backend);
    struct DrawingBoard *src_board = src_rctx ?
        ZuneCreateDrawingBoardForRenderContext(src_rctx, 200, 150, 0) : NULL;
    if (src_board) {
        ZuneSetTarget(src_rctx, src_board);
        ZuneSetFont(src_rctx, ctx->window->RPort->Font);
        ZuneClearDrawingBoard(src_rctx, ZUNE_COLOR_ARGB32(255, 60, 60, 100));
        ZuneDrawRect(src_rctx, ZUNE_RECT_PTR(20, 20, 160, 110),
                 ZUNE_STYLE(.fill = ZUNE_BRUSH_SOLID(ZUNE_YELLOW),
                            .corner_radius = 20,
                            .flags = ZUNE_SHAPE_ANTIALIAS));
        ZuneDrawTextAt(src_rctx, 50, 65, "Source", 6,
                   ZUNE_TEXTSTYLE(.color = ZUNE_BLACK));

        /* Blit the source board into the main board */
        ZuneBlit(src_rctx, rctx, 0, 0, 50, 50, 200, 150);

        ZuneDrawTextAt(rctx, 50, 210, "Blitted from source board", 25,
                   ZUNE_TEXTSTYLE(.color = ZUNE_LIGHTGRAY));

        ZuneDestroyDrawingBoard(src_rctx, src_board);
    }
    if (src_rctx)
        ZuneDestroyRenderContext(src_rctx);

    DemoPresent(ctx);
    printf("  Test 3 done (Blit). Press ENTER...\n");
    getchar();

    /* Test 4: ZuneCapture */
    ZuneClearDrawingBoard(rctx, ZUNE_COLOR_RGB24(30, 30, 40));
    ZuneDrawTextAt(rctx, 20, 10, "Test 4: ZuneCapture from window", 31,
                   ZUNE_TEXTSTYLE(.color = ZUNE_WHITE));

    /* Capture a portion of the window's RastPort into the DrawingBoard */
    ZuneCapture(rctx, ctx->window->RPort, 0, 0, 50, 50, 200, 100);
    ZuneDrawTextAt(rctx, 50, 160, "Captured from window RastPort", 29,
                   ZUNE_TEXTSTYLE(.color = ZUNE_LIGHTGRAY));

    DemoPresent(ctx);
    printf("  Test 4 done (Capture). Press ENTER to exit...\n");
    getchar();
}

int main(int argc, char **argv)
{
    struct DemoContext ctx;
    ULONG backend = ParseBackendArg(argc, argv);

    printf("Sync/Interop Demo - %s\n", DemoBackendName(backend));
    printf("=====================================\n\n");

    if (!DemoInit(&ctx, "Sync/Interop Demo", 500, 300, backend, 0))
        return 1;

    RunSyncDemo(&ctx);
    DemoCleanup(&ctx);
    return 0;
}
