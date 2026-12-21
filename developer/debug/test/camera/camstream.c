/*
    Copyright (C) 2026, The AROS Development Team. All rights reserved.

    camstream: stream frames from unicam.device through <hardware/bcm2708_video.h>
    and save the last one. Prints the format, the frame rate and any gap
    in the sequence or the timestamps. The saved file is packed 10-bit
    Bayer.

    Usage: camstream [WIDTH=n] [HEIGHT=n] [FRAMES=n] [FILE=path]
                     [EXPOSURE=lines] [GAIN=code] [TEST=n] [FOCUS=n]
*/

#include <hardware/bcm2708_video.h>
#include <dos/dos.h>
#include <exec/memory.h>
#include <proto/dos.h>
#include <proto/exec.h>

#include <stdio.h>
#include <string.h>

#define NBUF 4

static BYTE do_cmd(struct IOStdReq *io, UWORD cmd, APTR data, ULONG len)
{
    io->io_Command = cmd;
    io->io_Data = data;
    io->io_Length = len;
    io->io_Flags = 0;
    return DoIO((struct IORequest *)io);
}

static void set_ctrl(struct IOStdReq *io, const char *name, ULONG id, IPTR *arg)
{
    struct VideoControl c = { id, 0 };

    if (!arg)
        return;
    c.value = *(LONG *)arg;
    if (do_cmd(io, VCMD_S_CTRL, &c, sizeof(c)))
        printf("%s: not set\n", name);
    else
    {
        do_cmd(io, VCMD_G_CTRL, &c, sizeof(c));
        printf("%s = %ld\n", name, (long)c.value);
    }
}

