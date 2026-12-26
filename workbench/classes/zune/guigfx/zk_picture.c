/* SPDX-License-Identifier: MIT */
/* zk_picture: see zk_picture.h. */
#include <exec/memory.h>
#include <datatypes/datatypes.h>
#include <datatypes/datatypesclass.h>
#include <datatypes/pictureclass.h>
#include <intuition/gadgetclass.h>
#include <proto/exec.h>
#include <proto/intuition.h>
#include <clib/alib_protos.h>
#include <proto/datatypes.h>
#include "zk_picture.h"
#include "zk_picture_core.h"

static UBYTE *load(const char *file, LONG *w, LONG *h, struct zk_picture_info *info);

UBYTE *zk_picture_load(const char *file, LONG *w, LONG *h)
{
    return load(file, w, h, NULL);
}

UBYTE *zk_picture_load_info(const char *file, LONG *w, LONG *h, struct zk_picture_info *info)
{
    struct zk_picture_info none;
    return load(file, w, h, info ? info : &none);
}

/* info NULL: as zk_picture_load() always did, masks are not used. */
static UBYTE *load(const char *file, LONG *w, LONG *h, struct zk_picture_info *info)
{
    struct BitMapHeader *bmh = NULL;
    UBYTE *px = NULL;
    Object *o;

    *w = *h = 0;
    if (info) {
        info->aspect_x = info->aspect_y = 1;
        info->transparent = FALSE;
    }
    o = NewDTObject((APTR)file, DTA_GroupID, GID_PICTURE, PDTA_DestMode, PMODE_V43, PDTA_Remap, FALSE,
                    TAG_DONE);
    if (o) {
        GetDTAttrs(o, PDTA_BitMapHeader, (IPTR)&bmh, TAG_DONE);
        if (bmh && bmh->bmh_Width > 0 && bmh->bmh_Height > 0 &&
            bmh->bmh_Width <= 32767 && bmh->bmh_Height <= 32767) {
            size_t n = (size_t)bmh->bmh_Width * bmh->bmh_Height, i;

            px = AllocVec(n * 4, MEMF_CLEAR);
            if (px) {
                struct pdtBlitPixelArray m;

                DoMethod(o, DTM_PROCLAYOUT, (IPTR)NULL, 1);
                m.MethodID = PDTM_READPIXELARRAY;
                m.pbpa_PixelData = px;
                m.pbpa_PixelFormat = PBPAFMT_ARGB;
                m.pbpa_PixelArrayMod = bmh->bmh_Width * 4;
                m.pbpa_Left = m.pbpa_Top = 0;
                m.pbpa_Width = bmh->bmh_Width;
                m.pbpa_Height = bmh->bmh_Height;
                if (DoMethodA(o, (Msg)&m)) {
                    *w = bmh->bmh_Width;
                    *h = bmh->bmh_Height;
                    if (bmh->bmh_Masking != mskHasAlpha)
                        for (i = 0; i < n; i++)
                            px[i * 4] = 255;
                    if (info) {
                        PLANEPTR mask = NULL;
                        ULONG *cregs = NULL;
                        IPTR ncolors = 0;

                        info->aspect_x = bmh->bmh_XAspect ? bmh->bmh_XAspect : 1;
                        info->aspect_y = bmh->bmh_YAspect ? bmh->bmh_YAspect : 1;
                        if (bmh->bmh_Masking == mskHasMask || bmh->bmh_Masking == mskHasTransparentColor) {
                            GetDTAttrs(o, PDTA_MaskPlane, (IPTR)&mask, PDTA_CRegs, (IPTR)&cregs,
                                       PDTA_NumColors, (IPTR)&ncolors, TAG_DONE);
                            if (mask)
                                zk_picture_mask(px, *w, *h, mask, ((*w + 15) >> 4) << 1);
                            else if (bmh->bmh_Masking == mskHasTransparentColor && cregs
                                     && bmh->bmh_Transparent < ncolors) {
                                ULONG *c = cregs + 3 * bmh->bmh_Transparent;
                                zk_picture_key(px, (long)n, ((c[0] >> 8) & 0xff0000) | ((c[1] >> 16) & 0xff00) | (c[2] >> 24));
                            }
                        }
                        info->transparent = zk_picture_has_alpha(px, (long)n);
                    }
                } else {
                    FreeVec(px);
                    px = NULL;
                }
            }
        }
        DisposeDTObject(o);
    }
    return px;
}
