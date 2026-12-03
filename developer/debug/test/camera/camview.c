/*
    Copyright (C) 2026, The AROS Development Team. All rights reserved.

    camview: the camera live in a window. The camctrl pipeline runs
    unicam.device frames through isp.device, with exposure, white
    balance, colour, lens shading and focus from the statistics; a
    cgxvideo layer shows the picture.

    Usage: camview [WIDTH=n] [HEIGHT=n] [SENSORWIDTH=n] [SENSORHEIGHT=n]
                   [FRAMES=n] [NOAF] [NOLS]
*/

#include <cybergraphx/cgxvideo.h>
#include <dos/dos.h>
#include <intuition/intuition.h>
#include <proto/cgxvideo.h>
#include <proto/dos.h>
#include <proto/exec.h>
#include <proto/intuition.h>

#include <stdio.h>

#include "pipeline.h"

struct Library *CGXVideoBase;

static struct Pipe pipe;

/* The ISP's planes (height rounded to 16) into the layer's */
static void show(APTR vh, const struct VideoFormat *f, const UBYTE *src)
{
    ULONG bpl = f->bytesperline, h16 = (f->height + 15) & ~15UL, y;
    const UBYTE *su = src + bpl * h16, *sv = su + (bpl / 2) * (h16 / 2);
    UBYTE *base;
    ULONG mod, off1, off2;

    if (!LockVLayer(vh))
        return;
    base = (UBYTE *)GetVLayerAttr(vh, VOA_BaseAddress);
    mod = GetVLayerAttr(vh, VOA_Modulo);
    off1 = GetVLayerAttr(vh, VOA_BaseOffset1);
    off2 = GetVLayerAttr(vh, VOA_BaseOffset2);
    for (y = 0; y < f->height; y++)
        CopyMem((APTR)(src + y * bpl), base + y * mod, f->width);
    for (y = 0; y < f->height / 2; y++)
    {
        CopyMem((APTR)(su + y * (bpl / 2)), base + off1 + y * (mod / 2), f->width / 2);
        CopyMem((APTR)(sv + y * (bpl / 2)), base + off2 + y * (mod / 2), f->width / 2);
    }
    UnlockVLayer(vh);
    SwapVLayerBuffer(vh);
}

int main(void)
{
    IPTR args[7] = { 0 };
    struct RDArgs *rda;
    struct Screen *scr = NULL;
    struct Window *win = NULL;
    APTR vh = NULL;
    ULONG outw = 1152, outh = 648, sw = 2304, sh = 1296, frames = 0, shown = 0, winsig;
    BOOL running = TRUE;
    int rc = RETURN_FAIL;

    if (!(rda = ReadArgs("WIDTH/K/N,HEIGHT/K/N,SENSORWIDTH/K/N,SENSORHEIGHT/K/N,FRAMES/K/N,NOAF/S,NOLS/S", args, NULL)))
    {
        PrintFault(IoErr(), "camview");
        return RETURN_FAIL;
    }
    if (args[0]) outw = *(LONG *)args[0] & ~1UL;
    if (args[1]) outh = *(LONG *)args[1] & ~1UL;
    if (args[2]) sw = *(LONG *)args[2];
    if (args[3]) sh = *(LONG *)args[3];
    if (args[4]) frames = *(LONG *)args[4];

    if (!(CGXVideoBase = OpenLibrary("cgxvideo.library", 50)))
    {
        printf("no cgxvideo.library\n");
        goto out;
    }
    if (!pipe_open(&pipe, !args[5], !args[6]))
    {
        printf("cannot open unicam.device\n");
        goto out;
    }

    /* The window and its layer */
    if (!(scr = LockPubScreen(NULL)))
        goto out;
    win = OpenWindowTags(NULL, WA_PubScreen, (IPTR)scr, WA_Left, 40, WA_Top, 40,
                         WA_InnerWidth, outw, WA_InnerHeight, outh, WA_Title, (IPTR)"camview",
                         WA_DragBar, TRUE, WA_DepthGadget, TRUE, WA_CloseGadget, TRUE,
                         WA_IDCMP, IDCMP_CLOSEWINDOW, WA_Activate, TRUE, TAG_DONE);
    if (!win)
        goto out;
    {
        struct TagItem tags[] =
        {
            { VOA_SrcType,   SRCFMT_YCbCr420 },
            { VOA_SrcWidth,  outw            },
            { VOA_SrcHeight, outh            },
            /* drawn in the back buffer, shown at a vertical blank */
            { VOA_DoubleBuffer, TRUE         },
            { TAG_DONE,      0               }
        };

        if (!(vh = CreateVLayerHandleTagList(scr, tags)) || AttachVLayerTagList(vh, win, NULL))
        {
            printf("no video layer\n");
            goto out;
        }
    }

    if (!pipe_start(&pipe, sw, sh, outw, outh, VIDEO_PIX_FMT_YUV420, FALSE))
    {
        printf("the camera would not start\n");
        goto out;
    }
    printf("sensor %lux%lu %.4s, shown %lux%lu; close the window to stop\n",
           (unsigned long)pipe.rawfmt.width, (unsigned long)pipe.rawfmt.height,
           (char *)&pipe.rawfmt.pixelformat, (unsigned long)pipe.capfmt.width,
           (unsigned long)pipe.capfmt.height);

    winsig = 1UL << win->UserPort->mp_SigBit;
    while (running)
    {
        struct IntuiMessage *im;
        ULONG sigs = Wait((1UL << pipe.port->mp_SigBit) | winsig | SIGBREAKF_CTRL_C);

        if (sigs & SIGBREAKF_CTRL_C)
            running = FALSE;
        while ((im = (struct IntuiMessage *)GetMsg(win->UserPort)))
        {
            if (im->Class == IDCMP_CLOSEWINDOW)
                running = FALSE;
            ReplyMsg((struct Message *)im);
        }
        if (pipe_handle(&pipe))
        {
            const struct CamCtrlOut *co = &pipe.co;

            show(vh, &pipe.capfmt, pipe.ready->vb.data);
            if (frames && (++shown >= frames))
                running = FALSE;
            if (!(pipe.frames % 60))
                printf("frame %lu: %ld K, %ld lux, wb R %ld B %ld, exposure %ld lines, "
                       "gain %ld, dgain %ld, lens %ld\n", (unsigned long)pipe.frames, (long)co->ct,
                       (long)co->lux, (long)co->rgain, (long)co->bgain, (long)co->exposure,
                       (long)co->again, (long)co->dgain, (long)co->lens);
        }
    }
    rc = RETURN_OK;

out:
    pipe_close(&pipe);
    if (vh)
    {
        DetachVLayer(vh);
        DeleteVLayerHandle(vh);
    }
    if (win)
        CloseWindow(win);
    if (scr)
        UnlockPubScreen(NULL, scr);
    if (CGXVideoBase)
        CloseLibrary(CGXVideoBase);
    FreeArgs(rda);
    return rc;
}
