/*
    Copyright (C) 2026, The AROS Development Team. All rights reserved.

    unicam.device: the Pi 3/4 camera connector as a <hardware/bcm2708_video.h>
    capture device. Unicam1 receives CSI-2 from the sensor, a subclass of
    hidd.camera.sensor on the connector's i2c bus. Written from the
    clean-room unicam-spec.md and pi3-camera-platform-spec.md. Addresses,
    interrupt, DMA window and supply come from the device tree.

    Frames are packed 10-bit Bayer into client buffers (VCMD_QBUF), which
    are replied when filled. The interrupt only collects status; a task
    moves the buffers at frame start and end (unicam-spec.md 7).
*/

#define DEBUG 0
#include <aros/debug.h>

#include <aros/kernel.h>
#include <aros/libcall.h>
#include <aros/macros.h>
#include <aros/symbolsets.h>
#include <exec/errors.h>
#include <exec/execbase.h>
#include <exec/memory.h>
#include <hidd/i2cbcm2708.h>
#include <proto/dos.h>
#include <proto/exec.h>
#include <proto/kernel.h>
#include <proto/mbox.h>
#include <proto/oop.h>
#include <proto/openfirmware.h>

#include <string.h>

#include LC_LIBDEFS_FILE

static IPTR periiobase;

#define ARM_PERIIOBASE periiobase
#include <hardware/bcm2708.h>
#include <hardware/videocore.h>

struct DosLibrary *DOSBase;
APTR KernelBase;
APTR MBoxBase;
APTR OpenFirmwareBase;
struct Library *OOPBase;

static OOP_AttrBase HiddCameraSensorAB, HiddI2CBCM2708AttrBase;

#define BCM2837_PERIIOBASE  0x3F000000

/* Firmware (pi3-camera-platform-spec.md 2, unicam-spec.md 2) */
#define TAG_SET_GPIO_STATE  0x00038041
#define TAG_GET_GPIO_CONFIG 0x00030043
#define TAG_SET_GPIO_CONFIG 0x00038043
#define TAG_SET_DOMAIN      0x00038030
#define EXPGPIO_BASE        128             /* expander line n is GPIO 128 + n */

/* The connector, Pi 3 values until the device tree says otherwise */
static struct
{
    IPTR  regs, cmi;                        /* Unicam1 and its CMI register */
    ULONG irq, gpio, domain;
    UQUAD dmaphys, dmasize;                 /* the RAM it reaches, seen at dmabus */
    ULONG dmabus;
} cam =
{
    0, 0, 0, EXPGPIO_BASE + 5, 14, 0, 0x3F000000, 0xC0000000
};

/* Peripherals, offsets from the base */
#define SYSTIMER_LO         0x003004
#define SYSTIMER_HI         0x003008
#define CM_CAM1CTL          0x101048
#define CM_CAM1DIV          0x10104C
#define CM_PASSWD           0x5A000000
#define CM_SRC_PLLD         6
#define CM_ENAB             (1 << 4)
#define CM_BUSY             (1 << 7)
#define UNICAM1             0x801000
#define CMI_CAM1            0x802004

/* Unicam registers (unicam-spec.md 3) */
#define UC_CTRL     0x000
#define UC_STA      0x004
#define UC_ANA      0x008
#define UC_PRI      0x00C
#define UC_CLK      0x010
#define UC_CLT      0x014
#define UC_DAT0     0x018
#define UC_DAT1     0x01C
#define UC_DLT      0x028
#define UC_CMP0     0x02C
#define UC_ICTL     0x100
#define UC_ISTA     0x104
#define UC_IDI0     0x108
#define UC_IPIPE    0x10C
#define UC_IBSA0    0x110
#define UC_IBEA0    0x114
#define UC_IBLS     0x118
#define UC_IHWIN    0x120
#define UC_IVWIN    0x128
#define UC_DCS      0x200
#define UC_MISC     0x400

#define CTRL_CPE    (1 << 0)
#define CTRL_MEM    (1 << 1)
#define CTRL_CPR    (1 << 2)
#define CTRL_SOE    (1 << 4)
#define ANA_AR      (1 << 2)
#define ANA_DDL     (1 << 3)
#define STA_IS      (1 << 14)
#define STA_PI0     (1 << 15)
#define STA_CLEAR   0x0001B6FC
#define ISTA_FSI    (1 << 0)
#define ISTA_FEI    (1 << 1)
#define ISTA_LCI    (1 << 2)
#define ICTL_FSIE   (1 << 0)
#define ICTL_FEIE   (1 << 1)
#define ICTL_IBOB   (1 << 2)
#define ICTL_LIP    (1 << 5)

#define SIGF_FRAME  SIGBREAKF_CTRL_F
#define SIGF_QUIT   SIGBREAKF_CTRL_C

#define MAX_BUFFERS 8
#define ALIGN(x, a) (((x) + (a) - 1) & ~((a) - 1))

/* The sensor drivers to try, in order */
static const struct { CONST_STRPTR lib, clid; } sensors[] =
{
    { "imx708.hidd", "hidd.camera.sensor.imx708" },
};

static inline ULONG rd(IPTR a)
{
    return *(volatile ULONG *)a;
}

static inline void wr(IPTR a, ULONG v)
{
    *(volatile ULONG *)a = v;
    asm volatile ("dsb sy" ::: "memory");
}

static inline ULONG uc_rd(ULONG r)
{
    return rd(cam.regs + r);
}

