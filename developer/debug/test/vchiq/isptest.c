/*
    Copyright (C) 2026, The AROS Development Team. All rights reserved.

    isptest: one packed 10-bit Bayer frame through the VideoCore ISP
    (ril.isp) to I420, with buffers sent the ordinary way (VCHIQ bulk,
    not zero-copy). The ISP gets a fixed black level, white balance
    gains and a gamma curve (bcm2835-isp-spec.md 3).

    isptest [IN=file] [OUT=file] [WIDTH=n] [HEIGHT=n] [STRIDE=n]
            [BAYER=BGGR|GBRG|GRBG|RGGB] [RGAIN=n] [BGAIN=n]   (gains x1000)

    The defaults match camstream's 2304x1296 BGGR frames in RAM:cam.raw.
*/

#include <dos/dos.h>
#include <exec/memory.h>
#include <proto/dos.h>
#include <proto/exec.h>

#include <hardware/vcmmal.h>

#include <math.h>
#include <stdio.h>
#include <string.h>

#define SIGF_CB         SIGBREAKF_CTRL_F
#define TIMEOUT_TICKS   (10 * TICKS_PER_SECOND)

/* Camera group parameters (userland mmal_parameters_camera.h) */
#define PARAM_CUSTOM_AWB_GAINS  0x10044
#define PARAM_BLACK_LEVEL       0x10053
#define PARAM_DIGITAL_GAIN      0x1005A
#define PARAM_GAMMA             0x1005F

#define COLOR_SPACE_JPEG_JFIF   MMAL_FOURCC('Y','J','F','I')
#define GAMMA_PTS               33

static struct Task *main_task;
static volatile struct VCMMALBuffer *back_in, *back_out;
static volatile ULONG error_event;

static void buffer_cb(struct VCMMALPort *port, struct VCMMALBuffer *buf)
{
    if (port->type == MMAL_PORT_TYPE_INPUT)
        back_in = buf;
    else
        back_out = buf;
    Signal(main_task, SIGF_CB);
}

static void event_cb(struct VCMMALPort *port, ULONG cmd, const UBYTE *data, ULONG length)
{
    if (cmd == MMAL_EVENT_ERROR)
        error_event = (length >= 4) ? *(const ULONG *)data : (ULONG)-1;
    Signal(main_task, SIGF_CB);
}

static ULONG max2(ULONG a, ULONG b)
{
    return (a > b) ? a : b;
}

static void set_param(struct VCMMALPort *p, const char *name, ULONG id, const void *v, ULONG size)
{
    LONG st = VCMMAL_PortParameterSet(p, id, v, size);

    printf("%s: %ld\n", name, (long)st);
}

