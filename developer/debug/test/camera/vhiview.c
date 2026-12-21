/*
    Copyright (C) 2026, The AROS Development Team. All rights reserved.

    vhiview: a VHI driver's pictures live in a window, with the frame rate
    and the CPU time it costs. Works with any VHI driver; the mode list and
    MODE/INTERVAL use uvc.class's extensions.

    Usage: vhiview [LIB=name] [WIDTH=n] [HEIGHT=n] [MODE=n] [INTERVAL=n]
                   [FRAMES=n] [LIST] [NOWINDOW]
    LIB defaults to uvc0.vhi. INTERVAL is in 100 ns units. FRAMES=0 runs
    until the window is closed or Ctrl-C.
*/

#include <cybergraphx/cybergraphics.h>
#include <devices/timer.h>
#include <devices/uvc_capture.h>
#include <dos/dos.h>
#include <exec/memory.h>
#include <intuition/intuition.h>
#include <resources/task.h>
#include <vhi/vhi.h>
#include <proto/cybergraphics.h>
#include <proto/dos.h>
#include <proto/exec.h>
#include <proto/intuition.h>
#include <proto/task.h>
#include <proto/timer.h>
#include <proto/vhi.h>

#include <stdio.h>

struct Library *VHIBase;
struct Device *TimerBase;
APTR TaskResBase;

static const char version[] __attribute__((used)) = "$VER: vhiview 1.0 (27.11.2026)";

#define TEMPLATE "LIB/K,WIDTH/K/N,HEIGHT/K/N,MODE/K/N,INTERVAL/K/N,FRAMES/K/N,LIST/S,NOWINDOW/S"
enum { ARG_LIB, ARG_WIDTH, ARG_HEIGHT, ARG_MODE, ARG_INTERVAL, ARG_FRAMES, ARG_LIST, ARG_NOWINDOW, ARG_COUNT };

static double now_ms(void)
{
    struct EClockVal ev;
    ULONG freq = ReadEClock(&ev);

    return ((double)ev.ev_hi * 4294967296.0 + ev.ev_lo) * 1000.0 / freq;
}

/* CPU time of a task in ms; the stream process may be gone, then 0 */
static double cpu_ms(struct Task *task)
{
    struct timeval tv = { 0, 0 };
    struct TagItem tags[] = { { TaskTag_CPUTime, (IPTR)&tv }, { TAG_DONE, 0 } };

    if (TaskResBase && task)
        QueryTaskTagList(task, tags);
    return tv.tv_secs * 1000.0 + tv.tv_micro / 1000.0;
}

static double stream_cpu_ms(void)
{
    double ms;

    Forbid();
    ms = cpu_ms(FindTask("uvc.class stream"));
    Permit();
    return ms;
}

static const char *format_name(ULONG f)
{
    switch (f)
    {
        case UVC_MODE_YUY2:   return "YUY2";
        case UVC_MODE_MJPEG:  return "MJPEG";
        case UVC_MODE_GRAY8:  return "GRAY8";
        case UVC_MODE_GRAY16: return "GRAY16";
    }
    return "?";
}