static inline void uc_wr(ULONG r, ULONG v)
{
    wr(cam.regs + r, v);
}

static void uc_set(ULONG r, ULONG mask, ULONG v)
{
    uc_wr(r, (uc_rd(r) & ~mask) | (v & mask));
}

static void udelay(ULONG us)
{
    ULONG t0 = rd(periiobase + SYSTIMER_LO);

    while ((rd(periiobase + SYSTIMER_LO) - t0) < us)
        ;
}

static UQUAD now_us(void)
{
    ULONG hi, lo;

    do
    {
        hi = rd(periiobase + SYSTIMER_HI);
        lo = rd(periiobase + SYSTIMER_LO);
    } while (hi != rd(periiobase + SYSTIMER_HI));
    return ((UQUAD)hi << 32) | lo;
}

/*
 * Firmware property tags
 */
static BOOL tag(struct UnicamUnit *u, ULONG id, ULONG *val, ULONG n)
{
    ULONG *mb = u->mb, i;

    mb[0] = AROS_LONG2LE((6 + n) * 4);
    mb[1] = AROS_LONG2LE(VCTAG_REQ);
    mb[2] = AROS_LONG2LE(id);
    mb[3] = AROS_LONG2LE(n * 4);
    mb[4] = 0;
    for (i = 0; i < n; i++)
        mb[5 + i] = AROS_LONG2LE(val[i]);
    mb[5 + n] = 0;
    if (MBoxCall((void *)(periiobase + VCMB_OFFSET), VCMB_PROPCHAN, mb) == (volatile unsigned int *)-1
        || mb[1] != AROS_LONG2LE(VCTAG_RESP))
        return FALSE;
    for (i = 0; i < n; i++)
        val[i] = AROS_LE2LONG(mb[5 + i]);
    return TRUE;
}

/* The module's supply: off at least 30 ms between, 70 + 8 ms to come up */
static BOOL cam_power(struct UnicamUnit *u, BOOL on)
{
    ULONG get[5] = { cam.gpio, 0, 0, 0, 0 };
    ULONG set[6] = { cam.gpio, 1, 0, 0, 0, 0 };
    ULONG st[2] = { cam.gpio, on };

    if (on)
    {
        if (!tag(u, TAG_GET_GPIO_CONFIG, get, 5) || get[0])
            return FALSE;
        set[2] = get[2];
        if (!tag(u, TAG_SET_GPIO_CONFIG, set, 6) || set[0])
            return FALSE;
        Delay(2);
    }
    if (!tag(u, TAG_SET_GPIO_STATE, st, 2) || st[0])
        return FALSE;
    Delay(on ? 5 : 2);
    return TRUE;
}

static BOOL domain(struct UnicamUnit *u, ULONG on)
{
    ULONG v[2] = { cam.domain, on };

    return tag(u, TAG_SET_DOMAIN, v, 2);
}

/* CAM1 lp clock from PLLD_PER: 500 / 5 = 100 MHz, 750 / 8 = 94 MHz on the BCM2711 */
static void cam1_clock(BOOL on)
{
    IPTR ctl = periiobase + CM_CAM1CTL, div = periiobase + CM_CAM1DIV;
    ULONG i, n = (periiobase == BCM2711_PERIIOBASE) ? 8 : 5;

    wr(ctl, CM_PASSWD | (rd(ctl) & 0xf));
    for (i = 0; (rd(ctl) & CM_BUSY) && (i < 100000); i++)
        ;
    if (!on)
        return;
    wr(div, CM_PASSWD | (n << 12));
    wr(ctl, CM_PASSWD | CM_SRC_PLLD);
    wr(ctl, CM_PASSWD | CM_SRC_PLLD | CM_ENAB);
}

/* unicam-spec.md 4, 2 lanes, non-continuous clock, packed into the first buffer */
static void unicam_start(struct UnicamUnit *u, ULONG bus)
{
    wr(cam.cmi, CM_PASSWD | 0x15);
    uc_wr(UC_CTRL, CTRL_MEM);
    uc_wr(UC_ANA, 0x774);
    udelay(2000);
    uc_set(UC_ANA, ANA_AR, 0);
    uc_set(UC_CTRL, CTRL_CPR, CTRL_CPR);
    uc_set(UC_CTRL, CTRL_CPR, 0);
    uc_set(UC_CTRL, CTRL_CPE, 0);
    uc_wr(UC_CTRL, (uc_rd(UC_CTRL) & ~((1 << 3) | (1 << 5) | (0xf << 8) | (0x1ff << 12)))
                   | (0xf << 8) | (128 << 12));
    uc_wr(UC_IHWIN, 0);
    uc_wr(UC_IVWIN, 0);
    uc_set(UC_PRI, 0x3fff7, (0xe << 8) | (8 << 4) | (2 << 1) | 1);
    uc_set(UC_ANA, ANA_DDL, 0);
    uc_wr(UC_ICTL, ICTL_FSIE | ICTL_FEIE | ICTL_IBOB
                   | (((u->m.height / 4 > 128) ? u->m.height / 4 : 128) << 16));
    uc_wr(UC_STA, STA_CLEAR);
    uc_wr(UC_ISTA, 7);
    uc_set(UC_CLT, 0xffff, (6 << 8) | 2);
    uc_set(UC_DLT, 0xffffff, (6 << 8) | 2);
    uc_set(UC_CTRL, CTRL_SOE, 0);
    uc_wr(UC_CMP0, 0x80000301);             /* frame end short packet -> PI0 */
    uc_wr(UC_CLK, 0x05);
    uc_wr(UC_DAT0, 0x05);
    uc_wr(UC_DAT1, 0x05);
    uc_wr(UC_IBLS, u->stride);
    uc_wr(UC_IBSA0, bus);
    uc_wr(UC_IBEA0, bus + u->size);
    uc_wr(UC_IPIPE, 0);
    uc_wr(UC_IDI0, u->m.datatype);
    uc_set(UC_MISC, (1 << 6) | (1 << 9), (1 << 6) | (1 << 9));
    uc_wr(UC_DCS, 0);
    uc_set(UC_CTRL, CTRL_CPE, CTRL_CPE);
    uc_set(UC_ICTL, 3 << 5, ICTL_LIP);
}

