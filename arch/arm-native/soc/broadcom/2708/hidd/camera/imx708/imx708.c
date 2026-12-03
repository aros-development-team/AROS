/*
    Copyright (C) 2026, The AROS Development Team. All rights reserved.

    Desc: Sony IMX708 (Raspberry Pi Camera Module 3) and its DW9817
    focus lens, from the clean-room imx708-spec.md. The receiver powers
    the module before New() and between Start() and Stop().
*/

#include <aros/symbolsets.h>
#include <hardware/bcm2708_video.h>
#include <hidd/i2c.h>
#include <proto/dos.h>
#include <proto/exec.h>
#include <proto/oop.h>
#include <proto/utility.h>

#include LC_LIBDEFS_FILE

#undef HiddCameraSensorAB
#define HiddCameraSensorAB      (ISD(cl)->sensorAB)
#undef HiddI2CDeviceAttrBase
#define HiddI2CDeviceAttrBase   (ISD(cl)->i2cDevAB)
#define DOSBase                 (ISD(cl)->cs_DOSBase)

#define IMX_ADDR        0x1a
#define LENS_ADDR       0x0c
#define IMX_MODES       3
#define DT_RAW10        0x2b
#define LINK_FREQ       450000000
#define EXP_MARGIN      48              /* lines between exposure and frame end */
#define LENS_IDLE       512
#define LENS_DEFAULT    480
#define LENS_STEP       16

struct imx_mode
{
    UWORD width, height;
    UWORD linelength;
    UWORD minvblank, defvblank;
    UBYTE expmin, expstep;
    ULONG pixelrate;
};

/* imx708-spec.md 3.2 */
static const struct imx_mode modes[IMX_MODES] =
{
    { 4608, 2592, 15648,   58,   58, 8, 1, 595200000 },
    { 2304, 1296,  7824,   40, 1198, 4, 2, 585600000 },
    { 1536,  864,  5216,   40, 2755, 4, 2, 566400000 },
};

/* imx708-spec.md Appendix B: written first, once per power-up */
static const UWORD imx_common[][2] =
{
    { 0x0100, 0x00 }, { 0x0136, 0x18 }, { 0x0137, 0x00 }, { 0x33F0, 0x02 }, { 0x33F1, 0x05 },
    { 0x3062, 0x00 }, { 0x3063, 0x12 }, { 0x3068, 0x00 }, { 0x3069, 0x12 }, { 0x306A, 0x00 },
    { 0x306B, 0x30 }, { 0x3076, 0x00 }, { 0x3077, 0x30 }, { 0x3078, 0x00 }, { 0x3079, 0x30 },
    { 0x5E54, 0x0C }, { 0x6E44, 0x00 }, { 0xB0B6, 0x01 }, { 0xE829, 0x00 }, { 0xF001, 0x08 },
    { 0xF003, 0x08 }, { 0xF00D, 0x10 }, { 0xF00F, 0x10 }, { 0xF031, 0x08 }, { 0xF033, 0x08 },
    { 0xF03D, 0x10 }, { 0xF03F, 0x10 }, { 0x0112, 0x0A }, { 0x0113, 0x0A }, { 0x0114, 0x01 },
    { 0x0B8E, 0x01 }, { 0x0B8F, 0x00 }, { 0x0B94, 0x01 }, { 0x0B95, 0x00 }, { 0x3400, 0x01 },
    { 0x3478, 0x01 }, { 0x3479, 0x1C }, { 0x3091, 0x01 }, { 0x3092, 0x00 }, { 0x3419, 0x00 },
    { 0xBCF1, 0x02 }, { 0x3094, 0x01 }, { 0x3095, 0x01 }, { 0x3362, 0x00 }, { 0x3363, 0x00 },
    { 0x3364, 0x00 }, { 0x3365, 0x00 }, { 0x0138, 0x01 }
};