int main(void)
{
    IPTR args[8] = { 0 };
    struct RDArgs *rda;
    struct VCMMAL *mmal = NULL;
    struct VCMMALComponent *comp = NULL;
    struct VCMMALPort *in, *out;
    struct VCMMALBuffer bin, bout;
    const char *infile = "RAM:cam.raw", *outfile = "RAM:cam.yuv";
    ULONG width = 2304, height = 1296, stride = 2880, rgain = 1800, bgain = 2000;
    ULONG encoding = MMAL_FOURCC('p','B','A','A'), outsize, insize, idle = 0, i;
    LONG st, len;
    BPTR fh;
    int rc = RETURN_FAIL;

    if (!(rda = ReadArgs("IN/K,OUT/K,WIDTH/K/N,HEIGHT/K/N,STRIDE/K/N,BAYER/K,RGAIN/K/N,BGAIN/K/N", args, NULL)))
    {
        PrintFault(IoErr(), "isptest");
        return RETURN_FAIL;
    }
    if (args[0]) infile = (const char *)args[0];
    if (args[1]) outfile = (const char *)args[1];
    if (args[2]) width = *(LONG *)args[2];
    if (args[3]) height = *(LONG *)args[3];
    stride = args[4] ? *(LONG *)args[4] : ((width * 5 / 4 + 31) & ~31UL);
    if (args[5])
    {
        const char *b = (const char *)args[5];

        encoding = !strcmp(b, "RGGB") ? MMAL_FOURCC('p','R','A','A')
                 : !strcmp(b, "GRBG") ? MMAL_FOURCC('p','g','A','A')
                 : !strcmp(b, "GBRG") ? MMAL_FOURCC('p','G','A','A') : encoding;
    }
    if (args[6]) rgain = *(LONG *)args[6];
    if (args[7]) bgain = *(LONG *)args[7];
    main_task = FindTask(NULL);
    memset(&bin, 0, sizeof(bin));
    memset(&bout, 0, sizeof(bout));

    /* The frame */
    insize = stride * height;
    if (!(bin.data = AllocVec(insize + 4, MEMF_ANY)) || !(fh = Open(infile, MODE_OLDFILE)))
    {
        printf("FAIL: cannot read %s\n", infile);
        goto out;
    }
    len = Read(fh, bin.data, insize);
    Close(fh);
    if (len != (LONG)insize)
    {
        printf("FAIL: %s has %ld bytes, %lu wanted\n", infile, (long)len, (unsigned long)insize);
        goto out;
    }

    if (!(mmal = VCMMAL_Open()))
    {
        printf("FAIL: VCMMAL_Open\n");
        goto out;
    }
    st = VCMMAL_ComponentCreate(mmal, "ril.isp", &comp);
    printf("create ril.isp: %ld\n", (long)st);
    if (st != MMAL_SUCCESS)
        goto out;
    printf("ports: %lu in, %lu out\n", (unsigned long)comp->input_num, (unsigned long)comp->output_num);
    comp->event_cb = event_cb;
    in = &comp->input[0];
    out = &comp->output[0];

    /* Input: the width the firmware gets is the stride in pixels */
    in->format.type = MMAL_ES_TYPE_VIDEO;
    in->format.encoding = encoding;
    in->es.video.width = stride * 8 / 10;
    in->es.video.height = height;
    in->es.video.crop.x = in->es.video.crop.y = 0;
    in->es.video.crop.width = width;
    in->es.video.crop.height = height;
    in->es.video.color_space = MMAL_COLOR_SPACE_UNKNOWN;
    in->port.buffer_num = max2(in->port.buffer_num_min, 1);
    in->port.buffer_size = max2(in->port.buffer_size_min, insize);
    st = VCMMAL_PortFormatCommit(in);
    printf("input commit: %ld, bufs %lu x %lu (min %lu)\n", (long)st, (unsigned long)in->port.buffer_num,
           (unsigned long)in->port.buffer_size, (unsigned long)in->port.buffer_size_min);
    if (st != MMAL_SUCCESS)
        goto out;

    /* Output 0: I420, full range */
    out->format.type = MMAL_ES_TYPE_VIDEO;
    out->format.encoding = MMAL_ENCODING_I420;
    out->es.video.width = (width + 63) & ~63UL;
    out->es.video.height = (height + 15) & ~15UL;
    out->es.video.crop.x = out->es.video.crop.y = 0;
    out->es.video.crop.width = width;
    out->es.video.crop.height = height;
    out->es.video.color_space = COLOR_SPACE_JPEG_JFIF;
    outsize = out->es.video.width * out->es.video.height * 3 / 2;
    out->port.buffer_num = max2(out->port.buffer_num_min, 1);
    out->port.buffer_size = max2(out->port.buffer_size_min, outsize);
    st = VCMMAL_PortFormatCommit(out);
    printf("output commit: %ld, %lux%lu, bufs %lu x %lu (min %lu)\n", (long)st,
           (unsigned long)out->es.video.width, (unsigned long)out->es.video.height,
           (unsigned long)out->port.buffer_num, (unsigned long)out->port.buffer_size,
           (unsigned long)out->port.buffer_size_min);
    if (st != MMAL_SUCCESS)
        goto out;
    outsize = out->port.buffer_size;
    if (!(bout.data = AllocVec(outsize + 4, MEMF_ANY | MEMF_CLEAR)))
        goto out;

    /* Fixed processing: black level 64 of 1023, white balance, gamma 1/2.2 */
    {
        struct { ULONG enable; UWORD r, g, b, pad; } black = { 1, 4096, 4096, 4096, 0 };
        struct { MMAL_RATIONAL_T r, b; } awb = { { rgain, 1000 }, { bgain, 1000 } };
        MMAL_RATIONAL_T dgain = { 1000, 1000 };
        struct { ULONG enable; UWORD x[GAMMA_PTS], y[GAMMA_PTS]; } gamma;

        gamma.enable = 1;
        for (i = 0; i < GAMMA_PTS; i++)
        {
            ULONG x = (i == GAMMA_PTS - 1) ? 65535 : i * 2048;

            gamma.x[i] = x;
            gamma.y[i] = (UWORD)(65535.0 * pow(x / 65535.0, 1 / 2.2) + 0.5);
        }
        set_param(in, "black level", PARAM_BLACK_LEVEL, &black, sizeof(black));
        set_param(in, "awb gains", PARAM_CUSTOM_AWB_GAINS, &awb, sizeof(awb));
        set_param(in, "digital gain", PARAM_DIGITAL_GAIN, &dgain, sizeof(dgain));
        set_param(in, "gamma", PARAM_GAMMA, &gamma, sizeof(gamma));
    }

    st = VCMMAL_PortEnable(&comp->control, NULL);
    printf("control enable: %ld\n", (long)st);
    st = VCMMAL_PortEnable(in, buffer_cb);
    printf("input enable: %ld\n", (long)st);
    st = VCMMAL_PortEnable(out, buffer_cb);
    printf("output enable: %ld\n", (long)st);
    st = VCMMAL_ComponentEnable(comp);
    printf("component enable: %ld\n", (long)st);
    if (st != MMAL_SUCCESS)
        goto disable;

    bout.alloc_size = outsize;
    st = VCMMAL_SendBuffer(out, &bout);
    printf("output buffer sent: %ld\n", (long)st);
    bin.alloc_size = insize;
    bin.length = insize;
    bin.flags = MMAL_BUFFER_HEADER_FLAG_FRAME_END;
    bin.pts = 0;
    bin.dts = MMAL_TIME_UNKNOWN;
    st = VCMMAL_SendBuffer(in, &bin);
    printf("input buffer sent: %ld\n", (long)st);

    while (!back_out && !error_event && (idle < TIMEOUT_TICKS))
    {
        if (SetSignal(0, SIGF_CB) & SIGF_CB)
            continue;
        Delay(1);
        idle++;
    }
    if (error_event)
        printf("FAIL: error event %lu\n", (unsigned long)error_event);
    else if (!back_out)
        printf("FAIL: no output within %lu s (input %s)\n", (unsigned long)(TIMEOUT_TICKS / TICKS_PER_SECOND),
               back_in ? "returned" : "not returned");
    else
    {
        printf("output: %lu bytes, flags 0x%lx\n", (unsigned long)bout.length, (unsigned long)bout.flags);
        if ((fh = Open(outfile, MODE_NEWFILE)))
        {
            Write(fh, bout.data + bout.offset, bout.length);
            Close(fh);
            printf("%s: I420 %lux%lu (planes %lux%lu)\n", outfile, (unsigned long)width, (unsigned long)height,
                   (unsigned long)out->es.video.width, (unsigned long)out->es.video.height);
            rc = RETURN_OK;
        }
    }

disable:
    VCMMAL_PortDisable(out);
    VCMMAL_PortDisable(in);
    VCMMAL_PortDisable(&comp->control);
    VCMMAL_ComponentDisable(comp);
out:
    if (comp)
        VCMMAL_ComponentDestroy(comp);
    if (mmal)
        VCMMAL_Close(mmal);
    FreeVec(bin.data);
    FreeVec(bout.data);
    FreeArgs(rda);
    return rc;
}