/* Section 6, after the sensor stopped */
static void unicam_stop(void)
{
    uc_set(UC_ANA, ANA_DDL, ANA_DDL);
    uc_set(UC_CTRL, CTRL_SOE, CTRL_SOE);
    uc_wr(UC_DAT0, 0);
    uc_wr(UC_DAT1, 0);
    uc_set(UC_CTRL, CTRL_CPR, CTRL_CPR);
    udelay(100);
    uc_set(UC_CTRL, CTRL_CPR, 0);
    uc_set(UC_CTRL, CTRL_CPE, 0);
    uc_wr(UC_ICTL, 0);
    uc_wr(UC_DCS, 0);
    wr(cam.cmi, CM_PASSWD);
}

/*
 * Sensor calls
 */
static BOOL sensor_mode(struct UnicamUnit *u, ULONG i, struct CameraSensorMode *m)
{
    struct pHidd_CameraSensor_GetMode msg = { u->sensorMB + moHidd_CameraSensor_GetMode, i, m };

    return (BOOL)OOP_DoMethod(u->sensor, (OOP_Msg)&msg);
}

static ULONG mode_count(struct UnicamUnit *u)
{
    IPTR n = 0;

    OOP_GetAttr(u->sensor, aHidd_CameraSensor_ModeCount, &n);
    return n;
}

/* Called with u->lock: the mode's line stride and buffer size */
static void set_mode(struct UnicamUnit *u, ULONG i)
{
    struct pHidd_CameraSensor_SetMode sm = { u->sensorMB + moHidd_CameraSensor_SetMode, i };

    OOP_DoMethod(u->sensor, (OOP_Msg)&sm);
    u->mode = i;
    sensor_mode(u, i, &u->m);
    u->stride = ALIGN(u->m.width * 5 / 4, 32);
    u->size = u->stride * u->m.height;
}

/*
 * Buffers
 */
static void reply_buf(struct UCBuf *b, BYTE err)
{
    b->io->io_Error = err;
    ReplyMsg(&b->io->io_Message);
    FreeVec(b);
}

static void program(struct UnicamUnit *u, ULONG bus, ULONG size)
{
    uc_wr(UC_IBSA0, bus);
    uc_wr(UC_IBEA0, bus + size);
}

/* A filled buffer back to the client */
static void complete(struct UnicamUnit *u, struct UCBuf *b)
{
    struct VideoBuffer *vb = b->vb;

    CacheClearE(vb->data, u->size, CACRF_ClearD);
    vb->bytesused = u->size;
    vb->timestamp = b->ts;
    vb->sequence = b->seq;
    vb->field = VIDEO_FIELD_NONE;
    vb->flags &= ~VIDEO_BUF_FLAG_ERROR;
    reply_buf(b, 0);
}

/* unicam-spec.md 7.3, from the task with u->buflock held */
static void frame_events(struct UnicamUnit *u, ULONG ista, UQUAD fs, ULONG frames)
{
    BOOL fe = (ista & ISTA_FEI) != 0;

    if (fe)
    {
        if (u->cur && (u->cur != u->next))
        {
            /* no start seen: Unicam still has it, for this frame or the next */
            if (u->cur->ts)
            {
                complete(u, u->cur);
                u->cur = u->next;
                u->next = NULL;
            }
        }
        else
            u->cur = u->next;
    }
    if (ista & ISTA_FSI)
    {
        if (u->cur)
        {
            u->cur->ts = fs;
            u->cur->seq = frames - 1;
        }
        if (!u->next || (u->next == u->cur))
        {
            program(u, u->dummy, 0);
            u->next = NULL;
        }
        else
        {
            /* a second start without an end: Unicam is on next already */
            if (u->cur)
            {
                u->cur->ts = 0;
                AddHead((struct List *)&u->free, (struct Node *)u->cur);
            }
            u->cur = u->next;
            u->cur->ts = fs;
            u->cur->seq = frames - 1;
            u->next = NULL;
        }
    }
    if ((ista & (ISTA_FSI | ISTA_LCI)) && !fe && !u->next && !IsListEmpty((struct List *)&u->free))
    {
        u->next = (struct UCBuf *)RemHead((struct List *)&u->free);
        u->next->ts = 0;
        program(u, u->next->bus, u->size);
    }
}