/* Appendix A without HDR: a column per mode, written after the common list */
static const UWORD imx_modes[][1 + IMX_MODES] =
{
    { 0x0342, 0x3D, 0x1E, 0x14 }, { 0x0343, 0x20, 0x90, 0x60 }, { 0x0340, 0x0A, 0x05, 0x04 },
    { 0x0341, 0x59, 0x38, 0xB6 }, { 0x0344, 0x00, 0x00, 0x03 }, { 0x0345, 0x00, 0x00, 0x00 },
    { 0x0346, 0x00, 0x00, 0x01 }, { 0x0347, 0x00, 0x00, 0xB0 }, { 0x0348, 0x11, 0x11, 0x0E },
    { 0x0349, 0xFF, 0xFF, 0xFF }, { 0x034A, 0x0A, 0x0A, 0x08 }, { 0x034B, 0x1F, 0x1F, 0x6F },
    { 0x0220, 0x62, 0x62, 0x62 }, { 0x0222, 0x01, 0x01, 0x01 }, { 0x0900, 0x00, 0x01, 0x01 },
    { 0x0901, 0x11, 0x22, 0x22 }, { 0x0902, 0x0A, 0x08, 0x08 }, { 0x3200, 0x01, 0x41, 0x41 },
    { 0x3201, 0x01, 0x41, 0x41 }, { 0x32D5, 0x01, 0x00, 0x00 }, { 0x32D6, 0x00, 0x00, 0x00 },
    { 0x32DB, 0x01, 0x01, 0x01 }, { 0x32DF, 0x00, 0x00, 0x01 }, { 0x350C, 0x00, 0x00, 0x00 },
    { 0x350D, 0x00, 0x00, 0x00 }, { 0x0408, 0x00, 0x00, 0x00 }, { 0x0409, 0x00, 0x00, 0x00 },
    { 0x040A, 0x00, 0x00, 0x00 }, { 0x040B, 0x00, 0x00, 0x00 }, { 0x040C, 0x12, 0x09, 0x06 },
    { 0x040D, 0x00, 0x00, 0x00 }, { 0x040E, 0x0A, 0x05, 0x03 }, { 0x040F, 0x20, 0x10, 0x60 },
    { 0x034C, 0x12, 0x09, 0x06 }, { 0x034D, 0x00, 0x00, 0x00 }, { 0x034E, 0x0A, 0x05, 0x03 },
    { 0x034F, 0x20, 0x10, 0x60 }, { 0x0301, 0x05, 0x05, 0x05 }, { 0x0303, 0x02, 0x02, 0x02 },
    { 0x0305, 0x02, 0x02, 0x02 }, { 0x0306, 0x00, 0x00, 0x00 }, { 0x0307, 0x7C, 0x7A, 0x76 },
    { 0x030B, 0x02, 0x02, 0x02 }, { 0x030D, 0x04, 0x04, 0x04 }, { 0x0310, 0x01, 0x01, 0x01 },
    { 0x3CA0, 0x00, 0x00, 0x00 }, { 0x3CA1, 0x64, 0x3C, 0x3C }, { 0x3CA4, 0x00, 0x00, 0x01 },
    { 0x3CA5, 0x00, 0x3C, 0x5E }, { 0x3CA6, 0x00, 0x00, 0x00 }, { 0x3CA7, 0x00, 0x00, 0x00 },
    { 0x3CAA, 0x00, 0x00, 0x00 }, { 0x3CAB, 0x00, 0x00, 0x00 }, { 0x3CB8, 0x00, 0x00, 0x00 },
    { 0x3CB9, 0x08, 0x1C, 0x0C }, { 0x3CBA, 0x00, 0x00, 0x00 }, { 0x3CBB, 0x00, 0x08, 0x04 },
    { 0x3CBC, 0x00, 0x00, 0x00 }, { 0x3CBD, 0x3C, 0x1E, 0x1E }, { 0x3CBE, 0x00, 0x00, 0x00 },
    { 0x3CBF, 0x00, 0x0A, 0x05 }, { 0x0202, 0x0A, 0x05, 0x04 }, { 0x0203, 0x29, 0x08, 0x86 },
    { 0x0224, 0x01, 0x01, 0x01 }, { 0x0225, 0xF4, 0xF4, 0xF4 }, { 0x3116, 0x01, 0x01, 0x01 },
    { 0x3117, 0xF4, 0xF4, 0xF4 }, { 0x0204, 0x00, 0x00, 0x00 }, { 0x0205, 0x00, 0x70, 0x70 },
    { 0x0216, 0x00, 0x00, 0x00 }, { 0x0217, 0x00, 0x70, 0x70 }, { 0x0218, 0x01, 0x01, 0x01 },
    { 0x0219, 0x00, 0x00, 0x00 }, { 0x020E, 0x01, 0x01, 0x01 }, { 0x020F, 0x00, 0x00, 0x00 },
    { 0x3118, 0x00, 0x00, 0x00 }, { 0x3119, 0x00, 0x70, 0x70 }, { 0x311A, 0x01, 0x01, 0x01 },
    { 0x311B, 0x00, 0x00, 0x00 }, { 0x341A, 0x00, 0x00, 0x00 }, { 0x341B, 0x00, 0x00, 0x00 },
    { 0x341C, 0x00, 0x00, 0x00 }, { 0x341D, 0x00, 0x00, 0x00 }, { 0x341E, 0x01, 0x00, 0x00 },
    { 0x341F, 0x20, 0x90, 0x60 }, { 0x3420, 0x00, 0x00, 0x00 }, { 0x3421, 0xD8, 0x6C, 0x48 },
    { 0x3366, 0x00, 0x00, 0x00 }, { 0x3367, 0x00, 0x00, 0x00 }, { 0x3368, 0x00, 0x00, 0x00 },
    { 0x3369, 0x00, 0x00, 0x00 }
};