static void list_modes(APTR vh)
{
    ULONG err = 0, i, n;
    struct vhi_size sz = { 0 };
    STRPTR s;

    if ((s = (STRPTR)vhi_api(VHI_METHOD_GET, VHI_CARD_NAME, NULL, &err, vh)))
        printf("card:   %s\n", s);
    if ((s = (STRPTR)vhi_api(VHI_METHOD_GET, VHI_CARD_MANUFACTURER, NULL, &err, vh)))
        printf("maker:  %s\n", s);
    err = 0;
    vhi_api(VHI_METHOD_GET, VHI_MAXIMUM_SIZE, &sz, &err, vh);
    if (!err)
        printf("max:    %lux%lu%s\n", (unsigned long)sz.max_width, (unsigned long)sz.max_height,
               sz.fixed ? " (fixed)" : "");

    err = 0;
    n = vhi_api(VHI_METHOD_GET, VHI_UVC_MODECOUNT, NULL, &err, vh);
    if (err)
    {
        printf("no mode list (not a uvc.class driver)\n");
        return;
    }
    for (i = 0; i < n; i++)
    {
        struct VHIUVCModeQuery mq = { sizeof(mq), i };
        struct VHIUVCRateQuery rq = { sizeof(rq), i };
        ULONG j;

        err = 0;
        if (!vhi_api(VHI_METHOD_GET, VHI_UVC_MODEINFO, &mq, &err, vh))
            continue;
        printf("mode %2lu: %4lux%-4lu %-6s default %5.1f fps, frame <= %lu bytes, rates",
               (unsigned long)i, (unsigned long)mq.mode.width, (unsigned long)mq.mode.height,
               format_name(mq.mode.pixel_format),
               mq.mode.default_interval ? 1e7 / mq.mode.default_interval : 0.0,
               (unsigned long)mq.mode.max_frame_bytes);
        err = 0;
        if (vhi_api(VHI_METHOD_GET, VHI_UVC_RATES, &rq, &err, vh))
        {
            if (!rq.rates.count)
                printf(" %.1f..%.1f", 1e7 / rq.rates.maximum, 1e7 / rq.rates.minimum);
            for (j = 0; j < rq.rates.count && j < UVC_MAX_INTERVALS; j++)
                printf(" %.1f", 1e7 / rq.rates.intervals[j]);
        }
        printf("\n");
    }
}

