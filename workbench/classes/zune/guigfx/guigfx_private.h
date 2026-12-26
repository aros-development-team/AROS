/* SPDX-License-Identifier: MIT */
#ifndef GUIGFX_PRIVATE_H
#define GUIGFX_PRIVATE_H
#include "Guigfx_mcc.h"

#define GG_VERSION 20
#define GG_REVISION 0

struct Data
{
    Object *self;
    UBYTE *src;                 /* the picture, w x h A,R,G,B, owned    */
    LONG sw, sh;
    BOOL src_alpha;             /* it has a mask or alpha of its own    */
    LONG ax, ay;                /* its pixel aspect                     */
    struct Library *guiGfxBase;
    APTR gpic;                  /* guigfx.library picture, if any       */
    BOOL gpic_own;              /* made by us for OM_GET                */
    ULONG quality, transparency, transcolor, scalemode;
    struct Rect32 rect;         /* the part shown; Max exclusive        */
    LONG cw, ch;                /* natural size of that part            */
    ULONG gen;                  /* counts changes of the four above     */
    UBYTE *eff;                 /* src with the alpha transparency asks */
    ULONG eff_gen;
    BOOL eff_blend;             /* eff has pixels to blend              */
    UBYTE *cache;               /* eff's part scaled for the object     */
    LONG cache_w, cache_h;
    ULONG cache_gen;
    int cache_filter;
    BOOL setup;
};

#endif