/* Packed 10-bit Bayer by flips (4.7): index hflip | vflip << 1 */
static const ULONG bayer[4] =
{
    VIDEO_PIX_FMT_SRGGB10P, VIDEO_PIX_FMT_SGRBG10P, VIDEO_PIX_FMT_SGBRG10P, VIDEO_PIX_FMT_SBGGR10P
};

static BOOL xfer(OOP_Class *cl, OOP_Object *dev, UBYTE *w, ULONG wlen, UBYTE *r, ULONG rlen)
{
    struct pHidd_I2CDevice_WriteRead msg =
    {
        ISD(cl)->i2cDevMB + moHidd_I2CDevice_WriteRead, w, wlen, r, rlen
    };

    return (BOOL)OOP_DoMethod(dev, (OOP_Msg)&msg);
}

static BOOL wr8(OOP_Class *cl, struct IMX708Data *d, UWORD reg, UBYTE v)
{
    UBYTE m[3] = { reg >> 8, reg & 0xff, v };

    return xfer(cl, d->dev, m, 3, NULL, 0);
}

static BOOL wr16(OOP_Class *cl, struct IMX708Data *d, UWORD reg, UWORD v)
{
    UBYTE m[4] = { reg >> 8, reg & 0xff, v >> 8, v & 0xff };

    return xfer(cl, d->dev, m, 4, NULL, 0);
}

/* 1 or 2 bytes, MSB first; ~0 on failure */
static ULONG rd(OOP_Class *cl, OOP_Object *dev, UWORD reg, ULONG n)
{
    UBYTE a[2] = { reg >> 8, reg & 0xff }, v[2] = { 0, 0 };

    if (!xfer(cl, dev, a, 2, v, n))
        return ~0U;
    return (n == 2) ? (((ULONG)v[0] << 8) | v[1]) : v[0];
}