/* Masked throughout: Signal() would unmask, so it comes last, after the ack */
static void unicam_irq(struct UnicamUnit *u, void *unused)
{
    UQUAD daif;
    ULONG sta, ista;

    asm volatile ("mrs %0, daif; msr daifset, #3" : "=r" (daif));
    sta  = uc_rd(UC_STA);
    ista = uc_rd(UC_ISTA);
    uc_wr(UC_STA, sta);
    uc_wr(UC_ISTA, ista);
    if (ista & ISTA_FSI)
    {
        u->irq_fs = now_us();
        u->irq_frames++;
    }
    /* one word: the task takes an interrupt's events together */
    if (sta & STA_PI0)
        ista |= ISTA_FEI;
    __atomic_fetch_or(&u->irq_ista, ista, __ATOMIC_SEQ_CST);
    if (sta & (STA_IS | STA_PI0))
        Signal(u->task, SIGF_FRAME);
    asm volatile ("msr daif, %0" :: "r" (daif));
}

static void unicam_task(void)
{
    struct UnicamUnit *u = FindTask(NULL)->tc_UserData;
    ULONG sigs, ista;

    Signal(u->owner, SIGF_SINGLE);
    for (;;)
    {
        sigs = Wait(SIGF_FRAME | SIGF_QUIT);
        if (sigs & SIGF_QUIT)
            break;
        ista = __atomic_exchange_n(&u->irq_ista, 0, __ATOMIC_SEQ_CST);
        ObtainSemaphore(&u->buflock);
        if (u->streaming)
            frame_events(u, ista, u->irq_fs, u->irq_frames);
        ReleaseSemaphore(&u->buflock);
    }
    Forbid();
    Signal(u->owner, SIGF_SINGLE);
}

/*
 * Commands, with u->lock held
 */
static BYTE cmd_querycap(struct UnicamUnit *u, struct IOStdReq *io)
{
    struct VideoCapability *cap = io->io_Data;
    IPTR model = 0;

    memset(cap, 0, sizeof(*cap));
    strcpy(cap->driver, "unicam");
    OOP_GetAttr(u->sensor, aHidd_CameraSensor_Model, &model);
    strncpy(cap->card, model ? (char *)model : "camera", sizeof(cap->card) - 1);
    cap->version = 1;
    cap->capabilities = VIDEO_CAP_VIDEO_CAPTURE | VIDEO_CAP_STREAMING;
    return 0;
}

static BYTE cmd_enum_fmt(struct UnicamUnit *u, struct IOStdReq *io)
{
    struct VideoFmtDesc *d = io->io_Data;

    if ((d->type != VIDEO_BUF_TYPE_CAPTURE) || d->index)
        return VIDEOERR_INVAL;
    d->flags = 0;
    d->pixelformat = u->m.pixelformat;
    strcpy(d->description, "10-bit Bayer, CSI-2 packed");
    return 0;
}

/* The mode of the asked size, or the smallest one larger, or the largest */
static ULONG pick_mode(struct UnicamUnit *u, ULONG w, ULONG h)
{
    struct CameraSensorMode m;
    ULONG i, n = mode_count(u), best = ~0U, bestarea = ~0U, largest = 0, largearea = 0;

    for (i = 0; i < n; i++)
    {
        if (!sensor_mode(u, i, &m))
            continue;
        if ((m.width >= w) && (m.height >= h) && (m.width * m.height < bestarea))
        {
            best = i;
            bestarea = m.width * m.height;
        }
        if (m.width * m.height > largearea)
        {
            largest = i;
            largearea = m.width * m.height;
        }
    }
    return (best != ~0U) ? best : largest;
}

static BYTE cmd_fmt(struct UnicamUnit *u, struct IOStdReq *io)
{
    struct VideoFormat *f = io->io_Data;
    struct CameraSensorMode m;
    ULONG i = u->mode;
    BOOL queued;

    if (f->type != VIDEO_BUF_TYPE_CAPTURE)
        return VIDEOERR_INVAL;
    if (io->io_Command != VCMD_G_FMT)
    {
        i = pick_mode(u, f->width, f->height);
        if ((io->io_Command == VCMD_S_FMT) && (i != u->mode))
        {
            /* queued buffers were checked against the old size */
            ObtainSemaphore(&u->buflock);
            queued = !IsListEmpty((struct List *)&u->free);
            ReleaseSemaphore(&u->buflock);
            if (u->streaming || queued)
                return VIDEOERR_BUSY;
            set_mode(u, i);
        }
    }
    sensor_mode(u, i, &m);
    f->width = m.width;
    f->height = m.height;
    f->pixelformat = m.pixelformat;
    f->field = VIDEO_FIELD_NONE;
    f->bytesperline = ALIGN(m.width * 5 / 4, 32);
    f->sizeimage = f->bytesperline * m.height;
    f->colorspace = VIDEO_COLORSPACE_DEFAULT;
    return 0;
}

static BYTE cmd_reqbufs(struct UnicamUnit *u, struct IOStdReq *io)
{
    struct VideoRequestBuffers *r = io->io_Data;

    if (r->type != VIDEO_BUF_TYPE_CAPTURE)
        return VIDEOERR_INVAL;
    if (r->count < 2)
        r->count = 2;
    if (r->count > MAX_BUFFERS)
        r->count = MAX_BUFFERS;
    return 0;
}

/* Where Unicam sees len bytes at mem, FALSE outside its DMA window */
static BOOL bus_addr(APTR mem, ULONG len, ULONG *bus)
{
    UQUAD phys = (UQUAD)(IPTR)KrnVirtualToPhysical(mem);

    if ((phys < cam.dmaphys) || (phys + len > cam.dmaphys + cam.dmasize))
        return FALSE;
    *bus = (ULONG)(phys - cam.dmaphys) + cam.dmabus;
    return TRUE;
}

