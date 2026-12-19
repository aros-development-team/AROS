/* SPDX-License-Identifier: MIT */
/*
 * Guigfx.mcc: a Zune (MUI) class that shows a picture, scaled to its
 * object. This header describes the interface of Guigfx.mcc 19 by
 * Matthias Bethke (1999-2000); the identifiers, values and structure
 * layouts are kept unchanged so that programs built against it work with
 * this implementation without being rebuilt. See API.md.
 */
#ifndef MUI_GUIGFX_MCC_H
#define MUI_GUIGFX_MCC_H

#ifndef EXEC_TYPES_H
#include <exec/types.h>
#endif
#ifndef GRAPHICS_GFX_H
#include <graphics/gfx.h>
#endif
#ifndef INTUITION_INTUITION_H
#include <intuition/intuition.h>
#endif

#include <libraries/mui.h>
#include <proto/muimaster.h>

#define MUIC_Guigfx  "Guigfx.mcc"
#define GuigfxObject MUI_NewObject(MUIC_Guigfx

#define NEWIMAGE_TAGBASE 0xfec20000

/* Attributes. I: at creation, S: with set(), G: with get(). */
#define MUIA_Guigfx_Picture          (NEWIMAGE_TAGBASE + 0) /* [ISG] APTR, a guigfx.library picture  */
#define MUIA_Guigfx_FileName         (NEWIMAGE_TAGBASE + 1) /* [IS.] STRPTR                           */
#define MUIA_Guigfx_BitmapInfo       (NEWIMAGE_TAGBASE + 2) /* [IS.] struct MUIP_Guigfx_BitMapInfo *  */
#define MUIA_Guigfx_ImageInfo        (NEWIMAGE_TAGBASE + 3) /* [IS.] struct MUIP_Guigfx_ImageInfo *   */
#define MUIA_Guigfx_Transparency     (NEWIMAGE_TAGBASE + 4) /* [ISG] ULONG, NITRF_* flags             */
#define MUIA_Guigfx_TransparentColor (NEWIMAGE_TAGBASE + 5) /* [ISG] ULONG, 0x00RRGGBB                */
#define MUIA_Guigfx_Quality          (NEWIMAGE_TAGBASE + 6) /* [ISG] ULONG, MUIV_Guigfx_Quality_*     */
#define MUIA_Guigfx_ScaleMode        (NEWIMAGE_TAGBASE + 7) /* [ISG] ULONG, NISMF_* flags             */
#define MUIA_Guigfx_ShowRect         (NEWIMAGE_TAGBASE + 8) /* [ISG] struct Rect32 *                  */

#define MUIV_Guigfx_Quality_Low    0
#define MUIV_Guigfx_Quality_Medium 1
#define MUIV_Guigfx_Quality_High   2
#define MUIV_Guigfx_Quality_Best   3

/* Scale mode bits */
#define NISMB_SCALEUP            0  /* the picture may grow             */
#define NISMB_SCALEDOWN          1  /* the picture may shrink           */
#define NISMB_KEEPASPECT_PICTURE 2  /* keep the picture's proportions   */
#define NISMB_KEEPASPECT_SCREEN  3  /* correct for the screen's pixels  */

#define NISMF_NONE               0
#define NISMF_SCALEUP            (1 << NISMB_SCALEUP)
#define NISMF_SCALEDOWN          (1 << NISMB_SCALEDOWN)
#define NISMF_KEEPASPECT_PICTURE (1 << NISMB_KEEPASPECT_PICTURE)
#define NISMF_KEEPASPECT_SCREEN  (1 << NISMB_KEEPASPECT_SCREEN)
#define NISMF_SCALEFREE          (NISMF_SCALEUP | NISMF_SCALEDOWN)
#define NISMF_KEEPASPECT         (NISMF_KEEPASPECT_PICTURE | NISMF_KEEPASPECT_SCREEN)
#define NISMF_SCALEMASK          0x0f

/* Transparency bits */
#define NITRB_MASK 0                /* the picture's own mask or alpha      */
#define NITRB_RGB  1                /* the colour MUIA_Guigfx_TransparentColor */
#define NITRF_MASK (1 << NITRB_MASK)
#define NITRF_RGB  (1 << NITRB_RGB)

/* MUIA_Guigfx_BitmapInfo */
#define NEWIMAGE_BITMAPINFO_VERSION 1

struct MUIP_Guigfx_BitMapInfo
{
    UWORD          Version;     /* NEWIMAGE_BITMAPINFO_VERSION          */
    UWORD          pad;         /* 0                                    */
    struct BitMap *Bitmap;      /* the bitmap to show                   */
    ULONG         *ColorTable;  /* RGB32 triplets or MUIV_Guigfx_*Palette */
    PLANEPTR       Mask;        /* optional mask plane, may be NULL     */
    UWORD          AspectX, AspectY; /* optional pixel aspect           */
};

/* MUIA_Guigfx_ImageInfo */
#define NEWIMAGE_IMAGEINFO_VERSION 1

struct MUIP_Guigfx_ImageInfo
{
    UWORD         Version;      /* NEWIMAGE_IMAGEINFO_VERSION           */
    UWORD         pad;          /* 0                                    */
    struct Image *Image;        /* the Intuition image to show          */
    ULONG        *ColorTable;   /* RGB32 triplets or MUIV_Guigfx_*Palette */
};

/* Special values of ColorTable */
#define MUIV_Guigfx_WBPalette      (-1)   /* the Workbench screen's palette */
#define MUIV_Guigfx_GreyPalette    (-3)   /* a grey ramp                    */
#define MUIV_Guigfx_CurrentPalette (-5)   /* the object's screen's palette  */

#endif /* MUI_GUIGFX_MCC_H */