static OOP_Object *i2c_dev(OOP_Class *cl, OOP_Object *bus, UBYTE addr)
{
    struct Library *OOPBase = ISD(cl)->cs_OOPBase;
    struct TagItem tags[] =
    {
        { aHidd_I2CDevice_Driver,  (IPTR)bus       },
        { aHidd_I2CDevice_Address, (IPTR)addr << 1 },
        { TAG_DONE,                0               }
    };

    return OOP_NewObject(NULL, CLID_Hidd_I2CDevice, tags);
}

/* Lens: wait until idle, then one position write (6) */
static void lens_write(OOP_Class *cl, struct IMX708Data *d, LONG pos)
{
    UBYTE st = 0x05, busy = 0, m[3] = { 0x03, (pos >> 8) & 0x03, pos & 0xff };
    ULONG i;

    for (i = 0; i < 10; i++)
    {
        if (xfer(cl, d->lens, &st, 1, &busy, 1) && !busy)
            break;
        Delay(1);
    }
    xfer(cl, d->lens, m, 3, NULL, 0);
}

/* Never a jump: 16-code steps, a pause each */
static void lens_move(OOP_Class *cl, struct IMX708Data *d, LONG to)
{
    while (d->lenspos != to)
    {
        if (to > d->lenspos)
            d->lenspos = (to - d->lenspos > LENS_STEP) ? d->lenspos + LENS_STEP : to;
        else
            d->lenspos = (d->lenspos - to > LENS_STEP) ? d->lenspos - LENS_STEP : to;
        lens_write(cl, d, d->lenspos);
    }
}

static void lens_power(OOP_Class *cl, struct IMX708Data *d, BOOL on)
{
    UBYTE m[2] = { 0x02, 0x00 };

    if (!d->lens)
        return;
    if (on)
    {
        xfer(cl, d->lens, m, 2, NULL, 0);
        d->lenspos = LENS_IDLE;
        lens_move(cl, d, d->focus);
    }
    else
    {
        lens_move(cl, d, LENS_IDLE);
        m[1] = 0x01;
        xfer(cl, d->lens, m, 2, NULL, 0);
    }
}

static LONG exp_max(struct IMX708Data *d)
{
    return modes[d->mode].height + d->vblank - EXP_MARGIN;
}

/* Exposure in the mode's steps, inside the frame */
static UWORD exp_reg(struct IMX708Data *d)
{
    const struct imx_mode *m = &modes[d->mode];
    LONG e = d->exposure;

    if (e > exp_max(d))
        e = exp_max(d);
    if (e < m->expmin)
        e = m->expmin;
    return e - (e % m->expstep);
}

OOP_Object *IMX708__Root__New(OOP_Class *cl, OOP_Object *o, struct pRoot_New *msg)
{
    struct Library *OOPBase = ISD(cl)->cs_OOPBase;
    OOP_Object *bus = (OOP_Object *)GetTagData(aHidd_CameraSensor_I2CBus, 0, msg->attrList);
    OOP_Object *dev, *lens;
    UBYTE st = 0x05, v;

    if (!bus || !(dev = i2c_dev(cl, bus, IMX_ADDR)))
        return NULL;
    if (rd(cl, dev, 0x0016, 2) != 0x0708)
    {
        OOP_DisposeObject(dev);
        return NULL;
    }
    o = (OOP_Object *)OOP_DoSuperMethod(cl, o, (OOP_Msg)msg);
    if (!o)
    {
        OOP_DisposeObject(dev);
        return NULL;
    }
    {
        struct IMX708Data *d = OOP_INST_DATA(cl, o);

        d->dev      = dev;
        d->module   = rd(cl, dev, 0x0000, 2);
        d->mode     = 1;
        d->exposure = 1600;
        d->again    = 112;
        d->dgain    = 0x100;
        d->vblank   = modes[1].defvblank;
        d->hflip    = d->vflip = 1;         /* upright as the module is mounted */
        d->focus    = LENS_DEFAULT;
        lens = i2c_dev(cl, bus, LENS_ADDR);
        if (lens && xfer(cl, lens, &st, 1, &v, 1))
            d->lens = lens;
        else if (lens)
            OOP_DisposeObject(lens);
    }
    return o;
}