int main(void)
{
    IPTR args[8] = { 0 };
    struct RDArgs *rda;
    struct MsgPort *port = NULL;
    struct IOStdReq *ctl = NULL, *io[NBUF] = { NULL };
    struct VideoBuffer vb[NBUF];
    APTR mem[NBUF] = { NULL };
    struct VideoCapability cap;
    struct VideoFormat fmt;
    struct VideoRequestBuffers req;
    ULONG frames = 60, got = 0, lastseq = ~0U, gaps = 0, i, memsize = 0, outstanding = 0;
    UQUAD first = 0, lastts = 0;
    const char *file = "RAM:cam.raw";
    BOOL open = FALSE, streaming = FALSE;
    int rc = RETURN_FAIL;

    rda = ReadArgs("WIDTH/K/N,HEIGHT/K/N,FRAMES/K/N,FILE/K,EXPOSURE/K/N,GAIN/K/N,TEST/K/N,FOCUS/K/N", args, NULL);
    if (!rda)
    {
        PrintFault(IoErr(), "camstream");
        return RETURN_FAIL;
    }
    if (args[2]) frames = *(LONG *)args[2];
    if (args[3]) file = (const char *)args[3];

    if (!(port = CreateMsgPort()) || !(ctl = CreateIORequest(port, sizeof(*ctl))))
        goto out;
    if (OpenDevice("unicam.device", 0, (struct IORequest *)ctl, 0))
    {
        printf("cannot open unicam.device (no camera found?)\n");
        goto out;
    }
    open = TRUE;

    do_cmd(ctl, VCMD_QUERYCAP, &cap, sizeof(cap));
    printf("%s: %s\n", cap.driver, cap.card);

    memset(&fmt, 0, sizeof(fmt));
    fmt.type = VIDEO_BUF_TYPE_CAPTURE;
    fmt.width = args[0] ? *(LONG *)args[0] : 2304;
    fmt.height = args[1] ? *(LONG *)args[1] : 1296;
    if (do_cmd(ctl, VCMD_S_FMT, &fmt, sizeof(fmt)))
    {
        printf("S_FMT failed\n");
        goto out;
    }
    printf("format %lux%lu %.4s, %lu bytes per line, %lu per frame\n",
           (unsigned long)fmt.width, (unsigned long)fmt.height, (char *)&fmt.pixelformat,
           (unsigned long)fmt.bytesperline, (unsigned long)fmt.sizeimage);

    set_ctrl(ctl, "exposure", VIDEO_CID_EXPOSURE, (IPTR *)args[4]);
    set_ctrl(ctl, "analogue gain", VIDEO_CID_ANALOGUE_GAIN, (IPTR *)args[5]);
    set_ctrl(ctl, "test pattern", VIDEO_CID_TEST_PATTERN, (IPTR *)args[6]);
    set_ctrl(ctl, "focus", VIDEO_CID_FOCUS_ABSOLUTE, (IPTR *)args[7]);

    req.type = VIDEO_BUF_TYPE_CAPTURE;
    req.count = NBUF;
    do_cmd(ctl, VCMD_REQBUFS, &req, sizeof(req));

    /* 32-byte aligned buffers, below 1 GB */
    memsize = fmt.sizeimage + 32;
    for (i = 0; i < NBUF; i++)
    {
        if (!(io[i] = CreateIORequest(port, sizeof(*io[i])))
            || !(mem[i] = AllocMem(memsize, MEMF_31BIT)))
        {
            printf("no memory for the buffers\n");
            goto out;
        }
        io[i]->io_Device = ctl->io_Device;
        io[i]->io_Unit = ctl->io_Unit;
        memset(&vb[i], 0, sizeof(vb[i]));
        vb[i].type = VIDEO_BUF_TYPE_CAPTURE;
        vb[i].data = (APTR)(((IPTR)mem[i] + 31) & ~(IPTR)31);
        vb[i].length = fmt.sizeimage;
        vb[i].userdata = (APTR)(IPTR)i;
        io[i]->io_Command = VCMD_QBUF;
        io[i]->io_Data = &vb[i];
        io[i]->io_Length = sizeof(vb[i]);
        SendIO((struct IORequest *)io[i]);
        outstanding++;
    }

    /* before STREAMON: if that fails, STREAMOFF still gives the buffers back */
    streaming = TRUE;
    if (do_cmd(ctl, VCMD_STREAMON, NULL, VIDEO_BUF_TYPE_CAPTURE))
    {
        printf("STREAMON failed: %d\n", ctl->io_Error);
        goto out;
    }

    while (got < frames)
    {
        struct IOStdReq *done;
        struct VideoBuffer *b;
        ULONG sig = Wait((1UL << port->mp_SigBit) | SIGBREAKF_CTRL_C);

        if (sig & SIGBREAKF_CTRL_C)
            break;
        while ((done = (struct IOStdReq *)GetMsg(port)))
        {
            outstanding--;
            b = done->io_Data;
            if (done->io_Error)
            {
                printf("buffer %lu: error %d\n", (unsigned long)(IPTR)b->userdata, done->io_Error);
                continue;
            }
            if (!got)
                first = b->timestamp;
            if ((lastseq != ~0U) && (b->sequence != lastseq + 1))
                gaps++;
            lastseq = b->sequence;
            lastts = b->timestamp;
            if (++got == frames)
            {
                BPTR fh = Open(file, MODE_NEWFILE);

                if (fh)
                {
                    Write(fh, b->data, b->bytesused);
                    Close(fh);
                    printf("frame %lu saved to %s (%lu bytes)\n", (unsigned long)b->sequence, file,
                           (unsigned long)b->bytesused);
                }
                break;
            }
            SendIO((struct IORequest *)done);
            outstanding++;
        }
    }
    if (got > 1)
        printf("%lu frames, %lu sequence gaps, %.2f fps\n", (unsigned long)got, (unsigned long)gaps,
               (got - 1) * 1e6 / (double)(lastts - first));
    rc = (got == frames) ? RETURN_OK : RETURN_WARN;

out:
    if (streaming || outstanding)
        do_cmd(ctl, VCMD_STREAMOFF, NULL, VIDEO_BUF_TYPE_CAPTURE);
    /* every buffer comes back, aborted or done */
    while (outstanding)
    {
        WaitPort(port);
        while (GetMsg(port))
            outstanding--;
    }
    if (open)
        CloseDevice((struct IORequest *)ctl);
    for (i = 0; i < NBUF; i++)
    {
        if (mem[i])
            FreeMem(mem[i], memsize);
        if (io[i])
            DeleteIORequest((struct IORequest *)io[i]);
    }
    if (ctl)
        DeleteIORequest((struct IORequest *)ctl);
    if (port)
        DeleteMsgPort(port);
    FreeArgs(rda);
    return rc;
}