/* Held until filled: client memory, contiguous, inside the DMA window */
static BOOL cmd_qbuf(struct UnicamUnit *u, struct IOStdReq *io)
{
    struct VideoBuffer *vb = io->io_Data;
    struct UCBuf *b;
    ULONG bus;

    io->io_Error = VIDEOERR_INVAL;
    if ((vb->type != VIDEO_BUF_TYPE_CAPTURE) || !vb->data || (vb->length < u->size)
        || ((IPTR)vb->data & 31) || !bus_addr(vb->data, u->size, &bus))
        return FALSE;
    io->io_Error = VIDEOERR_NOMEM;
    if (!(b = AllocVec(sizeof(*b), MEMF_ANY | MEMF_CLEAR)))
        return FALSE;
    b->io = io;
    b->vb = vb;
    b->bus = bus;
    CacheClearE(vb->data, u->size, CACRF_ClearD);
    io->io_Flags &= ~IOF_QUICK;
    io->io_Error = 0;
    ObtainSemaphore(&u->buflock);
    AddTail((struct List *)&u->free, (struct Node *)b);
    ReleaseSemaphore(&u->buflock);
    return TRUE;
}

static BYTE cmd_streamon(struct UnicamUnit *u)
{
    struct pHidd_CameraSensor_Start start = { u->sensorMB + moHidd_CameraSensor_Start, u->mode };
    struct UCBuf *first;

    if (u->streaming)
        return 0;
    ObtainSemaphore(&u->buflock);
    if ((first = (struct UCBuf *)RemHead((struct List *)&u->free)))
    {
        u->cur = u->next = first;
        u->irq_frames = 0;
        u->irq_ista = 0;
    }
    ReleaseSemaphore(&u->buflock);
    if (!first)
        return VIDEOERR_INVAL;

    domain(u, 1);
    cam1_clock(TRUE);
    unicam_start(u, first->bus);
    ObtainSemaphore(&u->buflock);
    u->streaming = TRUE;
    ReleaseSemaphore(&u->buflock);
    if (!OOP_DoMethod(u->sensor, (OOP_Msg)&start))
    {
        ObtainSemaphore(&u->buflock);
        u->streaming = FALSE;
        ReleaseSemaphore(&u->buflock);
        unicam_stop();
        cam1_clock(FALSE);
        domain(u, 0);
        /* the task may have moved them on already */
        ObtainSemaphore(&u->buflock);
        if (u->next && (u->next != u->cur))
            AddHead((struct List *)&u->free, (struct Node *)u->next);
        if (u->cur)
        {
            u->cur->ts = 0;
            AddHead((struct List *)&u->free, (struct Node *)u->cur);
        }
        u->cur = u->next = NULL;
        ReleaseSemaphore(&u->buflock);
        return VIDEOERR_IO;
    }
    return 0;
}

static void abort_all(struct UnicamUnit *u)
{
    struct UCBuf *b;

    if (u->next && (u->next != u->cur))
        reply_buf(u->next, IOERR_ABORTED);
    if (u->cur)
        reply_buf(u->cur, IOERR_ABORTED);
    u->cur = u->next = NULL;
    while ((b = (struct UCBuf *)RemHead((struct List *)&u->free)))
        reply_buf(b, IOERR_ABORTED);
}

static BYTE cmd_streamoff(struct UnicamUnit *u)
{
    struct pHidd_CameraSensor_Stop stop = { u->sensorMB + moHidd_CameraSensor_Stop };

    if (u->streaming)
    {
        OOP_DoMethod(u->sensor, (OOP_Msg)&stop);
        ObtainSemaphore(&u->buflock);
        u->streaming = FALSE;
        ReleaseSemaphore(&u->buflock);
        udelay(50000);
        unicam_stop();
        cam1_clock(FALSE);
        domain(u, 0);
    }
    ObtainSemaphore(&u->buflock);
    abort_all(u);
    ReleaseSemaphore(&u->buflock);
    return 0;
}

static BYTE cmd_ctrl(struct UnicamUnit *u, struct IOStdReq *io)
{
    struct VideoControl *c = io->io_Data;
    BOOL ok;

    if (io->io_Command == VCMD_S_CTRL)
    {
        struct pHidd_CameraSensor_SetControl m = { u->sensorMB + moHidd_CameraSensor_SetControl, c->id, c->value };

        ok = (BOOL)OOP_DoMethod(u->sensor, (OOP_Msg)&m);
        /* a flip changes the Bayer order */
        if (ok && ((c->id == VIDEO_CID_HFLIP) || (c->id == VIDEO_CID_VFLIP)))
            sensor_mode(u, u->mode, &u->m);
    }
    else
    {
        struct pHidd_CameraSensor_GetControl m = { u->sensorMB + moHidd_CameraSensor_GetControl, c->id, &c->value };

        ok = (BOOL)OOP_DoMethod(u->sensor, (OOP_Msg)&m);
    }
    return ok ? 0 : VIDEOERR_INVAL;
}

static BYTE cmd_queryctrl(struct UnicamUnit *u, struct IOStdReq *io)
{
    struct VideoQueryControl *q = io->io_Data;
    struct pHidd_CameraSensor_QueryControl m =
    {
        u->sensorMB + moHidd_CameraSensor_QueryControl, q->id, &q->minimum, &q->maximum, &q->default_value
    };

    return OOP_DoMethod(u->sensor, (OOP_Msg)&m) ? 0 : VIDEOERR_INVAL;
}