VOID IMX708__Root__Dispose(OOP_Class *cl, OOP_Object *o, OOP_Msg msg)
{
    struct Library *OOPBase = ISD(cl)->cs_OOPBase;
    struct IMX708Data *d = OOP_INST_DATA(cl, o);

    if (d->lens)
        OOP_DisposeObject(d->lens);
    OOP_DisposeObject(d->dev);
    OOP_DoSuperMethod(cl, o, msg);
}

VOID IMX708__Root__Get(OOP_Class *cl, OOP_Object *o, struct pRoot_Get *msg)
{
    struct IMX708Data *d = OOP_INST_DATA(cl, o);
    ULONG idx;

    if (IS_IF_ATTR(msg->attrID, idx, HiddCameraSensorAB, num_Hidd_CameraSensor_Attrs))
    {
        switch (idx)
        {
        case aoHidd_CameraSensor_Model:
            *msg->storage = (IPTR)((d->module & 0x02) ? ((d->module & 0x80) ? "imx708_wide_noir" : "imx708_wide")
                                                      : ((d->module & 0x80) ? "imx708_noir" : "imx708"));
            return;
        case aoHidd_CameraSensor_Lanes:     *msg->storage = 2; return;
        case aoHidd_CameraSensor_ModeCount: *msg->storage = IMX_MODES; return;
        }
    }
    OOP_DoSuperMethod(cl, o, (OOP_Msg)msg);
}

BOOL IMX708__Hidd_CameraSensor__GetMode(OOP_Class *cl, OOP_Object *o, struct pHidd_CameraSensor_GetMode *msg)
{
    struct IMX708Data *d = OOP_INST_DATA(cl, o);
    const struct imx_mode *m;
    struct CameraSensorMode *out = msg->mode;

    if (msg->index >= IMX_MODES)
        return FALSE;
    m = &modes[msg->index];
    out->width       = m->width;
    out->height      = m->height;
    out->pixelformat = bayer[d->hflip | (d->vflip << 1)];
    out->datatype    = DT_RAW10;
    out->pixelrate   = m->pixelrate;
    out->linelength  = m->linelength;
    out->minvblank   = m->minvblank;
    out->defvblank   = m->defvblank;
    out->linkfreq    = LINK_FREQ;
    return TRUE;
}

/* The mode the controls describe; a new one starts at its default blanking */
static BOOL set_mode(struct IMX708Data *d, ULONG n)
{
    if (n >= IMX_MODES)
        return FALSE;
    if (n != d->mode)
        d->vblank = modes[n].defvblank;
    d->mode = n;
    return TRUE;
}

BOOL IMX708__Hidd_CameraSensor__SetMode(OOP_Class *cl, OOP_Object *o, struct pHidd_CameraSensor_SetMode *msg)
{
    struct IMX708Data *d = OOP_INST_DATA(cl, o);

    return !d->streaming && set_mode(d, msg->index);
}

