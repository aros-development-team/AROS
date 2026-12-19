/*
    Copyright (C) 2026, The AROS Development Team. All rights reserved.
*/
/* Adapted from the MIT Guigfx.mcc tests (workbench/classes/zune/guigfx/LICENSE).
 * Run on a truecolour screen. Check the pixels of a two-plane bitmap
 * with two palettes, both before and after a resize, and an Intuition Image.
 * The program makes all three pictures in memory. */
#include <dos/dos.h>
#include <exec/memory.h>
#include <libraries/mui.h>
#include <graphics/gfx.h>
#include <intuition/intuition.h>
#include <clib/alib_protos.h>
#include <proto/exec.h>
#include <proto/dos.h>
#include <proto/intuition.h>
#include <proto/graphics.h>
#include <proto/cybergraphics.h>
#include <proto/muimaster.h>
#include <mui/Guigfx_mcc.h>
#include <stdio.h>
#include <string.h>
#include <stdlib.h>

static Object *app, *win, *pic;
static int failures;

static void check(int ok, const char *what)
{
    printf("  %s: %s\n", ok ? "ok" : "WRONG", what);
    if (!ok) failures++;
}

static void pump(int ticks)
{
    while (ticks-- > 0) {
        ULONG sigs = 0;
        while (DoMethod(app, MUIM_Application_NewInput, (IPTR)&sigs) != 0)
            ;
        Delay(1);
    }
}

static int open_window(Object *image)
{
    pic = image;
    if (!image) { check(0, "Guigfx object created"); return 0; }
    check(1, "Guigfx object created");
    app = ApplicationObject,
        MUIA_Application_Title, (IPTR)"guigfxtest",
        MUIA_Application_Base, (IPTR)"GUIGFXTEST",
        SubWindow, (IPTR)(win = WindowObject,
            MUIA_Window_Title, (IPTR)"guigfxtest",
            MUIA_Window_LeftEdge, 40, MUIA_Window_TopEdge, 60,
            MUIA_Window_Width, 260, MUIA_Window_Height, 220,
            WindowContents, (IPTR)(VGroup, Child, (IPTR)image, End),
        End),
    End;
    if (!app) { check(0, "application created"); return 0; }
    set(win, MUIA_Window_Open, TRUE);
    IPTR isopen = 0;
    get(win, MUIA_Window_Open, &isopen);
    check(isopen != 0, "window opened");
    pump(25);
    return isopen != 0;
}

static void close_window(void)
{
    if (app) { set(win, MUIA_Window_Open, FALSE); MUI_DisposeObject(app); }
    app = NULL;
}

static int near_colour(ULONG c, ULONG want)
{
    int i;
    for (i = 0; i < 24; i += 8)
        if (labs((long)((c >> i) & 255) - (long)((want >> i) & 255)) > 40) return 0;
    return 1;
}

static ULONG pixel_of(Object *o, LONG x, LONG y)
{
    return ReadRGBPixel(_rp(o), _mleft(o) + x, _mtop(o) + y) & 0xffffff;
}

/* Where a w:h picture lies in object o when fitted with its proportions. */
static void fitted(Object *o, int w, int h, int *px, int *py, int *pw, int *ph)
{
    int mw = _mwidth(o), mh = _mheight(o);
    *pw = mw; *ph = mw * h / w;
    if (*ph > mh) { *ph = mh; *pw = mh * w / h; }
    *px = (mw - *pw) / 2; *py = (mh - *ph) / 2;
}

static void check_quarters(const char *when, int w, int h, const ULONG *want)
{
    Object *o = pic;
    int px, py, pw, ph, i;
    char text[200];
    fitted(o, w, h, &px, &py, &pw, &ph);
    printf("  %s: object %dx%d, picture expected %dx%d at %d,%d\n", when, (int)_mwidth(o), (int)_mheight(o), pw, ph, px, py);
    for (i = 0; i < 4; i++) {
        int x = px + pw * ((i & 1) ? 3 : 1) / 4, y = py + ph * ((i & 2) ? 3 : 1) / 4;
        ULONG c = pixel_of(o, x, y);
        snprintf(text, sizeof text, "%s quarter %d at %d,%d is %06lx (expected %06lx)", when, i, x, y,
                 (unsigned long)c, (unsigned long)want[i]);
        check(near_colour(c, want[i]), text);
    }
    if (py > 8) {
        ULONG c = pixel_of(o, pw / 4 + px, py / 2);
        snprintf(text, sizeof text, "%s: no picture above it (%06lx)", when, (unsigned long)c);
        check(!near_colour(c, want[0]), text);
    }
}