static const UBYTE io_sizes[] =
{
    [VCMD_QUERYCAP - CMD_NONSTD]  = sizeof(struct VideoCapability),
    [VCMD_ENUM_FMT - CMD_NONSTD]  = sizeof(struct VideoFmtDesc),
    [VCMD_G_FMT - CMD_NONSTD]     = sizeof(struct VideoFormat),
    [VCMD_S_FMT - CMD_NONSTD]     = sizeof(struct VideoFormat),
    [VCMD_TRY_FMT - CMD_NONSTD]   = sizeof(struct VideoFormat),
    [VCMD_REQBUFS - CMD_NONSTD]   = sizeof(struct VideoRequestBuffers),
    [VCMD_QBUF - CMD_NONSTD]      = sizeof(struct VideoBuffer),
    [VCMD_STREAMON - CMD_NONSTD]  = 0,
    [VCMD_STREAMOFF - CMD_NONSTD] = 0,
    [VCMD_G_CTRL - CMD_NONSTD]    = sizeof(struct VideoControl),
    [VCMD_S_CTRL - CMD_NONSTD]    = sizeof(struct VideoControl),
    [VCMD_S_EXT_CTRL - CMD_NONSTD] = 0,
    [VCMD_QUERYCTRL - CMD_NONSTD] = sizeof(struct VideoQueryControl),
};

AROS_LH1(void, BeginIO,
         AROS_LHA(struct IOStdReq *, io, A1),
         struct UnicamBase *, UnicamBase, 5, Unicam)
{
    AROS_LIBFUNC_INIT

    struct UnicamUnit *u = (struct UnicamUnit *)io->io_Unit;
    ULONG c = io->io_Command - CMD_NONSTD;
    BOOL queued = FALSE;
    BYTE err = 0;

    io->io_Message.mn_Node.ln_Type = NT_MESSAGE;

    if (io->io_Command < CMD_NONSTD || c >= sizeof(io_sizes) / sizeof(io_sizes[0]))
    {
        err = IOERR_NOCMD;
        goto done;
    }
    if (io_sizes[c] && (!io->io_Data || io->io_Length < io_sizes[c]))
    {
        err = VIDEOERR_INVAL;
        goto done;
    }

    ObtainSemaphore(&u->lock);
    switch (io->io_Command)
    {
    case VCMD_QUERYCAP:     err = cmd_querycap(u, io); break;
    case VCMD_ENUM_FMT:     err = cmd_enum_fmt(u, io); break;
    case VCMD_G_FMT:
    case VCMD_S_FMT:
    case VCMD_TRY_FMT:      err = cmd_fmt(u, io); break;
    case VCMD_REQBUFS:      err = cmd_reqbufs(u, io); break;
    case VCMD_QBUF:
        queued = cmd_qbuf(u, io);
        err = io->io_Error;
        break;
    case VCMD_STREAMON:     err = (io->io_Length == VIDEO_BUF_TYPE_CAPTURE) ? cmd_streamon(u) : VIDEOERR_INVAL; break;
    case VCMD_STREAMOFF:    err = (io->io_Length == VIDEO_BUF_TYPE_CAPTURE) ? cmd_streamoff(u) : VIDEOERR_INVAL; break;
    case VCMD_G_CTRL:
    case VCMD_S_CTRL:       err = cmd_ctrl(u, io); break;
    case VCMD_QUERYCTRL:    err = cmd_queryctrl(u, io); break;
    default:                err = IOERR_NOCMD; break;
    }
    ReleaseSemaphore(&u->lock);

    if (queued)
        return;

done:
    io->io_Error = err;
    if (!(io->io_Flags & IOF_QUICK))
        ReplyMsg(&io->io_Message);

    AROS_LIBFUNC_EXIT
}

/* Only buffers Unicam is not writing can be taken back */
AROS_LH1(LONG, AbortIO,
         AROS_LHA(struct IORequest *, io, A1),
         struct UnicamBase *, UnicamBase, 6, Unicam)
{
    AROS_LIBFUNC_INIT

    struct UnicamUnit *u = (struct UnicamUnit *)io->io_Unit;
    struct UCBuf *b;

    ObtainSemaphore(&u->buflock);
    ForeachNode(&u->free, b)
    {
        if ((struct IORequest *)b->io == io)
        {
            Remove((struct Node *)b);
            reply_buf(b, IOERR_ABORTED);
            break;
        }
    }
    ReleaseSemaphore(&u->buflock);
    return 0;

    AROS_LIBFUNC_EXIT
}

/*
 * Open and close
 */
static void unit_free(struct UnicamUnit *u)
{
    if (u->task)
    {
        /* the task answers the owner: whoever closes */
        u->owner = FindTask(NULL);
        SetSignal(0, SIGF_SINGLE);
        Signal(u->task, SIGF_QUIT);
        Wait(SIGF_SINGLE);
    }
    if (u->irq)
        KrnRemIRQHandler(u->irq);
    if (u->sensor)
        OOP_DisposeObject(u->sensor);
    if (u->bus)
        OOP_DisposeObject(u->bus);
    if (u->mb)
        cam_power(u, FALSE);
    if (u->sensorLib)
        CloseLibrary(u->sensorLib);
    if (u->i2cLib)
        CloseLibrary(u->i2cLib);
    if (u->dummymem)
        FreeMem(u->dummymem, 2 * 4096);
    if (u->mbmem)
        FreeMem(u->mbmem, MBOX_MSG_ALIGN + 64);
    FreeVec(u);
}