/* 3: common, PDAF defaults, mode, link, re-mosaic, controls, stream */
BOOL IMX708__Hidd_CameraSensor__Start(OOP_Class *cl, OOP_Object *o, struct pHidd_CameraSensor_Start *msg)
{
    static const UBYTE pdaf[9] = { 0x4C, 0x4C, 0x4C, 0x46, 0x3E, 0x39, 0x36, 0x36, 0x36 };
    struct IMX708Data *d = OOP_INST_DATA(cl, o);
    ULONG i, n = msg->index;

    if (!set_mode(d, n))
        return FALSE;

    for (i = 0; i < sizeof(imx_common) / sizeof(imx_common[0]); i++)
        if (!wr8(cl, d, imx_common[i][0], imx_common[i][1]))
            return FALSE;
    if (rd(cl, d->dev, 0x7B10, 1) == 0x40)
    {
        for (i = 0; i < 54; i++)
        {
            wr8(cl, d, 0x7B10 + i, pdaf[i % 9]);
            wr8(cl, d, 0x7C00 + i, pdaf[8 - (i % 9)]);
        }
    }
    for (i = 0; i < sizeof(imx_modes) / sizeof(imx_modes[0]); i++)
        if (!wr8(cl, d, imx_modes[i][0], imx_modes[i][1 + n]))
            return FALSE;
    wr8(cl, d, 0x030E, 0x01);               /* 450 MHz link */
    wr8(cl, d, 0x030F, 0x2C);
    if (n == 0)
    {
        wr8(cl, d, 0xC429, 2);              /* full resolution: re-mosaic correction */
        wr8(cl, d, 0xC428, 0x00);
    }
    else
        wr8(cl, d, 0xC428, 0x01);
    wr16(cl, d, 0x0204, d->again);
    wr16(cl, d, 0x0340, modes[n].height + d->vblank);
    wr8(cl, d, 0x3100, 0);
    wr16(cl, d, 0x0202, exp_reg(d));
    wr16(cl, d, 0x020E, d->dgain);
    wr8(cl, d, 0x0101, d->hflip | (d->vflip << 1));
    wr16(cl, d, 0x0600, d->test);
    lens_power(cl, d, TRUE);
    d->streaming = wr8(cl, d, 0x0100, 0x01);
    return d->streaming;
}

void IMX708__Hidd_CameraSensor__Stop(OOP_Class *cl, OOP_Object *o, struct pHidd_CameraSensor_Stop *msg)
{
    struct IMX708Data *d = OOP_INST_DATA(cl, o);

    wr8(cl, d, 0x0100, 0x00);
    d->streaming = FALSE;
    lens_power(cl, d, FALSE);
}

BOOL IMX708__Hidd_CameraSensor__QueryControl(OOP_Class *cl, OOP_Object *o, struct pHidd_CameraSensor_QueryControl *msg)
{
    struct IMX708Data *d = OOP_INST_DATA(cl, o);
    const struct imx_mode *m = &modes[d->mode];
    LONG min, max, def;

    switch (msg->id)
    {
    case VIDEO_CID_EXPOSURE:        min = m->expmin; max = exp_max(d); def = 1600; break;
    case VIDEO_CID_ANALOGUE_GAIN:   min = 112; max = 960; def = 112; break;
    case VIDEO_CID_DIGITAL_GAIN:    min = 0x100; max = 0xffff; def = 0x100; break;
    case VIDEO_CID_VBLANK:          min = m->minvblank; max = 0xffff - m->height; def = m->defvblank; break;
    case VIDEO_CID_HBLANK:          min = max = def = m->linelength - m->width; break;
    case VIDEO_CID_PIXEL_RATE:      min = max = def = m->pixelrate; break;
    case VIDEO_CID_LINK_FREQ:       min = max = def = LINK_FREQ; break;
    case VIDEO_CID_HFLIP:
    case VIDEO_CID_VFLIP:           min = 0; max = 1; def = 1; break;
    case VIDEO_CID_TEST_PATTERN:    min = 0; max = 4; def = 0; break;
    case VIDEO_CID_FOCUS_ABSOLUTE:
        if (!d->lens)
            return FALSE;
        min = 0; max = 1023; def = LENS_DEFAULT;
        break;
    default:
        return FALSE;
    }
    if (msg->min) *msg->min = min;
    if (msg->max) *msg->max = max;
    if (msg->def) *msg->def = def;
    return TRUE;
}

