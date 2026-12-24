/*
    Copyright (C) 2026, The AROS Development Team. All rights reserved.

    Desc: Video bitmap class for the AMDGPU hidd: decode targets, whose
          buffers the decoder in radeonsi.amdd makes and writes.
*/

#define __OOP_NOATTRBASES__

#include <proto/exec.h>
#include <proto/oop.h>
#include <proto/utility.h>
#include <exec/memory.h>
#include <aros/symbolsets.h>
#include <hidd/gfx.h>
#include <oop/oop.h>

#include <string.h>

#include "amdgpu_intern.h"

#include LC_LIBDEFS_FILE

static OOP_AttrBase HiddBitMapAttrBase;

static struct OOP_ABDescr attrbases[] =
{
    {IID_Hidd_BitMap,   &HiddBitMapAttrBase },
    {NULL,              NULL                }
};

OOP_Object *AmdgpuVideoBM__Root__New(OOP_Class *cl, OOP_Object *o, struct pRoot_New *msg)
{
    o = (OOP_Object *)OOP_DoSuperMethod(cl, o, (OOP_Msg)msg);
    if (o)
    {
        struct VideoBitmapData *data = OOP_INST_DATA(cl, o);
        IPTR width = 0, height = 0, buffers = 1, videofmt = 0, target = FALSE;
        ULONG i;

        memset(data, 0, sizeof(*data));
        OOP_GetAttr(o, aHidd_BitMap_Width, &width);
        OOP_GetAttr(o, aHidd_BitMap_Height, &height);
        OOP_GetAttr(o, aHidd_BitMap_Buffers, &buffers);
        OOP_GetAttr(o, aHidd_BitMap_VideoFormat, &videofmt);
        OOP_GetAttr(o, aHidd_BitMap_DecodeTarget, &target);

        if (target && buffers && buffers <= AMDGPU_MAX_VIDEO_BUFFERS)
        {
            for (i = 0; i < buffers; i++)
            {
                data->target[i] = HIDDAmdgpuDecodeTargetAlloc(XSD(cl), videofmt, width, height);
                if (!data->target[i])
                    break;
                data->nbufs++;
            }
        }
        if (!data->nbufs || data->nbufs != buffers)
        {
            OOP_MethodID disp_mid = OOP_GetMethodID(IID_Root, moRoot_Dispose);

            OOP_CoerceMethod(cl, o, (OOP_Msg)&disp_mid);
            o = NULL;
        }
    }
    return o;
}

VOID AmdgpuVideoBM__Root__Dispose(OOP_Class *cl, OOP_Object *o, OOP_Msg msg)
{
    struct VideoBitmapData *data = OOP_INST_DATA(cl, o);
    ULONG i;

    for (i = 0; i < data->nbufs; i++)
        HIDDAmdgpuDecodeTargetFree(XSD(cl), data->target[i]);
    data->nbufs = 0;
    OOP_DoSuperMethod(cl, o, msg);
}

BOOL AmdgpuVideoBM__Hidd_BitMap__LockBuffer(OOP_Class *cl, OOP_Object *o, struct pHidd_BitMap_LockBuffer *msg)
{
    struct VideoBitmapData *data = OOP_INST_DATA(cl, o);
    ULONG offsets[2] = { 0, 0 };
    UBYTE *addr = NULL;
    ULONG pitch = 0;

    if (msg->buffer >= data->nbufs
        || !HIDDAmdgpuDecodeTargetLock(XSD(cl), data->target[msg->buffer], &addr, &pitch, offsets))
        return FALSE;
    if (msg->addressReturn)
        *msg->addressReturn = addr;
    if (msg->pitchReturn)
        *msg->pitchReturn = pitch;
    if (msg->planeOffsets)
    {
        msg->planeOffsets[0] = offsets[0];
        msg->planeOffsets[1] = offsets[1];
    }
    return TRUE;
}

VOID AmdgpuVideoBM__Hidd_BitMap__UnlockBuffer(OOP_Class *cl, OOP_Object *o, struct pHidd_BitMap_UnlockBuffer *msg)
{
    struct VideoBitmapData *data = OOP_INST_DATA(cl, o);

    /* an empty rectangle: the buffer was only read */
    if (msg->buffer < data->nbufs)
        HIDDAmdgpuDecodeTargetUnlock(XSD(cl), data->target[msg->buffer],
            !msg->dirty || (msg->dirty->MaxX >= msg->dirty->MinX && msg->dirty->MaxY >= msg->dirty->MinY));
}

/* The decode target of a buffer, for the decoder (struct amdd_host decode_target) */
APTR HIDDAmdgpuVideoBMTarget(struct Amdgpu_staticdata *sd, OOP_Object *bm, ULONG buffer)
{
    struct VideoBitmapData *data;

    if (!bm || OOP_OCLASS(bm) != sd->amdgpuvideobmclass)
        return NULL;
    data = OOP_INST_DATA(OOP_OCLASS(bm), bm);
    return (buffer < data->nbufs) ? data->target[buffer] : NULL;
}

static int AmdgpuVideoBM_Init(LIBBASETYPEPTR LIBBASE)
{
    return OOP_ObtainAttrBases(attrbases);
}

static int AmdgpuVideoBM_Expunge(LIBBASETYPEPTR LIBBASE)
{
    OOP_ReleaseAttrBases(attrbases);
    return TRUE;
}

ADD2INITLIB(AmdgpuVideoBM_Init, 0)
ADD2EXPUNGELIB(AmdgpuVideoBM_Expunge, 0)
