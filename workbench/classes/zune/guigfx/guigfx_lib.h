/* SPDX-License-Identifier: MIT */
/* The few guigfx.library calls Guigfx.mcc makes, declared here so that the
 * class builds with any SDK. Offsets and registers are those of
 * guigfx_lib.fd (guigfx.library 15 and later); values from guigfx.h and
 * render.h. guigfx.library is opened only for MUIA_Guigfx_Picture. */
#ifndef GUIGFX_LIB_H
#define GUIGFX_LIB_H

#include <exec/types.h>
#include <utility/tagitem.h>
#include <aros/libcall.h>

#define GG_GGFX_Dummy        (4567 + TAG_USER)
#define GG_GGFX_AspectX      (GG_GGFX_Dummy + 6)
#define GG_GGFX_AspectY      (GG_GGFX_Dummy + 7)
#define GG_GGFX_PixelFormat  (GG_GGFX_Dummy + 8)
#define GG_GGFX_Independent  (GG_GGFX_Dummy + 28)

#define GG_PICATTR_Dummy        (123 + TAG_USER)
#define GG_PICATTR_Width        (GG_PICATTR_Dummy + 0)
#define GG_PICATTR_Height       (GG_PICATTR_Dummy + 1)
#define GG_PICATTR_RawData      (GG_PICATTR_Dummy + 2)
#define GG_PICATTR_PixelFormat  (GG_PICATTR_Dummy + 3)
#define GG_PICATTR_AspectX      (GG_PICATTR_Dummy + 4)
#define GG_PICATTR_AspectY      (GG_PICATTR_Dummy + 5)
#define GG_PICATTR_AlphaPresent (GG_PICATTR_Dummy + 6)

#define GG_PICMTHD_RENDER 2
#define GG_PIXFMT_0RGB_32 32     /* (1 << PIXFMTB_RGB) + 0: one ULONG 0xAARRGGBB a pixel */

#define GG_MakePictureA(base, data, w, h, tags) \
    AROS_LC4(APTR, MakePictureA, \
        AROS_LCA(APTR, (data), A0), AROS_LCA(UWORD, (w), D0), AROS_LCA(UWORD, (h), D1), \
        AROS_LCA(struct TagItem *, (tags), A1), \
        struct Library *, (base), 5, GuiGFX)

#define GG_ClonePictureA(base, pic, tags) \
    AROS_LC2(APTR, ClonePictureA, \
        AROS_LCA(APTR, (pic), A0), AROS_LCA(struct TagItem *, (tags), A1), \
        struct Library *, (base), 8, GuiGFX)

#define GG_DeletePicture(base, pic) \
    AROS_LC1NR(void, DeletePicture, \
        AROS_LCA(APTR, (pic), A0), \
        struct Library *, (base), 9, GuiGFX)

#define GG_DoPictureMethodA(base, pic, method, args) \
    AROS_LC3(ULONG, DoPictureMethodA, \
        AROS_LCA(APTR, (pic), A0), AROS_LCA(ULONG, (method), D0), AROS_LCA(IPTR *, (args), A1), \
        struct Library *, (base), 23, GuiGFX)

#define GG_GetPictureAttrsA(base, pic, tags) \
    AROS_LC2(ULONG, GetPictureAttrsA, \
        AROS_LCA(APTR, (pic), A0), AROS_LCA(struct TagItem *, (tags), A1), \
        struct Library *, (base), 24, GuiGFX)

#endif