BOOL IMX708__Hidd_CameraSensor__GetControl(OOP_Class *cl, OOP_Object *o, struct pHidd_CameraSensor_GetControl *msg)
{
    struct IMX708Data *d = OOP_INST_DATA(cl, o);
    LONG v;

    switch (msg->id)
    {
    case VIDEO_CID_EXPOSURE:        v = d->exposure; break;
    case VIDEO_CID_ANALOGUE_GAIN:   v = d->again; break;
    case VIDEO_CID_DIGITAL_GAIN:    v = d->dgain; break;
    case VIDEO_CID_VBLANK:          v = d->vblank; break;
    case VIDEO_CID_HFLIP:           v = d->hflip; break;
    case VIDEO_CID_VFLIP:           v = d->vflip; break;
    case VIDEO_CID_TEST_PATTERN:    v = d->test; break;
    case VIDEO_CID_FOCUS_ABSOLUTE:
        if (!d->lens)
            return FALSE;
        v = d->focus;
        break;
    default:
        return IMX708__Hidd_CameraSensor__QueryControl(cl, o,
            &(struct pHidd_CameraSensor_QueryControl){ msg->mID, msg->id, NULL, NULL, msg->value });
    }
    *msg->value = v;
    return TRUE;
}

/* Kept, and written at once while streaming; flips only while stopped */
BOOL IMX708__Hidd_CameraSensor__SetControl(OOP_Class *cl, OOP_Object *o, struct pHidd_CameraSensor_SetControl *msg)
{
    struct IMX708Data *d = OOP_INST_DATA(cl, o);
    LONG min, max, v = msg->value;
    struct pHidd_CameraSensor_QueryControl q = { 0, msg->id, &min, &max, NULL };

    if (!IMX708__Hidd_CameraSensor__QueryControl(cl, o, &q) || (min == max))
        return FALSE;
    if (v < min) v = min;
    if (v > max) v = max;

    switch (msg->id)
    {
    case VIDEO_CID_EXPOSURE:
        d->exposure = v;
        return !d->streaming || wr16(cl, d, 0x0202, exp_reg(d));
    case VIDEO_CID_ANALOGUE_GAIN:
        d->again = v;
        return !d->streaming || wr16(cl, d, 0x0204, v);
    case VIDEO_CID_DIGITAL_GAIN:
        d->dgain = v;
        return !d->streaming || wr16(cl, d, 0x020E, v);
    case VIDEO_CID_VBLANK:
        d->vblank = v;
        return !d->streaming || (wr16(cl, d, 0x0340, modes[d->mode].height + v)
                                 && wr16(cl, d, 0x0202, exp_reg(d)));
    case VIDEO_CID_HFLIP:
    case VIDEO_CID_VFLIP:
        if (d->streaming)
            return FALSE;
        if (msg->id == VIDEO_CID_HFLIP)
            d->hflip = v;
        else
            d->vflip = v;
        return TRUE;
    case VIDEO_CID_TEST_PATTERN:
        d->test = v;
        return !d->streaming || wr16(cl, d, 0x0600, v);
    case VIDEO_CID_FOCUS_ABSOLUTE:
        d->focus = v;
        if (d->streaming)
            lens_move(cl, d, v);
        return TRUE;
    }
    return FALSE;
}

/* The superclass and i2c devices must exist before the class is made */
ADD2LIBS((STRPTR)"camera.hidd", 0, static struct Library *, CameraBase);
ADD2LIBS((STRPTR)"i2c.hidd", 0, static struct Library *, I2CBase);

static int IMX708_Init(LIBBASETYPEPTR LIBBASE)
{
    struct Library *OOPBase = LIBBASE->isd.cs_OOPBase;

    LIBBASE->isd.cs_DOSBase = OpenLibrary("dos.library", 36);
    LIBBASE->isd.sensorAB   = OOP_ObtainAttrBase(IID_Hidd_CameraSensor);
    LIBBASE->isd.i2cDevAB   = OOP_ObtainAttrBase(IID_Hidd_I2CDevice);
    LIBBASE->isd.i2cDevMB   = OOP_GetMethodID(IID_Hidd_I2CDevice, 0);
    return LIBBASE->isd.cs_DOSBase && LIBBASE->isd.sensorAB && LIBBASE->isd.i2cDevAB;
}

ADD2INITLIB(IMX708_Init, 0)