static int GM_UNIQUENAME(Open)(struct UnicamBase *UnicamBase,
                               struct IOStdReq *io, ULONG unitnum, ULONG flags)
{
    struct TagItem bustags[] =
    {
        { aHidd_I2C_BCM2708_Unit, 10 },  /* the camera connector, DT alias i2c10 */
        { TAG_DONE,               0 }
    };
    struct UnicamUnit *u;
    ULONG i;

    if ((unitnum != 0) || UnicamBase->ub_Unit)
        return FALSE;
    if (!(u = AllocVec(sizeof(*u), MEMF_ANY | MEMF_CLEAR)))
        return FALSE;
    InitSemaphore(&u->lock);
    InitSemaphore(&u->buflock);
    NEWLIST((struct List *)&u->free);

    if (!(u->mbmem = AllocMem(MBOX_MSG_ALIGN + 64, MEMF_31BIT | MEMF_CLEAR))
        || !(u->dummymem = AllocMem(2 * 4096, MEMF_31BIT | MEMF_CLEAR)))
        goto fail;
    u->mb = (ULONG *)(((IPTR)u->mbmem + MBOX_MSG_ALIGN - 1) & ~(IPTR)(MBOX_MSG_ALIGN - 1));
    if (!bus_addr((APTR)(((IPTR)u->dummymem + 4095) & ~(IPTR)4095), 4096, &u->dummy))
        goto fail;

    /* A clean power cycle, then the sensor on the connector's bus */
    cam_power(u, FALSE);
    if (!cam_power(u, TRUE))
        goto fail;
    if (!(u->i2cLib = OpenLibrary(I2CBCM2708_NAME, 0))
        || !(u->bus = OOP_NewObject(NULL, CLID_Hidd_I2C_BCM2708, bustags)))
        goto fail;
    for (i = 0; !u->sensor && (i < sizeof(sensors) / sizeof(sensors[0])); i++)
    {
        struct TagItem tags[] =
        {
            { aHidd_CameraSensor_I2CBus, (IPTR)u->bus },
            { TAG_DONE,                  0            }
        };

        if ((u->sensorLib = OpenLibrary(sensors[i].lib, 0))
            && !(u->sensor = OOP_NewObject(NULL, sensors[i].clid, tags)))
        {
            CloseLibrary(u->sensorLib);
            u->sensorLib = NULL;
        }
    }
    if (!u->sensor)
    {
        D(bug("[unicam] no sensor on the camera connector\n"));
        goto fail;
    }
    u->sensorMB = OOP_GetMethodID(IID_Hidd_CameraSensor, 0);
    set_mode(u, (mode_count(u) > 1) ? 1 : 0);

    u->owner = FindTask(NULL);
    SetSignal(0, SIGF_SINGLE);
    u->task = NewCreateTask(TASKTAG_PC,       unicam_task,
                            TASKTAG_NAME,     "unicam.device",
                            TASKTAG_PRI,      21,
                            TASKTAG_USERDATA, u,
                            TAG_DONE);
    if (!u->task)
        goto fail;
    Wait(SIGF_SINGLE);
    if (!(u->irq = KrnAddIRQHandler(cam.irq, unicam_irq, u, NULL)))
        goto fail;

    UnicamBase->ub_Unit = u;
    io->io_Unit = (struct Unit *)u;
    return TRUE;

fail:
    unit_free(u);
    return FALSE;
}

static int GM_UNIQUENAME(Close)(struct UnicamBase *UnicamBase, struct IOStdReq *io)
{
    struct UnicamUnit *u = (struct UnicamUnit *)io->io_Unit;

    ObtainSemaphore(&u->lock);
    cmd_streamoff(u);
    ReleaseSemaphore(&u->lock);
    unit_free(u);
    UnicamBase->ub_Unit = NULL;
    io->io_Unit = NULL;
    return TRUE;
}

/*
 * The device tree
 */
static ULONG of_cells(void *key, char *name, ULONG def)
{
    void *prop = key ? OF_FindProperty(key, name) : NULL;

    return (prop && (OF_GetPropLen(prop) == 4)) ? AROS_BE2LONG(*(ULONG *)OF_GetPropValue(prop)) : def;
}

static UQUAD of_num(const ULONG **c, ULONG n)
{
    UQUAD v = 0;

    while (n--)
        v = (v << 32) | AROS_BE2LONG(*(*c)++);
    return v;
}

/* The first entry of a root bus's ranges or dma-ranges */
static BOOL of_range(void *bus, char *name, UQUAD *child, UQUAD *parent, UQUAD *size)
{
    void *root = OF_OpenKey("/"), *prop = OF_FindProperty(bus, name);
    ULONG ac = of_cells(bus, "#address-cells", 2), sc = of_cells(bus, "#size-cells", 1);
    ULONG pac = of_cells(root, "#address-cells", 2);
    const ULONG *c;

    if (root)
        OF_CloseKey(root);
    if (!prop || (ac > 2) || (pac > 2) || (sc > 2) || (OF_GetPropLen(prop) < (ac + pac + sc) * 4))
        return FALSE;
    c = OF_GetPropValue(prop);
    *child = of_num(&c, ac);
    *parent = of_num(&c, pac);
    *size = of_num(&c, sc);
    return TRUE;
}