static const ULONG quad[4] = { 0xff0000, 0x00ff00, 0x0000ff, 0xffffff };
static void resize(int w, int h)
{
    IPTR v = 0;
    struct Window *iw;
    get(win, MUIA_Window_Window, &v);
    iw = (struct Window *)v;
    if (iw) ChangeWindowBox(iw, iw->LeftEdge, iw->TopEdge, w, h);
    pump(40);
}

static void t_bitmap(int grey)
{
    static ULONG palette[12] = { 0xffffffff, 0, 0,  0, 0xffffffff, 0,  0, 0, 0xffffffff,
                                 0xffffffff, 0xffffffff, 0xffffffff };
    static const ULONG greys[4] = { 0x000000, 0x3f3f3f, 0x7f7f7f, 0xbfbfbf };
    struct MUIP_Guigfx_BitMapInfo info;
    struct BitMap *bm = AllocBitMap(96, 48, 2, BMF_CLEAR, NULL);
    struct RastPort rp;
    int i;
    if (!bm) { check(0, "bitmap allocated"); return; }
    InitRastPort(&rp);
    rp.BitMap = bm;
    for (i = 0; i < 4; i++) {
        SetAPen(&rp, i);
        RectFill(&rp, (i & 1) * 48, (i >> 1) * 24, (i & 1) * 48 + 47, (i >> 1) * 24 + 23);
    }
    memset(&info, 0, sizeof info);
    info.Version = NEWIMAGE_BITMAPINFO_VERSION;
    info.Bitmap = bm;
    info.ColorTable = grey ? (ULONG *)(IPTR)MUIV_Guigfx_GreyPalette : palette;
    if (open_window(GuigfxObject,
            MUIA_Guigfx_BitmapInfo, (IPTR)&info,
            MUIA_Guigfx_Quality, MUIV_Guigfx_Quality_Best,
            MUIA_Guigfx_ScaleMode, NISMF_SCALEFREE | NISMF_KEEPASPECT_PICTURE,
        End)) {
        check_quarters(grey ? "grey bitmap" : "bitmap", 96, 48, grey ? greys : quad);
        resize(420, 320);
        check_quarters("larger", 96, 48, grey ? greys : quad);
    }
    close_window();
    FreeBitMap(bm);
}

/* 32x16, depth 2: pens 0..3 in quarters, as Intuition image data */
static UWORD image_data[2 * 16 * 2];

static void t_image(void)
{
    static ULONG palette[12] = { 0xffffffff, 0, 0,  0, 0xffffffff, 0,  0, 0, 0xffffffff,
                                 0xffffffff, 0xffffffff, 0xffffffff };
    struct Image img;
    struct MUIP_Guigfx_ImageInfo info;
    int y;
    for (y = 0; y < 16; y++) {
        /* plane 0: right half; plane 1: bottom half */
        image_data[y * 2] = 0x0000; image_data[y * 2 + 1] = 0xffff;
        image_data[32 + y * 2] = image_data[32 + y * 2 + 1] = y >= 8 ? 0xffff : 0;
    }
    memset(&img, 0, sizeof img);
    img.Width = 32; img.Height = 16; img.Depth = 2;
    img.ImageData = image_data;
    img.PlanePick = 3;
    memset(&info, 0, sizeof info);
    info.Version = NEWIMAGE_IMAGEINFO_VERSION;
    info.Image = &img;
    info.ColorTable = palette;
    if (open_window(GuigfxObject,
            MUIA_Guigfx_ImageInfo, (IPTR)&info,
            MUIA_Guigfx_ScaleMode, NISMF_SCALEFREE | NISMF_KEEPASPECT_PICTURE,
        End))
        check_quarters("image", 32, 16, quad);
    close_window();
}

int main(void)
{
    t_bitmap(0);
    t_bitmap(1);
    t_image();
    puts(failures ? "FAIL Guigfx" : "PASS Guigfx");
    return failures ? RETURN_ERROR : RETURN_OK;
}