int main(void)
{
    IPTR args[ARG_COUNT] = { 0 };
    struct RDArgs *rda;
    struct MsgPort *tport = NULL;
    struct timerequest *treq = NULL;
    struct Window *win = NULL;
    APTR vh = NULL;
    const char *lib = "uvc0.vhi";
    ULONG frames = 300, got = 0, empty = 0, err;
    double t0 = 0, grab = 0, grabmax = 0, show = 0, cpu0 = 0, scpu0 = 0;
    struct Task *me = FindTask(NULL);
    int rc = RETURN_FAIL;

    if (!(rda = ReadArgs(TEMPLATE, args, NULL)))
    {
        PrintFault(IoErr(), "vhiview");
        return RETURN_FAIL;
    }
    if (args[ARG_LIB]) lib = (const char *)args[ARG_LIB];
    if (args[ARG_FRAMES]) frames = *(LONG *)args[ARG_FRAMES];

    tport = CreateMsgPort();
    treq = tport ? (struct timerequest *)CreateIORequest(tport, sizeof(*treq)) : NULL;
    if (!treq || OpenDevice(TIMERNAME, UNIT_ECLOCK, (struct IORequest *)treq, 0))
    {
        printf("cannot open timer.device\n");
        if (treq)
            DeleteIORequest((struct IORequest *)treq);
        treq = NULL;
        goto out;
    }
    TimerBase = treq->tr_node.io_Device;
    TaskResBase = OpenResource("task.resource");

    if (!(VHIBase = OpenLibrary(lib, 0)))
    {
        printf("cannot open %s\n", lib);
        goto out;
    }
    err = 0;
    if (!(vh = (APTR)vhi_api(VHI_METHOD_OPEN, 0, NULL, &err, NULL)))
    {
        printf("%s: open failed, VHI error %lu\n", lib, (unsigned long)err);
        goto out;
    }

    if (args[ARG_LIST])
    {
        list_modes(vh);
        rc = RETURN_OK;
        goto out;
    }
    err = 0;
    if (args[ARG_MODE])
        vhi_api(VHI_METHOD_SET, VHI_UVC_MODE, (APTR)(IPTR)*(LONG *)args[ARG_MODE], &err, vh);
    if (!err && args[ARG_INTERVAL])
        vhi_api(VHI_METHOD_SET, VHI_UVC_INTERVAL, (APTR)(IPTR)*(LONG *)args[ARG_INTERVAL], &err, vh);
    if (err)
    {
        printf("MODE/INTERVAL refused, VHI error %lu\n", (unsigned long)err);
        goto out;
    }

    rc = RETURN_OK;
    while (!frames || got < frames)
    {
        struct vhi_digitize dig = { { 0 } };
        struct vhi_image *img;
        double t;

        if (SetSignal(0, 0) & SIGBREAKF_CTRL_C)
            break;
        if (win)
        {
            struct IntuiMessage *im;
            BOOL quit = FALSE;

            while ((im = (struct IntuiMessage *)GetMsg(win->UserPort)))
            {
                quit |= im->Class == IDCMP_CLOSEWINDOW;
                ReplyMsg((struct Message *)im);
            }
            if (quit)
                break;
        }

        if (args[ARG_WIDTH]) dig.dim.dst_width = *(LONG *)args[ARG_WIDTH];
        if (args[ARG_HEIGHT]) dig.dim.dst_height = *(LONG *)args[ARG_HEIGHT];
        err = 0;
        t = now_ms();
        img = (struct vhi_image *)vhi_api(VHI_METHOD_PERFORM, VHI_DIGITIZE_PICTURE, &dig, &err, vh);
        t = now_ms() - t;
        if (!img)
        {
            printf("no picture, VHI error %lu\n", (unsigned long)err);
            if (err == VHI_ERR_NO_HARDWARE || ++empty == 3)
            {
                rc = RETURN_WARN;
                break;
            }
            continue;
        }
        empty = 0;

        /* the first picture starts the stream; time from the second */
        if (!got)
        {
            printf("%s: %lux%lu, type %lu, first picture after %.0f ms\n", lib,
                   (unsigned long)img->width, (unsigned long)img->height, (unsigned long)img->type, t);
            if (img->type != VHI_RGB_24)
                printf("only RGB24 is shown\n");
            if (!args[ARG_NOWINDOW])
                win = OpenWindowTags(NULL, WA_Left, 40, WA_Top, 40,
                                     WA_InnerWidth, img->width, WA_InnerHeight, img->height,
                                     WA_Title, (IPTR)lib, WA_DragBar, TRUE, WA_DepthGadget, TRUE,
                                     WA_CloseGadget, TRUE, WA_GimmeZeroZero, TRUE,
                                     WA_IDCMP, IDCMP_CLOSEWINDOW, WA_Activate, TRUE, TAG_DONE);
            t0 = now_ms();
            cpu0 = cpu_ms(me);
            scpu0 = stream_cpu_ms();
        }
        else
        {
            grab += t;
            if (t > grabmax) grabmax = t;
        }
        if (win && img->type == VHI_RGB_24)
        {
            t = now_ms();
            WritePixelArray(img->chunky, 0, 0, img->width * 3, win->RPort, 0, 0,
                            img->width, img->height, RECTFMT_RGB);
            show += now_ms() - t;
        }
        FreeVec(img->chunky);
        FreeVec(img);
        got++;
    }

    if (got > 1)
    {
        double ms = now_ms() - t0, n = got - 1;

        printf("%lu pictures in %.0f ms: %.1f fps\n", (unsigned long)(got - 1), ms, n * 1000.0 / ms);
        printf("digitize %.1f ms average, %.1f ms longest; display %.1f ms average\n",
               grab / n, grabmax, show / n);
        printf("CPU: vhiview %.0f%%, uvc.class stream %.0f%% (of one core)\n",
               (cpu_ms(me) - cpu0) * 100.0 / ms, (stream_cpu_ms() - scpu0) * 100.0 / ms);
    }

out:
    if (win)
        CloseWindow(win);
    if (vh)
        vhi_api(VHI_METHOD_CLOSE, 0, NULL, &err, vh);
    if (VHIBase)
        CloseLibrary(VHIBase);
    if (treq)
    {
        CloseDevice((struct IORequest *)treq);
        DeleteIORequest((struct IORequest *)treq);
    }
    DeleteMsgPort(tport);
    FreeArgs(rda);
    return rc;
}