/* A node by its __symbols__ label, checked against its compatible string */
static void *of_label(char *label, char *compatible)
{
    void *syms = OF_OpenKey("/__symbols__"), *key = NULL, *prop;

    if (syms && (prop = OF_FindProperty(syms, label)))
        key = OF_OpenKey(OF_GetPropValue(prop));
    if (syms)
        OF_CloseKey(syms);
    /* OF_OpenKey falls back to the deepest node it found */
    if (key && (!(prop = OF_FindProperty(key, "compatible"))
                || strcmp(OF_GetPropValue(prop), compatible)))
    {
        OF_CloseKey(key);
        key = NULL;
    }
    return key;
}

/* Unicam1 from csi1 on /soc, FALSE when the tree has no usable one */
static BOOL cam_from_dt(void)
{
    void *csi, *soc, *reg, *prop;
    const ULONG *c;
    UQUAD child, parent, size;
    BOOL ok = FALSE;

    if (!(OpenFirmwareBase = OpenResource("openfirmware.resource"))
        || !(csi = of_label("csi1", "brcm,bcm2835-unicam")))
        return FALSE;
    if (!(soc = OF_OpenKey("/soc")))
    {
        OF_CloseKey(csi);
        return FALSE;
    }

    /* reg: Unicam and CMI, one address and one size cell each */
    if ((reg = OF_FindProperty(csi, "reg")) && (OF_GetPropLen(reg) >= 16)
        && (of_cells(soc, "#address-cells", 0) == 1) && (of_cells(soc, "#size-cells", 0) == 1)
        && of_range(soc, "ranges", &child, &parent, &size)
        && (prop = OF_FindProperty(csi, "interrupts")))
    {
        c = OF_GetPropValue(reg);
        cam.regs = parent + AROS_BE2LONG(c[0]) - child;
        cam.cmi = parent + AROS_BE2LONG(c[2]) - child;
        ok = (AROS_BE2LONG(c[0]) >= child) && (AROS_BE2LONG(c[2]) + 4 <= child + size);

        /* armctrl <bank, bit> or GIC <SPI, number, flags> */
        c = OF_GetPropValue(prop);
        if (OF_GetPropLen(prop) == 8)
            cam.irq = (AROS_BE2LONG(c[0]) ? (AROS_BE2LONG(c[0]) - 1) << 5 : ARMIRQ_BASE)
                      + AROS_BE2LONG(c[1]);
        else if ((OF_GetPropLen(prop) == 12) && !c[0])
            cam.irq = 32 + AROS_BE2LONG(c[1]);
        else
            ok = FALSE;
    }

    /* The firmware numbers domains one above the tree's index */
    if ((prop = OF_FindProperty(csi, "power-domains")) && (OF_GetPropLen(prop) == 8))
        cam.domain = AROS_BE2LONG(((ULONG *)OF_GetPropValue(prop))[1]) + 1;
    if (of_range(soc, "dma-ranges", &child, &parent, &size) && (child + size <= 0x100000000ULL))
    {
        cam.dmabus = child;
        cam.dmaphys = parent;
        cam.dmasize = size;
    }
    OF_CloseKey(soc);
    OF_CloseKey(csi);

    /* The supply: <expander, line, flags> */
    if ((csi = of_label("cam1_reg", "regulator-fixed")))
    {
        if ((prop = OF_FindProperty(csi, "gpio")) && (OF_GetPropLen(prop) == 12))
            cam.gpio = EXPGPIO_BASE + AROS_BE2LONG(((ULONG *)OF_GetPropValue(prop))[1]);
        OF_CloseKey(csi);
    }

    D(bug("[unicam] regs 0x%lx irq %lu domain %lu gpio %lu, RAM 0x%llx+0x%llx at 0x%lx\n",
          cam.regs, cam.irq, cam.domain, cam.gpio, cam.dmaphys, cam.dmasize, cam.dmabus));
    return ok;
}

static int GM_UNIQUENAME(Init)(struct UnicamBase *UnicamBase)
{
    if (!(KernelBase = OpenResource("kernel.resource"))
        || !(MBoxBase = OpenResource("mbox.resource")))
        return FALSE;
    periiobase = (IPTR)KrnGetSystemAttr(KATTR_PeripheralBase);
    if (!cam_from_dt())
    {
        if (periiobase != BCM2837_PERIIOBASE)
            return FALSE;
        cam.regs = periiobase + UNICAM1;
        cam.cmi = periiobase + CMI_CAM1;
        cam.irq = IRQ_CAM1;
    }
    if (!(DOSBase = (struct DosLibrary *)OpenLibrary("dos.library", 36))
        || !(OOPBase = OpenLibrary("oop.library", 0)))
        return FALSE;
    HiddCameraSensorAB = OOP_ObtainAttrBase(IID_Hidd_CameraSensor);
    HiddI2CBCM2708AttrBase = OOP_ObtainAttrBase(IID_Hidd_I2C_BCM2708);
    return HiddCameraSensorAB && HiddI2CBCM2708AttrBase;
}

ADD2INITLIB(GM_UNIQUENAME(Init), 0)
ADD2OPENDEV(GM_UNIQUENAME(Open), 0)
ADD2CLOSEDEV(GM_UNIQUENAME(Close), 0)
