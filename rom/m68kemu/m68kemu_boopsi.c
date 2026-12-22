/*
    Copyright (C) 2026, The AROS Development Team. All rights reserved.

    68k programs using native BOOPSI classes (ReAction): class libraries,
    objects, methods and attributes.

    A native object is handed to the program as an m68k stand-in: an
    m68k _Object header whose class is an m68k IClass, and a Gadget-sized
    body. The class's dispatcher hook points at a vector of the "boopsi"
    pseudo library, so amiga.lib DoMethod() lands in m68k_boopsi_dispatch,
    which runs the method on the native object. Label nodes of the classes
    that keep lists are m68k Nodes standing in for the native nodes; the
    program links them into its own lists, and a native copy of such a list
    is built when it is passed to a gadget.
*/

#include <aros/debug.h>
#include <aros/libcall.h>
#include <aros/asmcall.h>
#include <exec/types.h>
#include <exec/memory.h>
#include <exec/lists.h>
#include <graphics/layers.h>
#include <intuition/intuition.h>
#include <intuition/screens.h>
#include <intuition/classes.h>
#include <intuition/classusr.h>
#include <intuition/gadgetclass.h>
#include <intuition/cghooks.h>
#include <intuition/imageclass.h>
#include <intuition/icclass.h>
#include <libraries/gadtools.h>
#include <reaction/reaction.h>
#include <classes/window.h>
#include <gadgets/layout.h>
#include <gadgets/string.h>
#include <gadgets/space.h>
#include <gadgets/chooser.h>
#include <gadgets/listbrowser.h>
#include <gadgets/clicktab.h>
#include <gadgets/radiobutton.h>
#include <gadgets/button.h>
#include <gadgets/speedbar.h>
#include <images/label.h>
#include <datatypes/datatypes.h>
#include <datatypes/datatypesclass.h>
#include <datatypes/pictureclass.h>
#include <proto/exec.h>
#include <proto/intuition.h>
#include <proto/utility.h>
#include <proto/alib.h>
#include <proto/datatypes.h>
#include <string.h>

#include "m68kemu_intern.h"
#include "m68kemu_thunks.h"
#include "m68kemu_shadow.h"
#include "m68kemu_offsets.h"

void *shadow_lookup(struct M68KEmuContext *ctx, ULONG m68k_addr);
void  shadow_remove(struct M68KEmuContext *ctx, ULONG m68k_addr);
ULONG shadow_register(struct M68KEmuContext *ctx, ULONG m68k_addr, void *native, UWORD type);
ULONG m68k_window_shadow(struct M68KEmuContext *ctx, struct Window *w);

#define SHADOW_BOBJ   31
#define SHADOW_BCLASS 32
#define SHADOW_BNODE  33
#define SHADOW_DTBITMAP 16     /* RDT1: a BitMap a datatype object owns, shown in BitMap layout; FreeBitMap() leaves it */
#define BITMAP_PLANE_CAP (4UL << 20)  /* at most this many plane bytes copied for one BitMap */

/* m68k layouts */
#define O_HEADER      12        /* struct _Object: MinNode, o_Class */
#define O_BODY        64        /* Gadget mirror and room for a subclass peek */
#define CL_SIZE       52        /* struct IClass */
#define CL_ENTRY      8         /* cl_Dispatcher.h_Entry */
#define CL_ID         28
#define NODE_SIZE     16        /* struct Node, padded */
#define G_GADGETID    38

/* kinds of class library: which functions it has after GetClass */
enum { CK_PLAIN, CK_LAYOUT, CK_NODES, CK_NODES_N, CK_LISTBROWSER };

/* ---------------------------------------------------------------------- */
/* lookups                                                                */

static ULONG native_to_m68k(struct M68KEmuContext *ctx, APTR native, UWORD type)
{
    for (UWORD i = 0; i < ctx->num_shadows; i++)
        if (!ctx->shadow_map[i].saved_addr_only && ctx->shadow_map[i].native_ptr == native &&
            (!type || ctx->shadow_map[i].type == type))
            return ctx->shadow_map[i].m68k_addr;
    return 0;
}

static struct M68KBoopsiObj *bobj_of(struct M68KEmuContext *ctx, ULONG m68k)
{
    for (int i = 0; i < M68KEMU_MAX_BOBJS; i++)
        if (ctx->bobjs[i].m68k == m68k && m68k)
            return &ctx->bobjs[i];
    return NULL;
}

/* The record of the i-th class the program made (i < num_m68kclasses, or
   the next one once class_room() said there is room) */
static struct M68KClassRec *class_slot(struct M68KEmuContext *ctx, UWORD i)
{
    return i < M68KEMU_CLASS_BLOCK ? &ctx->m68kclasses[i]
                                   : &ctx->m68kclass_more[i / M68KEMU_CLASS_BLOCK - 1][i % M68KEMU_CLASS_BLOCK];
}

/* Room for one more class: a new block of records when the last is full.
   FALSE, with nothing changed, at the last block or without memory for one;
   the records there are stay where they are either way. */
static BOOL class_room(struct M68KEmuContext *ctx)
{
    UWORD n = ctx->num_m68kclasses, b = n / M68KEMU_CLASS_BLOCK;

    if (n >= M68KEMU_CLASS_BLOCK * M68KEMU_CLASS_BLOCKS)
        return FALSE;
    if (b && !ctx->m68kclass_more[b - 1] &&
        !(ctx->m68kclass_more[b - 1] = (struct M68KClassRec *)AllocVec(M68KEMU_CLASS_BLOCK * sizeof(struct M68KClassRec),
                                                                       MEMF_ANY | MEMF_CLEAR)))
        return FALSE;
    return TRUE;
}

/* The record of a freed class goes: the last record takes its place, and the
   hook of its class follows it. A block emptied this way is kept for reuse. */
static void class_drop(struct M68KEmuContext *ctx, struct M68KClassRec *rec)
{
    struct M68KClassRec *last = class_slot(ctx, --ctx->num_m68kclasses);

    *rec = *last;
    if (rec != last)
        rec->native->cl_Dispatcher.h_Data = rec;
}

/* a class the program made, and the body its objects need */
static struct M68KClassRec *class_rec(struct M68KEmuContext *ctx, Class *cl)
{
    for (UWORD i = 0; cl && i < ctx->num_m68kclasses; i++)
    {
        struct M68KClassRec *r = class_slot(ctx, i);

        if (r->native == cl)
            return r;
    }
    return NULL;
}

/* rootclass keeps no instance data and is no gadget: a 68k class built
   directly on it finds its own data at offset 0 of the object, as on the
   Amiga (a 68k root that allocates its objects itself sizes them so), and
   such objects get no Gadget mirror. Every other native class keeps the
   mirror body. */
static BOOL mirror_free(Class *cl)
{
    return cl && !cl->cl_Super && cl->cl_ID && !strcmp((const char *)cl->cl_ID, "rootclass");
}

/* the first native class of a class chain (the chain of a 68k class ends in one) */
static Class *native_base(struct M68KEmuContext *ctx, Class *cl)
{
    while (cl && class_rec(ctx, cl))
        cl = cl->cl_Super;
    return cl;
}

static ULONG class_body(struct M68KEmuContext *ctx, Class *cl)
{
    struct M68KClassRec *r;
    Class *start = cl;

    for (; cl; cl = cl->cl_Super)
        if ((r = class_rec(ctx, cl)))
            return r->body;
    return mirror_free(start) ? 0 : O_BODY;
}

/* the m68k IClass standing in for a native class */
static ULONG m68k_class_of(struct M68KEmuContext *ctx, Class *cl)
{
    ULONG mc;
    int i;

    if (!cl)
        return 0;
    if ((mc = native_to_m68k(ctx, cl, SHADOW_BCLASS)))
        return mc;
    if (!ctx->boopsi_base)
        return 0;
    if (!(mc = M68KEmu_HeapAlloc(ctx, CL_SIZE + 64, MEMF_CLEAR)))
        return 0;
    memset(ctx->mem + mc, 0, CL_SIZE + 64);
    m68k_write32(ctx, mc + CL_ENTRY, ctx->boopsi_base - 30);
    if (cl->cl_ID)
    {
        strncpy((char *)ctx->mem + mc + CL_SIZE, cl->cl_ID, 63);
        m68k_write32(ctx, mc + CL_ID, mc + CL_SIZE);
    }
    if (!shadow_register(ctx, mc, cl, SHADOW_BCLASS))
    {
        M68KEmu_HeapFree(ctx, mc, CL_SIZE + 64);
        return 0;
    }
    for (i = 0; i < M68KEMU_MAX_BCLASSES; i++)
        if (!ctx->bclasses[i]) { ctx->bclasses[i] = mc; break; }
    return mc;
}

/* the m68k stand-in for a native object, made on first sight */
static ULONG m68k_object_of(struct M68KEmuContext *ctx, Object *o)
{
    ULONG stub, mo, mc, body;
    int i;

    if (!o)
        return 0;
    if ((mo = native_to_m68k(ctx, o, SHADOW_BOBJ)))
        return mo;
    mc = m68k_class_of(ctx, OCLASS(o));
    body = class_body(ctx, OCLASS(o));
    if (!(stub = M68KEmu_HeapAlloc(ctx, O_HEADER + body, MEMF_CLEAR)))
        return 0;
    memset(ctx->mem + stub, 0, O_HEADER + body);
    mo = stub + O_HEADER;
    m68k_write32(ctx, mo - 4, mc);
    if (!shadow_register(ctx, mo, o, SHADOW_BOBJ))
    {
        M68KEmu_HeapFree(ctx, stub, 0);
        return 0;
    }
    for (i = 0; i < M68KEMU_MAX_BOBJS; i++)
        if (!ctx->bobjs[i].m68k)
        {
            memset(&ctx->bobjs[i], 0, sizeof(ctx->bobjs[i]));
            ctx->bobjs[i].m68k = mo;
            ctx->bobjs[i].native = o;
            break;
        }
    return mo;
}

static void sync_gadget(struct M68KEmuContext *ctx, ULONG mo, Object *o)
{
    struct Gadget *g = (struct Gadget *)o;

    if (mirror_free(native_base(ctx, OCLASS(o))))
        return;   /* no Gadget mirror: the body is the 68k classes' own data */
    m68k_write16(ctx, mo + 4, (UWORD)g->LeftEdge);
    m68k_write16(ctx, mo + 6, (UWORD)g->TopEdge);
    m68k_write16(ctx, mo + 8, (UWORD)g->Width);
    m68k_write16(ctx, mo + 10, (UWORD)g->Height);
    m68k_write16(ctx, mo + 12, g->Flags);
    m68k_write16(ctx, mo + G_GADGETID, g->GadgetID);
}

/* RDT1: what a datatype object's attributes were shown as goes with it:
   the BitMap stand-ins (its BitMaps are its own, native code frees them)
   and the 68k copies of its header, pen table and source palette */
/* RDT1/RDT2: let go of one BitMap slot of a datatype object (0 PDTA_BitMap,
   1 PDTA_DestBitMap). The stand-in and its plane snapshot belong to the
   slot that made them (dt_own); when the other slot shows the same native
   BitMap through the same stand-in, ownership passes to it and nothing is
   freed; otherwise the stand-in leaves the shadow table and the snapshot
   the heap (the native BitMap is the class's: it frees it). */
static void dt_slot_release(struct M68KEmuContext *ctx, struct M68KBoopsiObj *b, int slot)
{
    const struct M68KStructLayout *bl = shadow_find_layout("BitMap");
    ULONG m = b->dt_bm[slot];
    int other = !slot;

    if (!m)
        return;
    if (b->dt_bm[other] == m)
    {
        if (b->dt_own[slot])
        {
            b->dt_own[other] = 1;
            b->dt_planes[other] = b->dt_planes[slot];
            b->dt_planesize[other] = b->dt_planesize[slot];
        }
    }
    else if (b->dt_own[slot])
    {
        for (UWORD k = 0; bl && k < ctx->num_shadows; k++)
            if (ctx->shadow_map[k].m68k_addr == m && ctx->shadow_map[k].type == SHADOW_DTBITMAP)
            {
                shadow_destroy(ctx, bl, m);
                break;
            }
        if (b->dt_planes[slot])
            M68KEmu_HeapFree(ctx, b->dt_planes[slot], 0);
    }
    b->dt_bm[slot] = b->dt_planes[slot] = b->dt_planesize[slot] = 0;
    b->dt_own[slot] = 0;
}

static void dt_forget(struct M68KEmuContext *ctx, struct M68KBoopsiObj *b)
{
    dt_slot_release(ctx, b, 0);
    dt_slot_release(ctx, b, 1);
    if (b->dt_bmh)
        M68KEmu_HeapFree(ctx, b->dt_bmh, 0);
    if (b->dt_colors)
        M68KEmu_HeapFree(ctx, b->dt_colors, 0);
    for (int slot = 0; slot < 2; slot++)
        if (b->dt_palette[slot])
        {
            M68KEmu_HeapFree(ctx, b->dt_palette[slot], 0);
            b->dt_palette[slot] = b->dt_palettesize[slot] = 0;
        }
    b->dt_bmh = b->dt_colors = b->dt_colorsize = 0;
}

static void forget_object(struct M68KEmuContext *ctx, ULONG mo)
{
    struct M68KBoopsiObj *b = bobj_of(ctx, mo);
    if (b)
    {
        dt_forget(ctx, b);
        for (int i = 0; i < 8; i++)
            FreeVec(b->owned[i]);
        memset(b, 0, sizeof(*b));
    }
    shadow_remove(ctx, mo);
}

/* An inner dispatcher may already have removed this object's shadow. */
static void finish_object_dispose(struct M68KEmuContext *ctx, ULONG mo, APTR object)
{
    if (!mo || (APTR)shadow_lookup(ctx, mo) != object)
        return;

    BOOL stand_in = native_to_m68k(ctx, object, SHADOW_BOBJ) == mo;
    forget_object(ctx, mo);
    if (stand_in)
        M68KEmu_HeapFree(ctx, mo - O_HEADER, 0);
}

/* A superclass call must leave the stand-in alive until the outer 68k
   destructor has returned, even if the native object is already gone. */
static BOOL object_dispose_active(const struct M68KTaskState *ts, APTR object)
{
    for (UWORD i = 0; i < ts->msgdepth; i++)
        if (ts->msgstack[i].obj == object && ((Msg)ts->msgstack[i].native)->MethodID == OM_DISPOSE)
            return TRUE;
    return FALSE;
}

/* a native value read back by the program */
static ULONG value_to_m68k(struct M68KEmuContext *ctx, IPTR v)
{
    ULONG m;

    if (!v)
        return 0;
    if (v >= (IPTR)ctx->mem && v < (IPTR)ctx->mem + ctx->mem_size)
        return (ULONG)(v - (IPTR)ctx->mem);
    if ((m = native_to_m68k(ctx, (APTR)v, 0)))
        return m;
    if ((v >> 32) == 0 || (v >> 32) == 0xFFFFFFFF)
        return (ULONG)v;
    return m68k_bptr_out(ctx, (BPTR)v);
}

/* a buffer that belongs to an object, for values read back by address */
static ULONG obj_buffer(struct M68KEmuContext *ctx, ULONG mo, ULONG *slot, ULONG *slotsize, ULONG size)
{
    if (*slot && *slotsize >= size)
        return *slot;
    if (*slot)
        M68KEmu_HeapFree(ctx, *slot, 0);
    *slot = M68KEmu_HeapAlloc(ctx, size, MEMF_CLEAR);
    *slotsize = *slot ? size : 0;
    return *slot;
}

/* ---------------------------------------------------------------------- */
/* tag data with a structure behind it                                     */

static APTR keep(struct M68KEmuContext *ctx, ULONG mo, APTR p)
{
    struct M68KBoopsiObj *b = bobj_of(ctx, mo);
    struct M68KTaskState *ts;
    if (!p)
        return p;
    if (b)
    {
        for (int i = 0; i < 8; i++)
            if (!b->owned[i]) { b->owned[i] = p; return p; }
        return m68k_keep_forever(ctx, p);
    }
    /* no object yet: held by the task until NewObjectA has one */
    ts = m68k_ts(ctx);
    if (ts->nstash < 16)
        ts->stash[ts->nstash++] = p;
    else
        m68k_keep_forever(ctx, p);
    return p;
}

/* the copies stashed since `from` go to the object (0: stay with the program) */
static void keep_adopt(struct M68KEmuContext *ctx, UWORD from, ULONG mo)
{
    struct M68KTaskState *ts = m68k_ts(ctx);
    while (ts->nstash > from)
    {
        APTR p = ts->stash[--ts->nstash];
        ts->stash[ts->nstash] = NULL;
        if (mo)
            keep(ctx, mo, p);
        else
            m68k_keep_forever(ctx, p);
    }
}

static void keep_discard(struct M68KEmuContext *ctx, UWORD from)
{
    struct M68KTaskState *ts = m68k_ts(ctx);
    while (ts->nstash > from)
    {
        FreeVec(ts->stash[--ts->nstash]);
        ts->stash[ts->nstash] = NULL;
    }
}

static struct NewMenu *newmenu_in(struct M68KEmuContext *ctx, ULONG nm)
{
    struct NewMenu *native;
    ULONG p;
    int n = 0, i;

    for (p = nm; ctx->mem[p] != NM_END && n < 1024; p += 20) n++;
    if (!(native = AllocVec((n + 1) * sizeof(struct NewMenu), MEMF_CLEAR)))
        return NULL;
    for (i = 0, p = nm; i < n; i++, p += 20)
    {
        ULONG lab = m68k_read32(ctx, p + 2), key = m68k_read32(ctx, p + 6);
        native[i].nm_Type = ctx->mem[p];
        native[i].nm_Label = lab == 0xFFFFFFFF ? NM_BARLABEL : (CONST_STRPTR)m68k_to_host(ctx, lab);
        native[i].nm_CommKey = key ? (CONST_STRPTR)m68k_to_host(ctx, key) : NULL;
        native[i].nm_Flags = m68k_read16(ctx, p + 10);
        native[i].nm_MutualExclude = m68k_read32(ctx, p + 12);
        native[i].nm_UserData = (APTR)(IPTR)m68k_read32(ctx, p + 16);
    }
    native[n].nm_Type = NM_END;
    return native;
}

static struct ColumnInfo *columninfo_in(struct M68KEmuContext *ctx, ULONG ci)
{
    struct ColumnInfo *native;
    int n = 0, i;

    while (n < 64 && (WORD)m68k_read16(ctx, ci + n * 10) != -1) n++;
    if (!(native = AllocVec((n + 1) * sizeof(struct ColumnInfo), MEMF_CLEAR)))
        return NULL;
    for (i = 0; i < n; i++)
    {
        ULONG p = ci + i * 10;
        native[i].ci_Width = (WORD)m68k_read16(ctx, p);
        native[i].ci_Title = (STRPTR)m68k_to_host(ctx, m68k_read32(ctx, p + 2));
        native[i].ci_Flags = m68k_read32(ctx, p + 6);
    }
    native[n].ci_Width = -1;
    return native;
}

static STRPTR *strarray_in(struct M68KEmuContext *ctx, ULONG a)
{
    STRPTR *native;
    int n = 0, i;

    while (n < 256 && m68k_read32(ctx, a + 4 * n)) n++;
    if (!(native = AllocVec((n + 1) * sizeof(STRPTR), MEMF_CLEAR)))
        return NULL;
    for (i = 0; i < n; i++)
        native[i] = (STRPTR)m68k_to_host(ctx, m68k_read32(ctx, a + 4 * i));
    return native;
}

static struct TextAttr *textattr_in(struct M68KEmuContext *ctx, ULONG ta)
{
    struct TextAttr *native = AllocVec(sizeof(*native), MEMF_CLEAR);
    if (!native)
        return NULL;
    native->ta_Name  = (STRPTR)m68k_to_host(ctx, m68k_read32(ctx, ta));
    native->ta_YSize = m68k_read16(ctx, ta + 4);
    native->ta_Style = ctx->mem[ta + 6];
    native->ta_Flags = ctx->mem[ta + 7];
    return native;
}

/* the native list a program's list of m68k label nodes stands for */
static struct List *list_in(struct M68KEmuContext *ctx, ULONG ml)
{
    struct List *nl = NULL;
    ULONG n;
    int i, free_i = -1, guard = 0;

    for (i = 0; i < M68KEMU_MAX_BLISTS; i++)
    {
        if (ctx->blists[i].m68k == ml) { nl = ctx->blists[i].native; break; }
        if (!ctx->blists[i].m68k && free_i < 0) free_i = i;
    }
    if (!nl)
    {
        if (free_i < 0 || !(nl = AllocVec(sizeof(struct List), MEMF_CLEAR)))
            return NULL;
        ctx->blists[free_i].m68k = ml;
        ctx->blists[free_i].native = nl;
    }
    NEWLIST(nl);
    for (n = m68k_read32(ctx, ml); n && m68k_read32(ctx, n) && guard++ < 65536; n = m68k_read32(ctx, n))
    {
        struct Node *nn = shadow_lookup(ctx, n);
        if (nn)
            AddTail(nl, nn);
    }
    return nl;
}

/* ---------------------------------------------------------------------- */
/* objects a 68k class made in 68k memory itself                            */

/* A 68k root class can allocate its objects itself instead of asking
   rootclass. Such an object has no native
   object, so native Intuition never gets it: NewObjectA from 68k code hands
   it to the program, and the intuition functions the program calls on it
   run the method in its own 68k class. Only objects handed out so are
   known; no other address is taken for one. */
static ULONG *gobj_block(struct M68KEmuContext *ctx, UWORD b)
{
    return b ? ctx->gobj_more[b - 1] : ctx->gobjs;
}

static ULONG *gobj_slot(struct M68KEmuContext *ctx, UWORD i)
{
    return &gobj_block(ctx, i / M68KEMU_GOBJ_BLOCK)[i % M68KEMU_GOBJ_BLOCK];
}

/* Room for one more guest-made object: allocate the next block on demand.
   FALSE, with nothing changed, at the hard cap or without memory. */
static BOOL gobj_room(struct M68KEmuContext *ctx)
{
    UWORD n = ctx->num_gobjs, b = n / M68KEMU_GOBJ_BLOCK;

    if (n >= M68KEMU_MAX_GOBJS)
        return FALSE;
    if (b && !ctx->gobj_more[b - 1] &&
        !(ctx->gobj_more[b - 1] = (ULONG *)AllocVec(M68KEMU_GOBJ_BLOCK * sizeof(ULONG),
                                                    MEMF_ANY | MEMF_CLEAR)))
        return FALSE;
    return TRUE;
}

/* Remove dense entry i by moving the last live entry into its slot. */
static void gobj_drop_at(struct M68KEmuContext *ctx, UWORD i)
{
    ULONG *last = gobj_slot(ctx, --ctx->num_gobjs);
    ULONG *cur = gobj_slot(ctx, i);

    *cur = *last;
    *last = 0;
}

static BOOL guest_owned(struct M68KEmuContext *ctx, ULONG mo)
{
    UWORD rem = ctx->num_gobjs;

    if (!mo || !rem)
        return FALSE;
    for (UWORD b = 0; rem; b++)
    {
        ULONG *blk = gobj_block(ctx, b);
        UWORD take = rem > M68KEMU_GOBJ_BLOCK ? M68KEMU_GOBJ_BLOCK : rem;

        if (!blk)
            break;
        for (UWORD j = 0; j < take; j++)
            if (blk[j] == mo)
                return TRUE;
        rem -= take;
    }
    return FALSE;
}

static BOOL guest_own(struct M68KEmuContext *ctx, ULONG mo)
{
    if (!mo)
        return FALSE;
    if (guest_owned(ctx, mo))
        return TRUE;
    if (gobj_room(ctx))
    {
        *gobj_slot(ctx, ctx->num_gobjs++) = mo;
        return TRUE;
    }
    if (!ctx->gobjs_full_said)
    {
        ctx->gobjs_full_said = TRUE;
        if (ctx->num_gobjs >= M68KEMU_MAX_GOBJS)
            m68k_log(ctx, "%s: more than %u objects made by 68k classes themselves, further ones refused",
                     ctx->program_name[0] ? ctx->program_name : "68k program", (unsigned)M68KEMU_MAX_GOBJS);
        else
            m68k_log(ctx, "%s: no memory for more than %u objects made by 68k classes themselves, further ones refused",
                     ctx->program_name[0] ? ctx->program_name : "68k program", (unsigned)ctx->num_gobjs);
    }
    return FALSE;
}

static void guest_disown(struct M68KEmuContext *ctx, ULONG mo)
{
    UWORD rem = ctx->num_gobjs;

    if (!mo || !rem)
        return;
    for (UWORD b = 0; rem; b++)
    {
        ULONG *blk = gobj_block(ctx, b);
        UWORD take = rem > M68KEMU_GOBJ_BLOCK ? M68KEMU_GOBJ_BLOCK : rem;

        if (!blk)
            break;
        for (UWORD j = 0; j < take; j++)
            if (blk[j] == mo)
            {
                gobj_drop_at(ctx, (UWORD)(b * M68KEMU_GOBJ_BLOCK + j));
                return;
            }
        rem -= take;
    }
}

/* the program freed a heap block (FreePooled, FreeVec, FreeMem, DeletePool):
   objects in it are gone, also when 68k code disposed them itself */
void M68KEmu_GuestObjectsFreed(struct M68KEmuContext *ctx, ULONG start, ULONG end)
{
    UWORD i = 0;

    while (i < ctx->num_gobjs)
    {
        ULONG mo = *gobj_slot(ctx, i);
        if (mo && mo - O_HEADER >= start && mo - O_HEADER < end)   /* by its header: a zero-size body ends at the block's end */
            gobj_drop_at(ctx, i);
        else
            i++;
    }
}

/* a class freed: its objects are no longer run */
static void guest_class_gone(struct M68KEmuContext *ctx, ULONG mc)
{
    UWORD i = 0;

    while (i < ctx->num_gobjs)
    {
        ULONG mo = *gobj_slot(ctx, i);
        if (mo && m68k_read32(ctx, mo - 4) == mc)
            gobj_drop_at(ctx, i);
        else
            i++;
    }
}

static void guest_withheld_said(struct M68KEmuContext *ctx)
{
    if (!ctx->gobjs_tag_said)
    {
        ctx->gobjs_tag_said = TRUE;
        m68k_log(ctx, "%s: an object made by a 68k class itself is given to native code; NULL is passed instead",
                 ctx->program_name[0] ? ctx->program_name : "68k program");
    }
}

/* A value of the program's memory translated for native code (tag lists,
   window tags): the native pointer d, or NULL when it is an object a 68k
   class made itself, unless the list goes to that 68k class's own
   dispatcher (which gets the program's list back through the class hook) */
IPTR M68KEmu_GuestValue(struct M68KEmuContext *ctx, ULONG v, IPTR d)
{
    if (!ctx->num_gobjs || ctx->tags_keep_guest || d != (IPTR)(ctx->mem + v) || !guest_owned(ctx, v))
        return d;
    guest_withheld_said(ctx);
    return 0;
}

/* rootclass reads no attributes */
static BOOL reads_attrs(Class *cl)
{
    return cl && !(!cl->cl_Super && cl->cl_ID && !strcmp((const char *)cl->cl_ID, "rootclass"));
}

/* picture.datatype can free an adopted source bitmap from native code.
   Return its original rasters with the guest's changes before dispatch. */
static void native_bitmap_tags(struct M68KEmuContext *ctx, struct TagItem *tags)
{
    struct TagItem *ti;

    while (ctx->bitmap_planes && (ti = NextTagItem(&tags)))
        if (ti->ti_Tag == PDTA_BitMap && ti->ti_Data)
            m68k_bitmap_detach(ctx, (struct BitMap *)ti->ti_Data);
}

/* a native list kept for a 68k class going on to a native superclass that reads it:
   each item that is such an object becomes NULL (each item by its own value) */
static void guest_list_withheld(struct M68KEmuContext *ctx, struct TagItem *t)
{
    struct TagItem *s = t, *ti;

    while (ctx->num_gobjs && (ti = NextTagItem(&s)))
        if (ti->ti_Data >= (IPTR)ctx->mem && ti->ti_Data < (IPTR)ctx->mem + ctx->mem_size &&
            guest_owned(ctx, (ULONG)(ti->ti_Data - (IPTR)ctx->mem)))
        {
            ti->ti_Data = 0;
            guest_withheld_said(ctx);
        }
}

/* A native class would call the program's hook with native structures.
   On a superclass call the message can also be native from the start.
   Leave native hooks alone there, including ones installed by Intuition. */
static void native_hook_tags(struct M68KEmuContext *ctx, struct TagItem *tags, BOOL forwarded)
{
    struct TagItem *ti;

    while ((ti = NextTagItem(&tags)))
    {
        IPTR data = ti->ti_Data;

        /* The generic copy leaves low addresses raw and maps the rest
           of the program's pointers into ctx->mem. */
        BOOL low = data > 1 && data < M68KEMU_HEAP_BASE;
        if (forwarded && !low && data - (IPTR)ctx->mem >= ctx->mem_size)
            continue;
        switch (ti->ti_Tag)
        {
        case WA_BackFill:
        case GA_BackFill:   /* also LAYOUT_BackFill */
            if (data != (IPTR)LAYERS_NOBACKFILL)
                ti->ti_Data = (IPTR)LAYERS_BACKFILL;
            break;
        case PGA_DisplayHook:
        case SA_AlphaPreCompositingHook:
            if (!data) break;   /* NULL clears the compositor hook */
            /* fall through */
        case STRINGA_EditHook:
        case WINDOW_IDCMPHook:
            ti->ti_Tag = TAG_IGNORE;
            ti->ti_Data = 0;
            break;
        }
    }
}

/* Lists kept for a 68k dispatcher still need the native handoff when
   the dispatcher forwards the original message to a native superclass. */
static void native_super_list(struct M68KEmuContext *ctx, Class *super, Msg msg)
{
    if (reads_attrs(super) && !class_rec(ctx, super) &&
        (msg->MethodID == OM_NEW || msg->MethodID == OM_SET || msg->MethodID == OM_UPDATE || msg->MethodID == OM_NOTIFY))
    {
        struct TagItem *tags = ((struct opSet *)msg)->ops_AttrList;

        native_hook_tags(ctx, tags, TRUE);
        guest_list_withheld(ctx, tags);
        native_bitmap_tags(ctx, tags);
    }
}

/* what a 68k address stands for, only if it was registered as that kind */
static void *shadow_typed(struct M68KEmuContext *ctx, ULONG addr, UWORD type)
{
    for (UWORD i = 0; addr && i < ctx->num_shadows; i++)
        if (ctx->shadow_map[i].m68k_addr == addr && ctx->shadow_map[i].type == type)
            return ctx->shadow_map[i].native_ptr;
    return NULL;
}

/* the record of a live 68k class, from its m68k IClass */
static struct M68KClassRec *guest_class(struct M68KEmuContext *ctx, ULONG mc)
{
    Class *cl = (Class *)shadow_typed(ctx, mc, SHADOW_BCLASS);
    struct M68KClassRec *rec = cl ? class_rec(ctx, cl) : NULL;

    return rec && rec->m68k == mc ? rec : NULL;
}

/* A guest-made object can be used by any enclosing OM_NEW. Until its
   dispatcher returns the address, the live class in its header is all
   we have to match it to an active constructor. */
static BOOL guest_in_new(struct M68KEmuContext *ctx, ULONG mo)
{
    struct M68KTaskState *ts = m68k_ts_find(ctx, FindTask(NULL));
    struct M68KClassRec *rec;

    if (!ts || !ts->gnew_count || (mo & 1) || mo < O_HEADER ||
        mo >= ctx->mem_size || !m68k_in_mem(ctx, mo - O_HEADER, O_HEADER))
        return FALSE;
    rec = guest_class(ctx, m68k_read32(ctx, mo - 4));
    if (!rec)
        return FALSE;

    for (UWORD i = ts->gnew_count; i > 0; i--)
    {
        UWORD depth = ts->gnewstack[i - 1].depth;
        ULONG obj = ts->gnewstack[i - 1].obj;

        if (rec->native == ts->gnewstack[i - 1].cl && (!obj || obj == mo) &&
            depth < ts->msgdepth && ts->msgstack[depth].obj == (APTR)rec->native &&
            ((Msg)ts->msgstack[depth].native)->MethodID == OM_NEW)
            return TRUE;
    }
    return FALSE;
}

/* a method of such an object, run by its own 68k class while that class
   lives: A0 = the class, A1 = the message, A2 = the object */
static ULONG guest_method(struct M68KEmuContext *ctx, ULONG mo, ULONG id, ULONG a, ULONG b)
{
    struct M68KTaskState *ts = m68k_ts_find(ctx, FindTask(NULL));
    ULONG mc = m68k_in_mem(ctx, mo - O_HEADER, O_HEADER) ? m68k_read32(ctx, mo - 4) : 0, entry, mmsg, r;
    ULONG regs[15] = { 0 };

    if (!ts || !guest_class(ctx, mc) || !(entry = m68k_read32(ctx, mc + CL_ENTRY)) ||
        !(mmsg = M68KEmu_HeapAlloc(ctx, 16, 0)))
        return 0;
    m68k_write32(ctx, mmsg, id);
    m68k_write32(ctx, mmsg + 4, a);
    m68k_write32(ctx, mmsg + 8, b);
    m68k_write32(ctx, mmsg + 12, 0);
    regs[8] = mc;
    regs[9] = mmsg;
    regs[10] = mo;
    regs[14] = ctx->m68k_sysbase;
    r = M68KEmu_Call68k(ctx, ts->cur_cpu, entry, regs);
    M68KEmu_HeapFree(ctx, mmsg, 16);
    return r;
}

/* The next item of an m68k tag list at or after p, walked as
   m68k_to_native_taglist walks it (TAG_MORE, TAG_SKIP, TAG_IGNORE and its
   guard), so there is one for each item of the native list in turn. */
static ULONG m68k_tag_item(struct M68KEmuContext *ctx, ULONG p, ULONG *guard)
{
    while (p && (*guard)++ < 2048)
    {
        ULONG tag = m68k_read32(ctx, p), v = m68k_read32(ctx, p + 4);

        if (tag == TAG_DONE) return 0;
        if (tag == TAG_MORE) { p = v; continue; }
        if (tag == TAG_SKIP) { p += 8 * (v + 1); continue; }
        if (tag == TAG_IGNORE) { p += 8; continue; }
        return p;
    }
    return 0;
}

/* Tag list for a native object: the general translation, then the tags
   whose data is a structure in the program's layout. */
static struct TagItem *tags_in(struct M68KEmuContext *ctx, ULONG mtags, ULONG mo)
{
    struct TagItem *t = m68k_to_native_taglist(ctx, mtags), *ti;
    ULONG p = mtags, guard = 0;

    if (!t)
        return NULL;
    ctx->tagorigin[ctx->num_tagorigin & 7].native = t;
    ctx->tagorigin[ctx->num_tagorigin & 7].m68k = mtags;
    ctx->num_tagorigin++;
    for (ti = t; ti->ti_Tag != TAG_DONE; ti++)
    {
        ULONG raw;

        /* the raw m68k value of this very item, for tags translated by type
           (a repeated tag or a skipped one is not taken for it) */
        if (!(p = m68k_tag_item(ctx, p, &guard)))
            break;
        raw = m68k_read32(ctx, p + 4);
        p += 8;
        if (guest_owned(ctx, raw) && !shadow_lookup(ctx, raw))
            continue;   /* an object a 68k class made is no structure: it stays as translated (NULL, or kept for a 68k class) */
        if (raw == 0xFFFFFFFF)
        {
            ti->ti_Data = (IPTR)~0;
            continue;
        }
        switch (ti->ti_Tag)
        {
        case WINDOW_NewMenu:
            ti->ti_Data = raw ? (IPTR)keep(ctx, mo, newmenu_in(ctx, raw)) : 0;
            break;
        case LISTBROWSER_ColumnInfo:
            ti->ti_Data = raw ? (IPTR)keep(ctx, mo, columninfo_in(ctx, raw)) : 0;
            break;
        case GA_TextAttr:
        case IA_Font:
            ti->ti_Data = raw ? (IPTR)keep(ctx, mo, textattr_in(ctx, raw)) : 0;
            break;
        case LABEL_Mapping:
            /* UWORD pens indexed by the next image's colours */
            if (raw && raw < ctx->mem_size)
            {
                UWORD *map = AllocVec(256 * sizeof(UWORD), MEMF_CLEAR);
                if (map)
                {
                    for (int k = 0; k < 256 && m68k_in_mem(ctx, raw + 2 * k, 2); k++)
                        map[k] = m68k_read16(ctx, raw + 2 * k);
                    ti->ti_Data = (IPTR)keep(ctx, mo, map);
                }
            }
            break;
        case CHOOSER_LabelArray:
        case RADIOBUTTON_LabelArray:
            ti->ti_Data = raw ? (IPTR)keep(ctx, mo, strarray_in(ctx, raw)) : 0;
            break;
        case CHOOSER_Labels:
        case LISTBROWSER_Labels:
        case CLICKTAB_Labels:
        case RADIOBUTTON_Labels:
        case SPEEDBAR_Buttons:
            ti->ti_Data = raw ? (IPTR)list_in(ctx, raw) : 0;
            break;
        /* images: a BOOPSI one is a stand-in, a plain struct Image is copied */
        case LABEL_Image:
        case GA_Image:
        case GA_SelectRender:
        case GA_LabelImage:
        case SBNA_Image:
        case SBNA_SelImage:
        case LBNCA_Image:
        case LBNCA_SelImage:
        case CNA_Image:
        case TNA_Image:
            if (raw && raw < ctx->mem_size && !shadow_lookup(ctx, raw))
                ti->ti_Data = (IPTR)m68k_image_cached(ctx, raw);
            break;
        case ICA_TARGET:
            if (raw == ICTARGET_IDCMP) ti->ti_Data = (IPTR)ICTARGET_IDCMP;
            break;
        /* An address in program memory is the program's hook. An old shadow
           entry there must not make it look native when native_hook_tags()
           sees a forwarded list. */
        case WA_BackFill:
        case GA_BackFill:
        case PGA_DisplayHook:
        case SA_AlphaPreCompositingHook:
        case STRINGA_EditHook:
        case WINDOW_IDCMPHook:
            if (raw > 1 && raw < ctx->mem_size)
                ti->ti_Data = (IPTR)m68k_to_host(ctx, raw);
            break;
        }
    }
    if (!ctx->tags_keep_guest)
        native_hook_tags(ctx, t, FALSE);
    return t;
}

static struct TagItem *object_tags_in(struct M68KEmuContext *ctx, ULONG mtags, ULONG mo, Class *cl)
{
    BOOL keep = ctx->tags_keep_guest;
    BOOL guest = class_rec(ctx, cl) != NULL;
    struct TagItem *tags;

    ctx->tags_keep_guest = guest;
    tags = tags_in(ctx, mtags, mo);
    ctx->tags_keep_guest = keep;
    if (!guest && reads_attrs(cl))
        native_bitmap_tags(ctx, tags);
    return tags;
}

/* OM_NEW splices the new gadget through its predecessor's NextGadget.
   A list head in the program is only four bytes. Give the class a native
   predecessor for the duration of construction, in the same tag position. */
struct GadgetHead
{
    ULONG addr;
    struct ExtGadget previous;
};

static BOOL head_in_ram(struct M68KEmuContext *ctx, ULONG addr)
{
    return !(addr & 1) && addr >= M68KEMU_HEAP_BASE && m68k_in_mem(ctx, addr, 4) &&
        (addr + 4 <= M68KEMU_CIA_BASE || addr >= M68KEMU_CIA_END) &&
        (addr + 4 <= M68KEMU_CUSTOM_BASE || addr >= M68KEMU_CUSTOM_END) &&
        (addr + 4 <= M68KEMU_ROM_BASE || addr >= M68KEMU_ROM_END);
}

static BOOL previous_in(struct M68KEmuContext *ctx, ULONG p, struct TagItem *t,
                        struct GadgetHead *head)
{
    ULONG guard = 0;

    head->addr = 0;
    if (!t)
        return !p;
    for (; t->ti_Tag != TAG_DONE; t++, p += 8)
    {
        ULONG addr, next;
        void *mapped;

        if (!(p = m68k_tag_item(ctx, p, &guard)))
            break;      /* past what the general translation paired */
        if (t->ti_Tag != GA_Previous || !t->ti_Data)
            continue;
        addr = m68k_read32(ctx, p + 4);
        mapped = shadow_typed(ctx, addr, SHADOW_BOBJ);
        if (mapped)
        {
            t->ti_Data = (IPTR)mapped;
            continue;
        }
        if (head->addr || !head_in_ram(ctx, addr) || !!shadow_lookup(ctx, addr))
            return FALSE;
        next = m68k_read32(ctx, addr);
        head->previous.NextGadget = (struct ExtGadget *)shadow_typed(ctx, next, SHADOW_BOBJ);
        if (next && !head->previous.NextGadget)
            return FALSE;
        head->addr = addr;
        t->ti_Data = (IPTR)&head->previous;
    }
    return TRUE;
}

static void previous_out(struct M68KEmuContext *ctx, const struct GadgetHead *head,
                         ULONG mo, Object *o)
{
    struct ExtGadget *g = (struct ExtGadget *)o;

    if (mo && head->addr && head->previous.NextGadget == g)
    {
        m68k_write32(ctx, mo, native_to_m68k(ctx, g->NextGadget, SHADOW_BOBJ));
        m68k_write32(ctx, head->addr, mo);
    }
}

/* ---------------------------------------------------------------------- */
/* attributes read back                                                    */

static ULONG attr_out(struct M68KEmuContext *ctx, ULONG mo, ULONG attr, IPTR v)
{
    struct M68KBoopsiObj *b = bobj_of(ctx, mo);
    ULONG buf;

    switch (attr)
    {
    case WINDOW_Window:
        if (!v) return 0;
        buf = native_to_m68k(ctx, (APTR)v, 1);
        return buf ? buf : m68k_window_shadow(ctx, (struct Window *)v);
    case STRINGA_TextVal:
        if (!v || !b) return 0;
        if ((buf = obj_buffer(ctx, mo, &b->strbuf, &b->strsize, strlen((char *)v) + 1)))
            strcpy((char *)ctx->mem + buf, (char *)v);
        return buf;
    case SPACE_AreaBox:
        if (!v || !b) return 0;
        if ((buf = obj_buffer(ctx, mo, &b->boxbuf, &b->boxsize, 8)))
        {
            struct IBox *box = (struct IBox *)v;
            m68k_write16(ctx, buf, box->Left);
            m68k_write16(ctx, buf + 2, box->Top);
            m68k_write16(ctx, buf + 4, box->Width);
            m68k_write16(ctx, buf + 6, box->Height);
        }
        return buf;
    }
    return value_to_m68k(ctx, v);
}

/* Source palettes are read-only snapshots. Native picture loaders own and
   populate the arrays. Guest writes are discarded on refresh. Each copy
   grows with NumColors up to picture.datatype's 256-colour limit. Its
   address stays valid until the copy grows or the object is disposed. */
static BOOL dt_palette_out(struct M68KEmuContext *ctx, struct M68KBoopsiObj *b,
                           ULONG tag, ULONG *out)
{
    Object *o = (Object *)b->native;
    BOOL wide = tag == PDTA_CRegs;
    int slot = wide ? 0 : 1;
    ULONG m = b->dt_palette[slot], capacity = b->dt_palettesize[slot];
    IPTR native = 0, count = 0;
    ULONG size;

    if (!GetAttr(tag, o, &native) ||
        (native && (!GetAttr(PDTA_NumColors, o, &count) || count > 256)))
        return FALSE;
    size = (ULONG)count * (wide ? 12 : 3);
    if (size > capacity)
    {
        m = M68KEmu_HeapAlloc(ctx, size, MEMF_CLEAR);
        if (!m)
            return FALSE;
    }
    if (size && wide)
    {
        const ULONG *rgb = (const ULONG *)native;
        for (ULONG i = 0; i < (ULONG)count * 3; i++)
            m68k_write32(ctx, m + 4 * i, rgb[i]);
    }
    else if (size)
    {
        const struct ColorRegister *rgb = (const struct ColorRegister *)native;
        UBYTE *dst = ctx->mem + m;
        for (ULONG i = 0; i < count; i++)
        {
            *dst++ = rgb[i].red;
            *dst++ = rgb[i].green;
            *dst++ = rgb[i].blue;
        }
    }
    if (m != b->dt_palette[slot])
    {
        if (b->dt_palette[slot])
            M68KEmu_HeapFree(ctx, b->dt_palette[slot], 0);
        b->dt_palette[slot] = m;
        b->dt_palettesize[slot] = size;
    }
    else if (size < capacity)
        memset(ctx->mem + m + size, 0, capacity - size);
    *out = size ? m : 0;
    return TRUE;
}

static BOOL dt_palette_get(struct M68KEmuContext *ctx, struct M68KBoopsiObj *b,
                           ULONG tag, ULONG storage)
{
    ULONG out;

    if (!m68k_in_mem(ctx, storage, 4) || (storage & 1) ||
        !m68k_write_allowed(ctx, storage) || !dt_palette_out(ctx, b, tag, &out))
        return FALSE;
    m68k_write32(ctx, storage, out);
    return TRUE;
}

static ULONG get_attr(struct M68KEmuContext *ctx, ULONG mo, Object *o, ULONG attr, ULONG storage)
{
    IPTR v = 0;
    ULONG r;

    if (attr == PDTA_CRegs || attr == PDTA_ColorRegisters)
    {
        struct M68KBoopsiObj *b = bobj_of(ctx, mo);
        if (b && b->dt_object)
            return dt_palette_get(ctx, b, attr, storage);
    }
    r = GetAttr(attr, o, &v);
    if (storage)
        m68k_write32(ctx, storage, attr_out(ctx, mo, attr, v));
    return r;
}

/* ---------------------------------------------------------------------- */
/* methods                                                                 */

static ULONG node_out(struct M68KEmuContext *ctx, struct Node *n);

/* RDT1: drop the BitMap stand-in of one slot after a layout that may have
   replaced the native bitmap; the next read makes a fresh one */
static void dt_retire(struct M68KEmuContext *ctx, struct M68KBoopsiObj *b, int slot)
{
    if (b)
        dt_slot_release(ctx, b, slot);
}

/* RDT1: DTM_PROCLAYOUT { MethodID, gpl_GInfo, gpl_Initial } outside a window,
   as a program asks a datatype object to lay itself out before it reads the
   object's bitmap. A GadgetInfo from 68k code is
   not translated: such a message is refused, logged once.
   picture.datatype lays out again when gpl_Initial is set (or the object was
   not laid out yet): it frees DestBM and allocates another, and frees SrcBM
   too when PDTA_FreeSourceBitMap is set. The stand-ins of the bitmaps it may
   have replaced go before the program runs again; the header and pen copies
   and BitMaps the program owns stay. Refresh any exposed source palettes. */
static IPTR dt_proclayout(struct M68KEmuContext *ctx, ULONG mo, Object *o, ULONG mmsg,
                          struct Window *win, struct Requester *req)
{
    struct M68KBoopsiObj *b = bobj_of(ctx, mo);
    struct gpLayout m;
    IPTR dest_before = 0, dest_after = 0, free_source = 0, r;

    if (!m68k_in_mem(ctx, mmsg, 12))
        return 0;
    if (m68k_read32(ctx, mmsg + 4))
    {
        if (!(ctx->boopsi_logged & 4))
        {
            ctx->boopsi_logged |= 4;
            m68k_log(ctx, "%s: DTM_PROCLAYOUT with a GadgetInfo from 68k code is not supported yet",
                     ctx->program_name[0] ? ctx->program_name : "68k program");
        }
        return 0;
    }
    m.MethodID = DTM_PROCLAYOUT;
    m.gpl_GInfo = NULL;
    m.gpl_Initial = (LONG)m68k_read32(ctx, mmsg + 8);
    if (b)
        GetDTAttrs(o, PDTA_DestBitMap, (IPTR)&dest_before, TAG_DONE);
    r = (win || req) ? DoDTMethodA(o, win, req, (Msg)&m) : DoMethodA(o, (Msg)&m);
    if (b && (b->dt_bm[0] || b->dt_bm[1]))
    {
        GetDTAttrs(o, PDTA_DestBitMap, (IPTR)&dest_after, TAG_DONE);
        if (m.gpl_Initial || dest_after != dest_before)
        {
            dt_retire(ctx, b, 1);
            if (GetDTAttrs(o, PDTA_FreeSourceBitMap, (IPTR)&free_source, TAG_DONE) == 1 && free_source)
                dt_retire(ctx, b, 0);
        }
    }
    if (b)
    {
        ULONG snapshot;

        if (b->dt_palette[0])
            dt_palette_out(ctx, b, PDTA_CRegs, &snapshot);
        if (b->dt_palette[1])
            dt_palette_out(ctx, b, PDTA_ColorRegisters, &snapshot);
    }
    return r;
}

struct WindowClose
{
    struct Window *window;
    struct MsgPort *port;       /* freed with the window */
    struct MsgPort *kept;       /* taken off the window before it closes */
    ULONG manual, generated;
    Class *cl;
    APTR object;
    struct WindowClose *previous;
    BOOL refused;
};

/* Whether next can close the Window with no program dispatcher in
   between. WM_ICONIFY sends WM_CLOSE to the object itself. */
static BOOL window_closes_next(struct M68KEmuContext *ctx, Class *next, Object *o, ULONG method)
{
    return !class_rec(ctx, next) && (method != WM_ICONIFY || !class_rec(ctx, OCLASS(o)));
}

/* The class left the Window open: it needs its port again. */
static void window_restore_port(const struct WindowClose *closed)
{
    if (closed->kept && !closed->window->UserPort)
        closed->window->UserPort = closed->kept;
}

/* A program subclass can refuse OM_GET or return zero after forwarding
   the message. Ask window.class itself for its Window. */
static BOOL window_close_prepare(struct M68KEmuContext *ctx, ULONG mo, Object *o, ULONG method,
                                 Class *next, struct WindowClose *closed)
{
    Class *cl = OCLASS(o);
    IPTR value = 0;
    struct opGet get = { OM_GET, WINDOW_Window, &value };

    while (cl && (!cl->cl_ID || strcmp((const char *)cl->cl_ID, "window.class")))
        cl = cl->cl_Super;
    if (!cl)
        return TRUE;
    closed->cl = cl;
    if (!CoerceMethodA(cl, o, (Msg)&get))
        return FALSE;

    for (ULONG attempts = 0; value; attempts++)
    {
        struct Window *w = (struct Window *)value;
        const ULONG mw = native_to_m68k(ctx, w, M68K_SHADOW_WINDOW);
        const ULONG generated = native_to_m68k(ctx, w, shadow_find_layout("Window")->shadow_type);

        if (attempts == M68KEMU_MAX_IOREQS || !m68k_console_close_window(ctx, w) ||
            shadow_lookup(ctx, mo) != o)
            return FALSE;
        /* A peer can close and even reopen the window during the drain.
           Disposal still owns the object. Drain any replacement first. */
        if (method == OM_DISPOSE)
        {
            if (!CoerceMethodA(cl, o, (Msg)&get))
                return FALSE;
            if (!value)
                return TRUE;
            if (value != (IPTR)w)
                continue;
        }
        if ((mw && shadow_lookup(ctx, mw) != w) ||
            (generated && shadow_lookup(ctx, generated) != w))
        {
            /* A reopened Window can reuse the native address with
               different program mappings. Take a fresh snapshot. */
            if (method == OM_DISPOSE)
                continue;
            return FALSE;
        }

        if (!m68k_window_detach(ctx, w, window_closes_next(ctx, next, o, method),
                                &closed->port, &closed->kept))
            return FALSE;
        closed->window = w;
        closed->manual = mw;
        closed->generated = generated;
        break;
    }
    return TRUE;
}

/* DisposeObject has no result. Remember a refusal across the program
   dispatcher so neither the class hook nor the caller retires the object. */
static BOOL window_dispose_refused(const struct M68KTaskState *ts, const void *object)
{
    return ts->window_dispose && ts->window_dispose->object == object &&
           ts->window_dispose->refused;
}

/* A dispatcher can open another unit before it calls its superclass.
   Drain without sending the method back through the same dispatcher. */
static BOOL window_super_ready(struct M68KEmuContext *ctx, ULONG mo, APTR object, ULONG method,
                               Class *super, struct WindowClose *closed)
{
    if (method != WM_CLOSE && method != WM_ICONIFY && method != OM_DISPOSE)
        return TRUE;
    struct WindowClose *outer = m68k_ts(ctx)->window_dispose;
    const BOOL ready = window_close_prepare(ctx, mo, object, method, super, closed);
    if (method == OM_DISPOSE && outer && outer->object == object)
    {
        outer->refused = !ready;
        if (ready)
        {
            outer->window = closed->window;
            outer->port = closed->port;
            outer->manual = closed->manual;
            outer->generated = closed->generated;
        }
    }
    return ready;
}

/* Remove only mappings that still name what the class freed. */
static void window_unmap(struct M68KEmuContext *ctx, const struct WindowClose *closed)
{
    const struct M68KStructLayout *layout = shadow_find_layout("Window");
    const struct M68KStructLayout *port = shadow_find_layout("MsgPort");
    const BOOL manual = closed->manual && shadow_lookup(ctx, closed->manual) == closed->window;
    const BOOL generated = closed->generated && closed->generated != closed->manual &&
                           shadow_lookup(ctx, closed->generated) == closed->window;
    ULONG copy;

    /* Without either mapping the port address can already serve a window
       that was opened since. */
    if ((manual || generated) && closed->port && (copy = native_to_m68k(ctx, closed->port, 4)))
        shadow_destroy(ctx, port, copy);
    if (manual)
        shadow_destroy(ctx, layout, closed->manual);
    if (generated)
        shadow_destroy(ctx, layout, closed->generated);
}

/* The superclass has returned to a program dispatcher, which still runs.
   Its mappings of a Window that is gone must not reach native calls. */
static void window_super_finish(struct M68KEmuContext *ctx, ULONG mo, APTR object, ULONG method,
                                const struct WindowClose *closed)
{
    struct WindowClose *outer = m68k_ts(ctx)->window_dispose;

    if (!closed->window)
        return;
    if (method == OM_DISPOSE)
    {
        if (outer && outer->object == object)
        {
            /* A class further up can still have refused. */
            if (outer->refused)
                return;
            outer->window = NULL;
        }
    }
    else
    {
        IPTR value = 0;
        struct opGet get = { OM_GET, WINDOW_Window, &value };
        if (shadow_lookup(ctx, mo) == object && CoerceMethodA(closed->cl, object, (Msg)&get) &&
            value == (IPTR)closed->window)
        {
            window_restore_port(closed);
            return;
        }
    }
    window_unmap(ctx, closed);
}

static IPTR window_close_method(struct M68KEmuContext *ctx, ULONG mo, Object *o, ULONG method,
                                Class *next, struct WindowClose *closed)
{
    if (!window_close_prepare(ctx, mo, o, method, next, closed))
        return FALSE;
    if (method == OM_DISPOSE)
    {
        if (closed->cl)
        {
            struct M68KTaskState *ts = m68k_ts(ctx);
            closed->object = o;
            closed->previous = ts->window_dispose;
            ts->window_dispose = closed;
        }
        return TRUE;
    }

    IPTR value = 0;
    struct opGet get = { OM_GET, WINDOW_Window, &value };
    const IPTR result = DoMethod(o, method);
    /* WM_ICONIFY can succeed without actually closing the Window. */
    if (closed->window && shadow_lookup(ctx, mo) == o &&
        CoerceMethodA(closed->cl, o, (Msg)&get) && value == (IPTR)closed->window)
    {
        window_restore_port(closed);
        closed->window = NULL;
    }
    return result;
}

/* A program destructor can still use the Window before calling its
   superclass. Retire only mappings that survived native dispatch. */
static BOOL window_close_finish(struct M68KEmuContext *ctx, const struct WindowClose *closed)
{
    if (closed->object)
    {
        m68k_ts(ctx)->window_dispose = closed->previous;
        if (closed->refused)
            return FALSE;
    }
    if (closed->window)
        window_unmap(ctx, closed);
    return TRUE;
}

static IPTR do_method(struct M68KEmuContext *ctx, ULONG mo, Object *o, ULONG mmsg,
                      struct Window *win, struct Requester *req, BOOL gadget)
{
    ULONG id = m68k_read32(ctx, mmsg);
    IPTR r = 0;

    switch (id)
    {
    case OM_SET:
    case OM_UPDATE:
    {
        struct TagItem *t = object_tags_in(ctx, m68k_read32(ctx, mmsg + 4), mo, OCLASS(o));
        r = win ? SetGadgetAttrsA((struct Gadget *)o, win, req, t) : SetAttrsA(o, t);
        FreeVec(t);
        break;
    }
    case OM_GET:
        r = get_attr(ctx, mo, o, m68k_read32(ctx, mmsg + 4), m68k_read32(ctx, mmsg + 8));
        break;
    case WM_CLOSE:
    case WM_ICONIFY:
    case OM_DISPOSE:
    {
        struct WindowClose closed = {0};
        r = window_close_method(ctx, mo, o, id, OCLASS(o), &closed);
        if (id == OM_DISPOSE)
        {
            if (r)
            {
                DisposeObject(o);
                if (window_close_finish(ctx, &closed))
                    finish_object_dispose(ctx, mo, o);
            }
            return 0;
        }
        window_close_finish(ctx, &closed);
        if (!r)
            return 0;
        break;
    }
    case WM_OPEN:
    {
        struct Window *w = (struct Window *)DoMethod(o, WM_OPEN);
        ULONG mw = w ? native_to_m68k(ctx, w, 1) : 0;
        if (w && ctx->trace_calls)
        {
            int k = 0;
            for (struct Window *ow = w->WScreen->FirstWindow; ow && k < 50; ow = ow->NextWindow, k++)
                bug("[m68kemu]   window %p '%s' at %d,%d %dx%d flags %08lx%s\n", ow, ow->Title ? (const char *)ow->Title : "",
                    ow->LeftEdge, ow->TopEdge, ow->Width, ow->Height, (unsigned long)ow->Flags, ow == w ? " (this)" : "");
            k = 0;
            for (struct Gadget *g = w->FirstGadget; g && k < 200; g = g->NextGadget, k++)
            {
                IPTR hit = 0;
                if ((g->GadgetType & GTYP_GTYPEMASK) == GTYP_CUSTOMGADGET && g->Width > 0 && g->Height > 0)
                {
                    struct gpHitTest ht;
                    ht.MethodID = GM_HITTEST;
                    ht.gpht_GInfo = NULL;
                    ht.gpht_Mouse.X = g->Width / 2;
                    ht.gpht_Mouse.Y = g->Height / 2;
                    hit = DoMethodA((Object *)g, (Msg)&ht);
                }
                bug("[m68kemu]   gadget %p id %u %s at %d,%d %dx%d flags %04x act %04x type %04x hit %lx\n", g, g->GadgetID,
                    ((g->GadgetType & GTYP_GTYPEMASK) == GTYP_CUSTOMGADGET && OCLASS(g) && OCLASS(g)->cl_ID) ? (const char *)OCLASS(g)->cl_ID : "-",
                    g->LeftEdge, g->TopEdge, g->Width, g->Height, g->Flags, g->Activation, g->GadgetType, (unsigned long)hit);
            }
        }
        r = w ? (mw ? mw : m68k_window_shadow(ctx, w)) : 0;
        return r;
    }
    case WM_HANDLEINPUT:
    {
        WORD code = 0;
        ULONG mcode = m68k_read32(ctx, mmsg + 4);
        r = DoMethod(o, WM_HANDLEINPUT, &code);
        if (mcode)
            m68k_write16(ctx, mcode, (UWORD)code);
        return (ULONG)r;
    }
    case WM_NEWPREFS:
    case WM_RETHINK:
        r = DoMethod(o, id);
        break;
    case DTM_PROCLAYOUT:
        return dt_proclayout(ctx, mo, o, mmsg, NULL, NULL) ? 1 : 0;
    case LBM_ADDNODE:
    case LBM_EDITNODE:
    case LBM_REMNODE:
    case LBM_SHOWCHILDREN:
    case LBM_HIDECHILDREN:
    {
        /* { MethodID, GInfo, Node, tags or depth }: an m68k node is a stand-in,
           NULL and ~0 mean head and tail */
        ULONG mnode = m68k_read32(ctx, mmsg + 8);
        struct Node *node = (mnode == 0xFFFFFFFF) ? (struct Node *)~0 :
                            mnode ? (struct Node *)shadow_lookup(ctx, mnode) : NULL;
        struct TagItem *t = NULL;
        IPTR m[4];

        if (mnode && mnode != 0xFFFFFFFF && !node)
            return 0;
        m[0] = id;
        m[1] = 0;
        m[2] = (IPTR)node;
        if (id == LBM_ADDNODE || id == LBM_EDITNODE)
            m[3] = (IPTR)(t = tags_in(ctx, m68k_read32(ctx, mmsg + 12), mo));
        else
            m[3] = (WORD)m68k_read16(ctx, mmsg + 12);
        r = win ? DoGadgetMethodA((struct Gadget *)o, win, req, (Msg)m)
                : DoMethodA(o, (Msg)m);
        FreeVec(t);
        if (id == LBM_ADDNODE)
        {
            if (gadget)
                sync_gadget(ctx, mo, o);
            return r ? node_out(ctx, (struct Node *)r) : 0;
        }
        if (id == LBM_REMNODE && r && mnode)
            shadow_remove(ctx, mnode);
        break;
    }
    /* the object's node on a list: on a list in the program's memory the
       mirror's own node is linked, so the program can walk it (node + 12
       is the object, as for struct _Object); a native list gets the object */
    case OM_ADDTAIL:
    {
        ULONG ml = m68k_read32(ctx, mmsg + 4), node = mo - O_HEADER;
        struct List *nl = (struct List *)shadow_lookup(ctx, ml);

        if (nl || ml >= ctx->mem_size)
            r = DoMethod(o, OM_ADDTAIL, (IPTR)(nl ? nl : (struct List *)m68k_to_host(ctx, ml)));
        else if (ml)
        {
            ULONG pred = m68k_read32(ctx, ml + 8);
            m68k_write32(ctx, node, ml + 4);
            m68k_write32(ctx, node + 4, pred);
            m68k_write32(ctx, pred, node);
            m68k_write32(ctx, ml + 8, node);
        }
        break;
    }
    case OM_REMOVE:
    {
        ULONG node = mo - O_HEADER, succ = m68k_read32(ctx, node), pred = m68k_read32(ctx, node + 4);

        if (succ && pred)
        {
            m68k_write32(ctx, pred, succ);
            m68k_write32(ctx, succ + 4, pred);
            m68k_write32(ctx, node, 0);
            m68k_write32(ctx, node + 4, 0);
        }
        else
            r = DoMethod(o, OM_REMOVE);
        break;
    }
    default:
        if (!(ctx->boopsi_logged & 1))
        {
            ctx->boopsi_logged |= 1;
            m68k_log(ctx, "%s: BOOPSI method %08lx from 68k code is not supported yet",
                     ctx->program_name[0] ? ctx->program_name : "68k program", (unsigned long)id);
        }
        return 0;
    }
    if (gadget)
        sync_gadget(ctx, mo, o);
    return (IPTR)value_to_m68k(ctx, r);
}

/* boopsi pseudo library -30: the dispatcher of every m68k IClass
   (A0=hook (the class), A1=message, A2=object) */
static IPTR thunk_boopsi_dispatch(struct M68KEmuContext *ctx, void *cpu)
{
    ULONG mo = THUNK_A(2), mmsg = THUNK_A(1);
    Object *o;
    struct M68KTaskState *ts = m68k_ts(ctx);

    /* a 68k dispatcher passing the method it was given on to its superclass:
       the superclass gets the native method it came from */
    if (ts->msgdepth && ts->msgstack[ts->msgdepth - 1].m68k == mmsg)
    {
        Class *super = shadow_lookup(ctx, THUNK_A(0));
        APTR no = ts->msgstack[ts->msgdepth - 1].obj;
        Msg nmsg = ts->msgstack[ts->msgdepth - 1].native;
        IPTR r;

        if (!super)
            return 0;
        struct WindowClose closed = {0};
        const ULONG method = nmsg->MethodID;
        if (!window_super_ready(ctx, mo, no, method, super, &closed))
            return 0;
        native_super_list(ctx, super, nmsg);
        r = CoerceMethodA(super, no, nmsg);
        window_super_finish(ctx, mo, no, method, &closed);
        if (method == OM_NEW)
            return m68k_object_of(ctx, (Object *)r);
        return (ULONG)r;
    }
    /* a 68k dispatcher's own method for a superclass of the object's class */
    {
        Class *super = shadow_lookup(ctx, THUNK_A(0));
        ULONG id = mmsg ? m68k_read32(ctx, mmsg) : 0;

        if (super && class_rec(ctx, (Class *)shadow_lookup(ctx, m68k_read32(ctx, mo - 4))) == NULL && id != OM_NEW)
            super = NULL;   /* an object of a native class: the method goes to the object */
        if (super && mmsg)
        {
            APTR no = shadow_lookup(ctx, mo);
            IPTR r = 0;

            switch (id)
            {
            case OM_NEW:
            case OM_SET:
            case OM_UPDATE:
            case OM_NOTIFY:
            {
                struct opUpdate m;
                struct TagItem *t;
                struct GadgetHead head;
                ULONG mtags = m68k_read32(ctx, mmsg + 4);

                if (!no)
                    return 0;
                t = object_tags_in(ctx, mtags, mo, super);
                if (id == OM_NEW && !previous_in(ctx, mtags, t, &head))
                {
                    FreeVec(t);
                    return 0;
                }

                m.MethodID = id;
                m.opu_AttrList = t;
                m.opu_GInfo = NULL;
                m.opu_Flags = (id == OM_UPDATE || id == OM_NOTIFY) ? m68k_read32(ctx, mmsg + 12) : 0;
                r = CoerceMethodA(super, no, (Msg)&m);
                FreeVec(t);
                if (id == OM_NEW && r)
                {
                    mo = m68k_object_of(ctx, (Object *)r);
                    previous_out(ctx, &head, mo, (Object *)r);
                    return mo;
                }
                return (ULONG)r;
            }
            case OM_GET:
            {
                struct opGet m;
                IPTR v = 0;
                ULONG ms = m68k_read32(ctx, mmsg + 8);

                m.MethodID = OM_GET;
                m.opg_AttrID = m68k_read32(ctx, mmsg + 4);
                m.opg_Storage = &v;
                if (no && (r = CoerceMethodA(super, no, (Msg)&m)) && m68k_in_mem(ctx, ms, 4))
                    m68k_write32(ctx, ms, (ULONG)v);
                return (ULONG)r;
            }
            case OM_DISPOSE:
                if (no && object_dispose_active(ts, no))
                {
                    struct WindowClose closed = {0};
                    if (window_super_ready(ctx, mo, no, id, super, &closed))
                    {
                        CoerceMethod(super, no, OM_DISPOSE);
                        window_super_finish(ctx, mo, no, id, &closed);
                    }
                }
                else if (no)
                {
                    struct WindowClose closed = {0};
                    if (!window_close_method(ctx, mo, no, id, super, &closed))
                        return 0;
                    CoerceMethod(super, no, OM_DISPOSE);
                    if (window_close_finish(ctx, &closed))
                        finish_object_dispose(ctx, mo, no);
                }
                return 0;
            case OM_ADDTAIL:
                if (!no && mirror_free(super))
                {
                    ULONG ml, pred, node;

                    if (mo < O_HEADER || (mo & 1) || mo >= ctx->mem_size ||
                        !(guest_owned(ctx, mo) || guest_in_new(ctx, mo)) ||
                        !m68k_in_mem(ctx, mo - O_HEADER, O_HEADER) ||
                        !guest_class(ctx, m68k_read32(ctx, mo - 4)) ||
                        !m68k_in_mem(ctx, mmsg, 8))
                        return 0;
                    ml = m68k_read32(ctx, mmsg + 4);
                    if (!ml || (ml & 1) || !!shadow_lookup(ctx, ml) || !m68k_in_mem(ctx, ml, 12))
                        return 0;
                    pred = m68k_read32(ctx, ml + 8);
                    if (!pred || (pred & 1) || !m68k_in_mem(ctx, pred, 8))
                        return 0;
                    node = mo - O_HEADER;
                    if (!m68k_write_allowed(ctx, node) || !m68k_write_allowed(ctx, node + 4) ||
                        !m68k_write_allowed(ctx, ml) || !m68k_write_allowed(ctx, ml + 8) ||
                        !m68k_write_allowed(ctx, pred))
                        return 0;
                    m68k_write32(ctx, node, ml + 4);
                    m68k_write32(ctx, node + 4, pred);
                    m68k_write32(ctx, pred, node);
                    m68k_write32(ctx, ml + 8, node);
                    return TRUE;
                }
                break;
            case OM_REMOVE:
                if (!no && mirror_free(super))
                {
                    ULONG node, succ, pred;

                    if (mo < O_HEADER || (mo & 1) || mo >= ctx->mem_size ||
                        !(guest_owned(ctx, mo) || guest_in_new(ctx, mo)) ||
                        !m68k_in_mem(ctx, mo - O_HEADER, O_HEADER) ||
                        !guest_class(ctx, m68k_read32(ctx, mo - 4)))
                        return 0;
                    node = mo - O_HEADER;
                    succ = m68k_read32(ctx, node);
                    pred = m68k_read32(ctx, node + 4);
                    if (!succ || !pred || (succ & 1) || (pred & 1) ||
                        !m68k_in_mem(ctx, pred, 4) || !m68k_in_mem(ctx, succ, 8))
                        return 0;
                    if (!m68k_write_allowed(ctx, node) || !m68k_write_allowed(ctx, node + 4) ||
                        !m68k_write_allowed(ctx, pred) || !m68k_write_allowed(ctx, succ + 4))
                        return 0;
                    m68k_write32(ctx, pred, succ);
                    m68k_write32(ctx, succ + 4, pred);
                    m68k_write32(ctx, node, 0);
                    m68k_write32(ctx, node + 4, 0);
                    return TRUE;
                }
                break;
            }
        }
    }
    o = shadow_lookup(ctx, mo);
    if (!o || !mmsg)
        return 0;
    return do_method(ctx, mo, o, mmsg, NULL, NULL, FALSE);
}

static void boopsi_init(struct M68KEmuContext *ctx);

/* ---------------------------------------------------------------------- */
/* datatypes.library (RDT1)                                                */

/* A datatype object is a BOOPSI object: NewDTObjectA hands the program the
   same m68k stand-in as NewObjectA, so amiga.lib DoMethod() on it reaches
   thunk_boopsi_dispatch and the native object. Its attributes are read into
   native IPTR scratch, one at a time, and written to the program as checked
   big-endian 32-bit values: its BitMaps as BitMap stand-ins that stay the
   object's, its BitMapHeader and pen table (PDTA_ColorTable: one UBYTE pen
   per colour, picture.datatype's ColTable[256]) as 68k copies at addresses
   that stay the same while the object lives, and its source palettes as
   refreshed snapshots. Attributes not listed here are
   not read for the program (logged once); objects that are no stand-in take
   the old path. */

/* the native object behind an address that is no stand-in, as the generated
   thunks resolved it; an address in the program's own memory is no
   datatype object and is not passed to native code */
static APTR dt_native(struct M68KEmuContext *ctx, ULONG mo)
{
    APTR o = m68k_to_host_or_shadow(ctx, mo);

    if (o && (UBYTE *)o >= ctx->mem && (UBYTE *)o < ctx->mem + ctx->mem_size)
        return NULL;
    return o;
}

static void dt_log(struct M68KEmuContext *ctx, ULONG bit, const char *what, ULONG tag)
{
    if (ctx->boopsi_logged & bit)
        return;
    ctx->boopsi_logged |= bit;
    m68k_log(ctx, "%s: %s %08lx from 68k code is not supported yet",
             ctx->program_name[0] ? ctx->program_name : "68k program", what, (unsigned long)tag);
}

/* Whether a native BitMap is a classic planar one the program may
   read with the CPU: BMF_STANDARD, neither BMF_SPECIALFMT nor
   BMF_INTERLEAVED, not a HIDD (RTG) bitmap, Depth 1 to 8, BytesPerRow even
   and at most 4094, Rows 1 to 32767, all planes within BITMAP_PLANE_CAP. Those
   are the bitmaps picture.datatype keeps for PDTA_BitMap when the ILBM class
   made them (AllocBitMap without a friend). */
BOOL m68k_bitmap_classic_planar(const struct BitMap *bm)
{
    return bm && (bm->Flags & BMF_STANDARD) && !(bm->Flags & (BMF_SPECIALFMT | BMF_INTERLEAVED)) &&
           bm->pad != HIDD_BM_PAD_MAGIC && bm->Depth >= 1 && bm->Depth <= 8 &&
           bm->BytesPerRow >= 2 && bm->BytesPerRow <= 4094 && !(bm->BytesPerRow & 1) &&
           bm->Rows >= 1 && bm->Rows <= 32767 &&
           (ULONG)bm->Depth * bm->BytesPerRow * bm->Rows <= BITMAP_PLANE_CAP;
}

/* The snapshot of a classic planar BitMap in the program's
   memory: one heap block (kept in the slot, reused at the same size) with
   each plane copied in turn, a NULL plane as zeros and a (PLANEPTR)-1 plane
   as ones; the stand-in gets Flags (BMF_STANDARD, BMF_DISPLAYABLE), Depth,
   pad 0 and Planes[] that point into that block, 0 above Depth. Writes of
   the program to a datatype snapshot are not carried back. AllocBitMap
   instead makes its native planes share this storage. Any other BitMap
   keeps what the shadow layout gives (BytesPerRow, Rows, pad) with Flags, Depth and
   Planes[] 0, and no snapshot.
   FALSE only when the block could not be had. */
BOOL m68k_bitmap_snapshot(struct M68KEmuContext *ctx, ULONG *planes, ULONG *planesize,
                          ULONG m, const struct BitMap *bm)
{
    ULONG plane, size, blk;
    int i;

    if (!m68k_bitmap_classic_planar(bm))
    {
        if (*planes)
            M68KEmu_HeapFree(ctx, *planes, 0);
        *planes = *planesize = 0;
        ctx->mem[m + 4] = ctx->mem[m + 5] = 0;   /* nothing for the CPU: no Flags, Depth or Planes, never stale ones */
        for (i = 0; i < 8; i++)
            m68k_write32(ctx, m + 8 + 4 * i, 0);
        return TRUE;
    }
    plane = (ULONG)bm->BytesPerRow * bm->Rows;
    size = plane * bm->Depth;
    if (*planes && *planesize != size)
    {
        M68KEmu_HeapFree(ctx, *planes, 0);
        *planes = *planesize = 0;
    }
    if (!*planes)
    {
        if (!(blk = M68KEmu_HeapAlloc(ctx, size, 0)))
        {
            ctx->mem[m + 4] = ctx->mem[m + 5] = 0;   /* no snapshot: no Depth, no Planes left to read */
            for (i = 0; i < 8; i++)
                m68k_write32(ctx, m + 8 + 4 * i, 0);
            return FALSE;
        }
        *planes = blk;
        *planesize = size;
    }
    blk = *planes;
    for (i = 0; i < bm->Depth; i++)
    {
        if (!bm->Planes[i])
            memset(ctx->mem + blk + i * plane, 0x00, plane);
        else if (bm->Planes[i] == (PLANEPTR)-1)
            memset(ctx->mem + blk + i * plane, 0xFF, plane);
        else
            memcpy(ctx->mem + blk + i * plane, bm->Planes[i], plane);
    }
    m68k_write16(ctx, m, bm->BytesPerRow);
    m68k_write16(ctx, m + 2, bm->Rows);
    ctx->mem[m + 4] = (UBYTE)(bm->Flags & (BMF_STANDARD | BMF_DISPLAYABLE));
    ctx->mem[m + 5] = bm->Depth;
    m68k_write16(ctx, m + 6, 0);
    for (i = 0; i < 8; i++)
        m68k_write32(ctx, m + 8 + 4 * i, i < bm->Depth ? blk + i * plane : 0);
    return TRUE;
}

static BOOL dt_project(struct M68KEmuContext *ctx, struct M68KBoopsiObj *b, int slot, ULONG m, const struct BitMap *bm)
{
    return m68k_bitmap_snapshot(ctx, &b->dt_planes[slot], &b->dt_planesize[slot], m, bm);
}

/* The m68k BitMap for a BitMap the object owns, one slot per attribute
   (0 PDTA_BitMap, 1 PDTA_DestBitMap): in BitMap layout, under its own shadow
   type so FreeBitMap() does not take it, dropped with the object. The class
   frees and remakes these bitmaps (DTM_PROCLAYOUT with gpl_Initial frees
   DestBM and allocates a new one, FreeSourceBitMap frees SrcBM), so each read
   checks the slot: the same native BitMap is brought up to date in place
   (RDT2: its plane snapshot re-read), another one replaces the stand-in of
   the old. The same native BitMap through both attributes shares one
   stand-in and one snapshot. A BitMap the program has under its own shadow
   keeps it. When a snapshot cannot be had the read is not done and nothing
   new is left behind. */
static ULONG dt_bitmap_out(struct M68KEmuContext *ctx, struct M68KBoopsiObj *b, int slot, struct BitMap *bm)
{
    const struct M68KStructLayout *bl = shadow_find_layout("BitMap");
    int other = !slot, owner;
    ULONG m;

    if (!bl)
        return 0;
    if (b->dt_bm[slot])
    {
        if (bm && shadow_lookup(ctx, b->dt_bm[slot]) == bm)
        {
            owner = b->dt_own[slot] ? slot : other;
            shadow_sync(ctx, bl, b->dt_bm[slot], bm);
            if (dt_project(ctx, b, owner, b->dt_bm[slot], bm))
                return b->dt_bm[slot];
            dt_slot_release(ctx, b, slot);   /* no snapshot: this slot keeps no mapping */
            return 0;
        }
        dt_slot_release(ctx, b, slot);
    }
    if (!bm)
        return 0;
    if (b->dt_bm[other] && shadow_lookup(ctx, b->dt_bm[other]) == bm)
    {
        b->dt_bm[slot] = b->dt_bm[other];
        b->dt_own[slot] = 0;
        shadow_sync(ctx, bl, b->dt_bm[slot], bm);
        if (dt_project(ctx, b, other, b->dt_bm[slot], bm))
            return b->dt_bm[slot];
        dt_slot_release(ctx, b, slot);
        return 0;
    }
    if ((m = native_to_m68k(ctx, bm, bl->shadow_type)))
        return m;
    if (!(m = shadow_create(ctx, bl, bm)))
        return 0;
    for (UWORD k = 0; k < ctx->num_shadows; k++)
        if (ctx->shadow_map[k].m68k_addr == m && ctx->shadow_map[k].type == bl->shadow_type)
        {
            ctx->shadow_map[k].type = SHADOW_DTBITMAP;
            break;
        }
    b->dt_bm[slot] = m;
    b->dt_own[slot] = 1;
    if (!dt_project(ctx, b, slot, m, bm))
    {
        dt_slot_release(ctx, b, slot);   /* rollback: the stand-in goes again */
        return 0;
    }
    return m;
}

/* struct BitMapHeader, 20 bytes in 68k order, kept with the object */
static ULONG dt_bmh_out(struct M68KEmuContext *ctx, struct M68KBoopsiObj *b, const struct BitMapHeader *h)
{
    ULONG m;

    if (!h)
        return 0;
    if (!b->dt_bmh && !(b->dt_bmh = M68KEmu_HeapAlloc(ctx, 20, MEMF_CLEAR)))
        return 0;
    m = b->dt_bmh;
    m68k_write16(ctx, m, h->bmh_Width);
    m68k_write16(ctx, m + 2, h->bmh_Height);
    m68k_write16(ctx, m + 4, (UWORD)h->bmh_Left);
    m68k_write16(ctx, m + 6, (UWORD)h->bmh_Top);
    ctx->mem[m + 8] = h->bmh_Depth;
    ctx->mem[m + 9] = h->bmh_Masking;
    ctx->mem[m + 10] = h->bmh_Compression;
    ctx->mem[m + 11] = h->bmh_Pad;
    m68k_write16(ctx, m + 12, h->bmh_Transparent);
    ctx->mem[m + 14] = h->bmh_XAspect;
    ctx->mem[m + 15] = h->bmh_YAspect;
    m68k_write16(ctx, m + 16, (UWORD)h->bmh_PageWidth);
    m68k_write16(ctx, m + 18, (UWORD)h->bmh_PageHeight);
    return m;
}

/* the pen table (PDTA_ColorTable: one UBYTE pen per colour) for as many
   entries as the object's PDTA_NumColors says, 1 to 256, in a 256-byte block
   kept with the object: its address stays the same for every read */
static ULONG dt_pens_out(struct M68KEmuContext *ctx, struct M68KBoopsiObj *b, Object *o, const UBYTE *pens)
{
    IPTR count = 0;

    if (!pens || GetDTAttrs(o, PDTA_NumColors, (IPTR)&count, TAG_DONE) != 1 || count < 1 || count > 256)
        return 0;
    if (!b->dt_colors)
    {
        if (!(b->dt_colors = M68KEmu_HeapAlloc(ctx, 256, MEMF_CLEAR)))
            return 0;
        b->dt_colorsize = 256;
    }
    memcpy(ctx->mem + b->dt_colors, pens, (size_t)count);
    return b->dt_colors;
}

/* -48: NewDTObjectA(D0=name, A0=attrs) forwards attrs to NewObjectA. */
static IPTR thunk_dt_NewDTObjectA(struct M68KEmuContext *ctx, void *cpu)
{
    ULONG mname = THUNK_D(0), mo;
    struct M68KBoopsiObj *b;
    struct GadgetHead head;
    struct TagItem *t;
    ULONG source_type;
    APTR name;
    Object *o;

    boopsi_init(ctx);
    if (!ctx->boopsi_base)
        return 0;

    t = m68k_to_native_taglist(ctx, THUNK_A(0));
    source_type = GetTagData(DTA_SourceType, DTST_FILE, t);
    if (source_type == DTST_CLIPBOARD)
        name = (APTR)(IPTR)mname;   /* the clipboard unit is a number, including unit zero */
    else
    {
        name = m68k_to_host(ctx, mname);
        if ((mname && (!name || !memchr(name, 0, ctx->mem_size - mname))) ||
            (!name && source_type == DTST_FILE && !GetTagData(DTA_Handle, 0, t) &&
             !GetTagData(DTA_DataType, 0, t)))
        {
            FreeVec(t);
            return 0;
        }
    }
    if (!previous_in(ctx, THUNK_A(0), t, &head))
    {
        FreeVec(t);
        return 0;
    }
    native_bitmap_tags(ctx, t);
    o = (Object *)NewDTObjectA(name, t);
    FreeVec(t);
    if (!o)
        return 0;
    if (!(mo = m68k_object_of(ctx, o)) || !(b = bobj_of(ctx, mo)))
    {
        DisposeDTObject(o);
        if (mo)
        {
            forget_object(ctx, mo);
            M68KEmu_HeapFree(ctx, mo - O_HEADER, 0);
        }
        return 0;
    }
    b->dt_object = TRUE;
    sync_gadget(ctx, mo, o);
    previous_out(ctx, &head, mo, o);
    return mo;
}

/* -54: DisposeDTObject(A0=o) */
static IPTR thunk_dt_DisposeDTObject(struct M68KEmuContext *ctx, void *cpu)
{
    ULONG mo = THUNK_A(0);
    struct M68KBoopsiObj *b = bobj_of(ctx, mo);

    if (!b)
    {
        APTR o = dt_native(ctx, mo);
        if (o)
            DisposeDTObject(o);
        return 0;
    }
    DisposeDTObject((Object *)b->native);
    forget_object(ctx, mo);
    M68KEmu_HeapFree(ctx, mo - O_HEADER, 0);
    return 0;
}

/* the raw 68k value of the k-th DTA_UserData item of a tag list, walked as
   m68k_to_native_taglist walks it */
static ULONG dt_raw_userdata(struct M68KEmuContext *ctx, ULONG p, int k)
{
    ULONG guard = 0;

    while (p && m68k_in_mem(ctx, p, 8) && guard++ < 2048)
    {
        ULONG tag = m68k_read32(ctx, p), v = m68k_read32(ctx, p + 4);

        if (tag == TAG_DONE)
            break;
        if (tag == TAG_MORE) { p = v; continue; }
        if (tag == TAG_SKIP) { p += 8 * (v + 1); continue; }
        p += 8;
        if (tag == DTA_UserData && k-- == 0)
            return v;
    }
    return 0;
}

/* -60: SetDTAttrsA(A0=o, A1=win, A2=req, A3=attrs): DTA_UserData is the
   program's own value and is passed as it is; other tags as for any call */
static IPTR thunk_dt_SetDTAttrsA(struct M68KEmuContext *ctx, void *cpu)
{
    ULONG mo = THUNK_A(0);
    struct M68KBoopsiObj *b = bobj_of(ctx, mo);
    Object *o = b ? (Object *)b->native : dt_native(ctx, mo);
    struct TagItem *t = m68k_to_native_taglist(ctx, THUNK_A(3));
    struct Window *win = (struct Window *)m68k_to_host_or_shadow(ctx, THUNK_A(1));
    struct Requester *req = (struct Requester *)m68k_to_host_or_shadow(ctx, THUNK_A(2));
    IPTR r = 0;

    if (b && t)
    {
        int k = 0;

        for (struct TagItem *ti = t; ti->ti_Tag != TAG_DONE; ti++)
            if (ti->ti_Tag == DTA_UserData)
                ti->ti_Data = dt_raw_userdata(ctx, THUNK_A(3), k++);
            else if (ti->ti_Tag != PDTA_BitMap)
                dt_log(ctx, 32, "SetDTAttrsA tag (passed as for any call)", ti->ti_Tag);
    }
    if (o)
    {
        if (!class_rec(ctx, OCLASS(o)))
            native_bitmap_tags(ctx, t);
        r = SetDTAttrsA(o, win, req, t);
    }
    FreeVec(t);
    return r;
}

/* -66: GetDTAttrsA(A0=o, A2=attrs) -> D0 the number of attributes read */
static IPTR thunk_dt_GetDTAttrsA(struct M68KEmuContext *ctx, void *cpu)
{
    ULONG mo = THUNK_A(0), p = THUNK_A(2), n = 0, guard = 0;
    struct M68KBoopsiObj *b = bobj_of(ctx, mo);
    Object *o;

    if (!b)
    {
        APTR no = dt_native(ctx, mo);
        struct TagItem *t;
        IPTR r;

        if (!no)
            return 0;
        t = m68k_to_native_taglist(ctx, p);
        r = GetDTAttrsA(no, t);
        FreeVec(t);
        return r;
    }
    o = (Object *)b->native;
    while (p && m68k_in_mem(ctx, p, 8) && guard++ < 256)
    {
        ULONG tag = m68k_read32(ctx, p), ms = m68k_read32(ctx, p + 4), out;
        IPTR v = 0;

        if (tag == TAG_DONE)
            break;
        if (tag == TAG_MORE) { p = ms; continue; }
        if (tag == TAG_SKIP) { p += 8 * (ms + 1); continue; }
        p += 8;
        if (tag == TAG_IGNORE)
            continue;
        if (tag == PDTA_CRegs || tag == PDTA_ColorRegisters)
        {
            n += dt_palette_get(ctx, b, tag, ms);
            continue;
        }
        if (tag != PDTA_BitMap && tag != PDTA_DestBitMap && tag != PDTA_BitMapHeader && tag != PDTA_ColorTable &&
            tag != PDTA_NumColors && tag != PDTA_ModeID && tag != DTA_UserData)
        {
            dt_log(ctx, 16, "GetDTAttrsA tag (not read)", tag);
            continue;
        }
        if (!m68k_in_mem(ctx, ms, 4) || (ms & 1) || !m68k_write_allowed(ctx, ms) ||
            GetDTAttrs(o, tag, (IPTR)&v, TAG_DONE) != 1)
            continue;
        switch (tag)
        {
        case PDTA_BitMap:
        case PDTA_DestBitMap:
            out = dt_bitmap_out(ctx, b, tag == PDTA_DestBitMap, (struct BitMap *)v);
            break;
        case PDTA_BitMapHeader:
            out = dt_bmh_out(ctx, b, (const struct BitMapHeader *)v);
            break;
        case PDTA_ColorTable:
            out = dt_pens_out(ctx, b, o, (const UBYTE *)v);
            break;
        case PDTA_NumColors:
        case PDTA_ModeID:
        default:   /* DTA_UserData also keeps its 32-bit value */
            out = (ULONG)v;
            break;
        }
        if (v && !out && tag != PDTA_NumColors && tag != PDTA_ModeID && tag != DTA_UserData)
            continue;   /* nothing the program could use: not counted, nothing written */
        m68k_write32(ctx, ms, out);
        n++;
    }
    return n;
}

/* -90: DoDTMethodA(A0=o, A1=win, A2=req, A3=msg) */
static IPTR thunk_dt_DoDTMethodA(struct M68KEmuContext *ctx, void *cpu)
{
    ULONG mo = THUNK_A(0), mmsg = THUNK_A(3);
    Object *o = dt_native(ctx, mo);
    struct Window *win = m68k_to_host_or_shadow(ctx, THUNK_A(1));
    struct Requester *req = m68k_to_host_or_shadow(ctx, THUNK_A(2));
    Msg msg = m68k_to_host_or_shadow(ctx, mmsg);

    if (!o || !msg)
        return 0;
    if (msg == m68k_to_host(ctx, mmsg))
    {
        if (!m68k_in_mem(ctx, mmsg, 4))
            return 0;
        if (m68k_read32(ctx, mmsg) == DTM_PROCLAYOUT)
            return dt_proclayout(ctx, mo, o, mmsg, win, req);
    }
    return DoDTMethodA(o, win, req, msg);
}

const struct M68KThunkEntry m68kemu_datatypes_manual[] = {
    { 48, thunk_dt_NewDTObjectA },
    { 54, thunk_dt_DisposeDTObject },
    { 60, thunk_dt_SetDTAttrsA },
    { 66, thunk_dt_GetDTAttrsA },
    { 90, thunk_dt_DoDTMethodA },
};
const ULONG m68kemu_datatypes_manual_count = sizeof(m68kemu_datatypes_manual) / sizeof(m68kemu_datatypes_manual[0]);

static const struct M68KThunkEntry boopsi_tab[] = {
    { 30, thunk_boopsi_dispatch },
};

static void boopsi_init(struct M68KEmuContext *ctx)
{
    if (!ctx->boopsi_base)
        ctx->boopsi_base = M68KEmu_SetupLibBase(ctx, ctx->num_libs, NULL, 8, boopsi_tab, 1, NULL, 0);
}

/* ---------------------------------------------------------------------- */
/* intuition                                                               */


/* intuition -636: NewObjectA(A0=class, A1=classID, A2=tags) */
IPTR m68k_NewObjectA(struct M68KEmuContext *ctx, void *cpu)
{
    Class *cl = THUNK_A(0) ? shadow_lookup(ctx, THUNK_A(0)) : NULL;
    CONST_STRPTR id = THUNK_A(1) ? (CONST_STRPTR)m68k_to_host(ctx, THUNK_A(1)) : NULL;
    struct TagItem *t;
    Object *o;
    ULONG mo, mine = 0;
    UWORD stashed;
    struct M68KTaskState *ts;
    struct M68KClassRec *rec;
    Class *req;
    struct GadgetHead head;

    boopsi_init(ctx);
    if (THUNK_A(0) && !cl)
    {
        m68k_log(ctx, "%s: NewObject of a class written in 68k code is not supported yet",
                 ctx->program_name[0] ? ctx->program_name : "68k program");
        return 0;
    }
    ts = m68k_ts(ctx);
    stashed = ts->nstash;
    req = cl ? cl : (id ? FindClass((ClassID)id) : NULL);   /* by name: the public class it names */
    rec = class_rec(ctx, req);
    if (rec && ts->gnew_count >= sizeof(ts->gnewstack) / sizeof(ts->gnewstack[0]))
        return 0;
    t = object_tags_in(ctx, THUNK_A(2), 0, req);
    if (!previous_in(ctx, THUNK_A(2), t, &head))
    {
        FreeVec(t);
        keep_discard(ctx, stashed);
        return 0;
    }
    if (rec)
    {
        ts->gnewstack[ts->gnew_count].cl = req;
        ts->gnewstack[ts->gnew_count].depth = ts->msgdepth;
        ts->gnewstack[ts->gnew_count].obj = 0;
        ts->gnew_count++;
    }
    o = NewObjectA(cl, cl ? NULL : (UBYTE *)id, t);
    if (rec)
        mine = ts->gnewstack[--ts->gnew_count].obj;
    if (ctx->trace_calls)
    {
        bug("[m68kemu] NewObject %s -> %p\n", cl ? (cl->cl_ID ? (const char *)cl->cl_ID : "(private)") : (id ? (const char *)id : "?"), o);
        for (struct TagItem *ti = t; ti && ti->ti_Tag != TAG_DONE; ti++)
            bug("[m68kemu]   tag %08lx = %p\n", (unsigned long)ti->ti_Tag, (APTR)ti->ti_Data);
    }
    FreeVec(t);
    if (!o)
    {
        keep_discard(ctx, stashed);
        if (mine && rec)
        {
            /* made by its 68k class in 68k memory: an object of the class asked
               for, with its header in the program's memory, stays in 68k code */
            if (!(mine & 1) && mine < ctx->mem_size && m68k_in_mem(ctx, mine - O_HEADER, O_HEADER) && m68k_read32(ctx, mine - 4) == rec->m68k)
            {
                if (guest_own(ctx, mine))
                    return mine;
                guest_method(ctx, mine, OM_DISPOSE, 0, 0);
            }
            else if (!ctx->gobjs_bad_said)
            {
                ctx->gobjs_bad_said = TRUE;
                m68k_log(ctx, "%s: a 68k class returned %08lx, not an object of its own in the program's memory; it is not used",
                         ctx->program_name[0] ? ctx->program_name : "68k program", (unsigned long)mine);
            }
        }
        return 0;
    }
    mo = m68k_object_of(ctx, o);
    if (!mo)
    {
        DisposeObject(o);
        keep_discard(ctx, stashed);
        return 0;
    }
    keep_adopt(ctx, stashed, mo);
    sync_gadget(ctx, mo, o);
    previous_out(ctx, &head, mo, o);
    return mo;
}

/* intuition -642: DisposeObject(A0=object) */
IPTR m68k_DisposeObject(struct M68KEmuContext *ctx, void *cpu)
{
    ULONG mo = THUNK_A(0);
    Object *o = shadow_lookup(ctx, mo);
    if (o)
    {
        struct WindowClose closed = {0};
        if (!window_close_method(ctx, mo, o, OM_DISPOSE, OCLASS(o), &closed))
            return 0;
        DisposeObject(o);
        if (window_close_finish(ctx, &closed))
            finish_object_dispose(ctx, mo, o);
    }
    else if (guest_owned(ctx, mo))
    {
        guest_disown(ctx, mo);
        guest_method(ctx, mo, OM_DISPOSE, 0, 0);
    }
    else if (guest_in_new(ctx, mo))
        guest_method(ctx, mo, OM_DISPOSE, 0, 0);
    return 0;
}

/* intuition -648: SetAttrsA(A0=object, A1=tags) */
IPTR m68k_SetAttrsA(struct M68KEmuContext *ctx, void *cpu)
{
    ULONG mo = THUNK_A(0);
    Object *o = shadow_lookup(ctx, mo);
    struct TagItem *t;
    IPTR r;
    if (!o)
        return (guest_owned(ctx, mo) || guest_in_new(ctx, mo))
            ? guest_method(ctx, mo, OM_SET, THUNK_A(1), 0) : 0;
    t = object_tags_in(ctx, THUNK_A(1), mo, OCLASS(o));
    r = SetAttrsA(o, t);
    FreeVec(t);
    sync_gadget(ctx, mo, o);
    return (ULONG)r;
}

/* intuition -654: GetAttr(D0=attr, A0=object, A1=storage) */
IPTR m68k_GetAttr(struct M68KEmuContext *ctx, void *cpu)
{
    ULONG mo = THUNK_A(0);
    Object *o = shadow_lookup(ctx, mo);
    if (!o)
        return (guest_owned(ctx, mo) || guest_in_new(ctx, mo))
            ? guest_method(ctx, mo, OM_GET, THUNK_D(0), THUNK_A(1)) : 0;
    return get_attr(ctx, mo, o, THUNK_D(0), THUNK_A(1));
}

/* intuition -660: SetGadgetAttrsA(A0=gadget, A1=window, A2=requester, A3=tags) */
IPTR m68k_SetGadgetAttrsA(struct M68KEmuContext *ctx, void *cpu)
{
    ULONG mo = THUNK_A(0);
    Object *o = shadow_lookup(ctx, mo);
    struct Window *w = THUNK_A(1) ? shadow_lookup(ctx, THUNK_A(1)) : NULL;
    struct TagItem *t;
    IPTR r;
    if (!o) return 0;
    t = object_tags_in(ctx, THUNK_A(3), mo, OCLASS(o));
    r = SetGadgetAttrsA((struct Gadget *)o, w, NULL, t);
    FreeVec(t);
    sync_gadget(ctx, mo, o);
    return (ULONG)r;
}

/* intuition -810: DoGadgetMethodA(A0=gadget, A1=window, A2=requester, A3=msg) */
IPTR m68k_DoGadgetMethodA(struct M68KEmuContext *ctx, void *cpu)
{
    ULONG mo = THUNK_A(0);
    Object *o = shadow_lookup(ctx, mo);
    struct Window *w = THUNK_A(1) ? shadow_lookup(ctx, THUNK_A(1)) : NULL;
    if (!o || !THUNK_A(3)) return 0;
    return do_method(ctx, mo, o, THUNK_A(3), w, NULL, TRUE);
}

/* ---------------------------------------------------------------------- */
/* class libraries                                                         */

static struct M68KClassLib *clib_of(struct M68KEmuContext *ctx, ULONG base)
{
    for (int i = 0; i < M68KEMU_MAX_CLIBS; i++)
        if (ctx->clibs[i].m68k == base && base)
            return &ctx->clibs[i];
    return NULL;
}

#define CLIB (clib_of(ctx, THUNK_A(6)))

/* -30: xxx_GetClass() */
static IPTR thunk_clib_GetClass(struct M68KEmuContext *ctx, void *cpu)
{
    struct M68KClassLib *c = CLIB;
    Class *cl;
    if (!c) return 0;
    cl = AROS_LVO_CALL0(Class *, struct Library *, c->native, 5, );
    return m68k_class_of(ctx, cl);
}

/* label nodes: an m68k Node standing in for the native one */
static ULONG node_out(struct M68KEmuContext *ctx, struct Node *n)
{
    ULONG mn;
    if (!n) return 0;
    if (!(mn = M68KEmu_HeapAlloc(ctx, NODE_SIZE, MEMF_CLEAR)))
        return 0;
    memset(ctx->mem + mn, 0, NODE_SIZE);
    if (!shadow_register(ctx, mn, n, SHADOW_BNODE))
    {
        M68KEmu_HeapFree(ctx, mn, 0);
        return 0;
    }
    return mn;
}

/* -36: AllocXxxNodeA(A0=tags) or (D0=n, A0=tags) */
static IPTR thunk_clib_AllocNode(struct M68KEmuContext *ctx, void *cpu)
{
    struct M68KClassLib *c = CLIB;
    struct TagItem *t;
    struct Node *n;
    if (!c) return 0;
    t = tags_in(ctx, THUNK_A(0), 0);
    keep_adopt(ctx, 0, 0);
    if (c->kind == CK_NODES)
        n = AROS_LVO_CALL1(struct Node *, AROS_LCA(struct TagItem *, t, A0),
                           struct Library *, c->native, 6, );
    else
        n = AROS_LVO_CALL2(struct Node *, AROS_LCA(UWORD, (UWORD)THUNK_D(0), D0),
                           AROS_LCA(struct TagItem *, t, A0),
                           struct Library *, c->native, 6, );
    FreeVec(t);
    return node_out(ctx, n);
}

/* -42: FreeXxxNode(A0=node) */
static IPTR thunk_clib_FreeNode(struct M68KEmuContext *ctx, void *cpu)
{
    struct M68KClassLib *c = CLIB;
    ULONG mn = THUNK_A(0);
    struct Node *n = shadow_lookup(ctx, mn);
    if (!c || !n) return 0;
    AROS_LVO_CALL1NR(void, AROS_LCA(struct Node *, n, A0), struct Library *, c->native, 7, );
    shadow_remove(ctx, mn);
    M68KEmu_HeapFree(ctx, mn, 0);
    return 0;
}

/* -48: SetXxxNodeAttrsA(A0=node, A1=tags) */
static IPTR thunk_clib_SetNodeAttrs(struct M68KEmuContext *ctx, void *cpu)
{
    struct M68KClassLib *c = CLIB;
    struct Node *n = shadow_lookup(ctx, THUNK_A(0));
    struct TagItem *t;
    if (!c || !n) return 0;
    t = tags_in(ctx, THUNK_A(1), 0);
    keep_adopt(ctx, 0, 0);
    AROS_LVO_CALL2NR(void, AROS_LCA(struct Node *, n, A0), AROS_LCA(struct TagItem *, t, A1),
                     struct Library *, c->native, 8, );
    FreeVec(t);
    return 0;
}

/* -54: GetXxxNodeAttrsA(A0=node, A1=tags): the data of each tag is a storage address */
static IPTR thunk_clib_GetNodeAttrs(struct M68KEmuContext *ctx, void *cpu)
{
    struct M68KClassLib *c = CLIB;
    struct Node *n = shadow_lookup(ctx, THUNK_A(0));
    ULONG p = THUNK_A(1);
    if (!c || !n) return 0;
    for (; p; p += 8)
    {
        ULONG tag = m68k_read32(ctx, p), st = m68k_read32(ctx, p + 4);
        struct TagItem one[2];
        IPTR v = 0;
        if (tag == TAG_DONE) break;
        if (tag == TAG_MORE) { p = st - 8; continue; }
        if (tag == TAG_IGNORE || tag == TAG_SKIP) continue;
        one[0].ti_Tag = tag; one[0].ti_Data = (IPTR)&v;
        one[1].ti_Tag = TAG_DONE;
        AROS_LVO_CALL2NR(void, AROS_LCA(struct Node *, n, A0), AROS_LCA(struct TagItem *, one, A1),
                         struct Library *, c->native, 9, );
        if (st)
            m68k_write32(ctx, st, value_to_m68k(ctx, v));
    }
    return 0;
}

/* layout.gadget -48: RethinkLayout(A0=gadget, A1=window, A2=requester, D0=refresh) */
static IPTR thunk_clib_RethinkLayout(struct M68KEmuContext *ctx, void *cpu)
{
    struct M68KClassLib *c = CLIB;
    Object *o = shadow_lookup(ctx, THUNK_A(0));
    struct Window *w = THUNK_A(1) ? shadow_lookup(ctx, THUNK_A(1)) : NULL;
    if (!c || !o) return 0;
    return AROS_LVO_CALL4(BOOL, AROS_LCA(struct Gadget *, (struct Gadget *)o, A0),
                          AROS_LCA(struct Window *, w, A1), AROS_LCA(struct Requester *, NULL, A2),
                          AROS_LCA(BOOL, (BOOL)THUNK_D(0), D0),
                          struct Library *, c->native, 8, );
}

/* layout.gadget -60: PAGE_GetClass() */
static IPTR thunk_clib_PageGetClass(struct M68KEmuContext *ctx, void *cpu)
{
    struct M68KClassLib *c = CLIB;
    Class *cl;
    if (!c) return 0;
    cl = AROS_LVO_CALL0(Class *, struct Library *, c->native, 10, );
    return m68k_class_of(ctx, cl);
}

/* listbrowser.gadget -90: FreeListBrowserList(A0=list): the program's list of m68k nodes */
static IPTR thunk_clib_FreeLBList(struct M68KEmuContext *ctx, void *cpu)
{
    struct M68KClassLib *c = CLIB;
    ULONG ml = THUNK_A(0), n, next;
    int guard = 0;
    if (!c || !ml) return 0;
    for (n = m68k_read32(ctx, ml); n && (next = m68k_read32(ctx, n)) && guard++ < 65536; n = next)
    {
        struct Node *nn = shadow_lookup(ctx, n);
        if (nn)
            AROS_LVO_CALL1NR(void, AROS_LCA(struct Node *, nn, A0), struct Library *, c->native, 7, );
        shadow_remove(ctx, n);
        M68KEmu_HeapFree(ctx, n, 0);
    }
    /* empty list */
    m68k_write32(ctx, ml, ml + 4);
    m68k_write32(ctx, ml + 4, 0);
    m68k_write32(ctx, ml + 8, ml);
    return 0;
}

static const struct M68KThunkEntry clib_plain[] = {
    { 30, thunk_clib_GetClass },
};
static const struct M68KThunkEntry clib_layout[] = {
    { 30, thunk_clib_GetClass },
    { 48, thunk_clib_RethinkLayout },
    { 60, thunk_clib_PageGetClass },
};
static const struct M68KThunkEntry clib_nodes[] = {
    { 30, thunk_clib_GetClass },
    { 36, thunk_clib_AllocNode },
    { 42, thunk_clib_FreeNode },
    { 48, thunk_clib_SetNodeAttrs },
    { 54, thunk_clib_GetNodeAttrs },
};
static const struct M68KThunkEntry clib_listbrowser[] = {
    { 30, thunk_clib_GetClass },
    { 36, thunk_clib_AllocNode },
    { 42, thunk_clib_FreeNode },
    { 48, thunk_clib_SetNodeAttrs },
    { 54, thunk_clib_GetNodeAttrs },
    { 90, thunk_clib_FreeLBList },
};

static BOOL ends_with(const char *s, const char *suffix)
{
    size_t ls = strlen(s), lx = strlen(suffix);
    return ls >= lx && strcmp(s + ls - lx, suffix) == 0;
}

/* OpenLibrary of a .class/.gadget/.image: the native class library behind an
   m68k base with its functions; 0 when it is not a class or has no native */
ULONG m68k_open_class_library(struct M68KEmuContext *ctx, const char *name, ULONG version)
{
    const char *base = strrchr(name, '/');
    struct Library *native;
    const struct M68KThunkEntry *tab = clib_plain;
    ULONG ntab = 1, mb;
    UBYTE kind = CK_PLAIN;
    int i, slot = -1;

    if (!ends_with(name, ".class") && !ends_with(name, ".gadget") && !ends_with(name, ".image"))
        return 0;
    base = base ? base + 1 : name;
    boopsi_init(ctx);

    for (i = 0; i < M68KEMU_MAX_CLIBS; i++)
    {
        if (ctx->clibs[i].m68k && strcmp(ctx->clibs[i].name, base) == 0)
            return ctx->clibs[i].m68k;
        if (!ctx->clibs[i].m68k && slot < 0) slot = i;
    }
    if (slot < 0)
        return 0;
    if (!(native = OpenLibrary((CONST_STRPTR)name, version)))
        return 0;

    if (!strcmp(base, "layout.gadget"))
        tab = clib_layout, ntab = 3, kind = CK_LAYOUT;
    else if (!strcmp(base, "chooser.gadget") || !strcmp(base, "clicktab.gadget"))
        tab = clib_nodes, ntab = 5, kind = CK_NODES;
    else if (!strcmp(base, "radiobutton.gadget") || !strcmp(base, "speedbar.gadget"))
        tab = clib_nodes, ntab = 5, kind = CK_NODES_N;
    else if (!strcmp(base, "listbrowser.gadget"))
        tab = clib_listbrowser, ntab = 6, kind = CK_LISTBROWSER;

    mb = M68KEmu_SetupLibBase(ctx, ctx->num_libs, base, 24, tab, ntab, NULL, 0);
    if (!mb)
    {
        CloseLibrary(native);
        return 0;
    }
    m68k_write16(ctx, mb + M68K_LIB_VERSION, native->lib_Version);
    m68k_write16(ctx, mb + M68K_LIB_REVISION, native->lib_Revision);
    ctx->clibs[slot].m68k = mb;
    ctx->clibs[slot].native = native;
    ctx->clibs[slot].kind = kind;
    strncpy(ctx->clibs[slot].name, base, sizeof(ctx->clibs[slot].name) - 1);
    return mb;
}

void m68k_boopsi_cleanup(struct M68KEmuContext *ctx)
{
    m68k_image_cache_free(ctx);
    for (int i = 0; i < M68KEMU_MAX_CLIBS; i++)
        if (ctx->clibs[i].native)
            CloseLibrary(ctx->clibs[i].native);
    for (int i = 0; i < M68KEMU_MAX_BLISTS; i++)
        FreeVec(ctx->blists[i].native);
    for (int i = 0; i < M68KEMU_CLASS_BLOCKS - 1; i++)
        FreeVec(ctx->m68kclass_more[i]);
    for (int i = 0; i < M68KEMU_GOBJ_BLOCKS - 1; i++)
    {
        FreeVec(ctx->gobj_more[i]);
        ctx->gobj_more[i] = NULL;
    }
    ctx->num_gobjs = 0;
}

/* ---------------------------------------------------------------------- */
/* classes written in 68k code                                            */
/*
   MakeClass gives the program an m68k IClass whose dispatcher hook it
   fills in. Behind it is a native class whose dispatcher runs that hook
   as 68k code, so native code (NewObject by name, intuition, gadgets)
   reaches the program's methods. The method is passed in 68k layout;
   when the 68k code hands it on to its superclass, the superclass gets
   the native method it came from. Objects keep their instance data in
   the m68k stand-in, behind the superclass's part.
*/

static ULONG tags_out(struct M68KEmuContext *ctx, struct TagItem *t)
{
    struct TagItem *ts = t, *ti;
    ULONG n = 0, mt, p;

    /* newest first: a freed copy's address comes back for the next one */
    for (int k = 1; k <= 8 && k <= ctx->num_tagorigin; k++)
    {
        int i = (ctx->num_tagorigin - k) & 7;
        ULONG m = ctx->tagorigin[i].m68k, q = m;
        struct TagItem *s = t;
        BOOL same = (ctx->tagorigin[i].native == t && t && m);

        /* the program's own list, if the native copy still matches it */
        while (same && (ti = NextTagItem(&s)))
        {
            ULONG tag;
            do
            {
                tag = m68k_read32(ctx, q);
                if (tag == TAG_MORE) q = m68k_read32(ctx, q + 4);
                else if (tag == TAG_IGNORE) q += 8;
                else if (tag == TAG_SKIP) q += 8 * (m68k_read32(ctx, q + 4) + 1);
            } while (q && q < ctx->mem_size && (tag == TAG_MORE || tag == TAG_IGNORE || tag == TAG_SKIP));
            if (!q || q >= ctx->mem_size || tag != ti->ti_Tag)
                same = FALSE;
            q += 8;
        }
        if (same)
            return m;
    }
    while (NextTagItem(&ts))
        n++;
    if (!(mt = M68KEmu_HeapAlloc(ctx, 8 * (n + 1), 0)))
        return 0;
    for (p = mt, ts = t; (ti = NextTagItem(&ts)); p += 8)
    {
        m68k_write32(ctx, p, ti->ti_Tag);
        m68k_write32(ctx, p + 4, (ULONG)ti->ti_Data);
    }
    m68k_write32(ctx, p, TAG_DONE);
    m68k_write32(ctx, p + 4, 0);
    return mt | 0x80000000;    /* allocated here: freed after the method */
}

/* Keep ownership outside the message. The program can change its pointers. */
struct MethodShadows
{
    ULONG rp, gi_rp, gi;
};

static void method_port_free(struct M68KEmuContext *ctx, ULONG mrp)
{
    if (mrp)
    {
        shadow_remove(ctx, mrp);
        M68KEmu_HeapFree(ctx, mrp, M68K_SIZEOF_RASTPORT);
    }
}

static void method_done(struct M68KEmuContext *ctx, const struct MethodShadows *s)
{
    if (s->gi)
        shadow_destroy(ctx, shadow_find_layout("GadgetInfo"), s->gi);
    method_port_free(ctx, s->gi_rp);
    method_port_free(ctx, s->rp);
}

static BOOL method_port(struct M68KEmuContext *ctx, ULONG field, struct RastPort *rp,
                        ULONG *owned)
{
    ULONG m = m68k_method_rp(ctx, rp, owned);

    m68k_write32(ctx, field, m);
    return !rp || m;
}

static BOOL method_drawinfo(struct M68KEmuContext *ctx, ULONG field, struct DrawInfo *di)
{
    ULONG m = (di) ? shadow_create_by_name(ctx, "DrawInfo", di) : 0;

    m68k_write32(ctx, field, m);
    return !di || m;
}

/* The generated GadgetInfo layout stops inside gi_Domain. Fill the missing
   fields and use the program's existing addresses for the enclosing objects. */
static BOOL method_ginfo(struct M68KEmuContext *ctx, ULONG field, struct GadgetInfo *gi,
                         struct MethodShadows *s)
{
    const struct M68KStructLayout *layout;
    ULONG m;

    if (!gi)
        return TRUE;
    layout = shadow_find_layout("GadgetInfo");
    if (!layout)
        return FALSE;
    m = native_to_m68k(ctx, gi, layout->shadow_type);
    if (!m)
        m = s->gi = shadow_create(ctx, layout, gi);
    if (!m)
        return FALSE;
    m68k_write32(ctx, field, m);
    m68k_write32(ctx, m, native_to_m68k(ctx, gi->gi_Screen, 0));
    m68k_write32(ctx, m + 4, native_to_m68k(ctx, gi->gi_Window, M68K_SHADOW_WINDOW));
    m68k_write32(ctx, m + 8, native_to_m68k(ctx, gi->gi_Requester, 0));
    m68k_write32(ctx, m + 16, native_to_m68k(ctx, gi->gi_Layer, M68K_SHADOW_LAYER));
    m68k_write16(ctx, m + 20, gi->gi_Domain.Left);
    m68k_write16(ctx, m + 22, gi->gi_Domain.Top);
    m68k_write16(ctx, m + 24, gi->gi_Domain.Width);
    m68k_write16(ctx, m + 26, gi->gi_Domain.Height);
    ctx->mem[m + 28] = gi->gi_Pens.DetailPen;
    ctx->mem[m + 29] = gi->gi_Pens.BlockPen;
    return method_port(ctx, m + 12, gi->gi_RastPort, &s->gi_rp) &&
           method_drawinfo(ctx, m + 30, gi->gi_DrInfo);
}

static void method_size(struct M68KEmuContext *ctx, ULONG field, const struct impSize *size)
{
    m68k_write16(ctx, field, size->Width);
    m68k_write16(ctx, field + 2, size->Height);
}

static BOOL image_method_out(struct M68KEmuContext *ctx, ULONG m, Msg msg,
                             struct MethodShadows *s)
{
    if (msg->MethodID == IM_HITTEST || msg->MethodID == IM_HITFRAME)
    {
        struct impHitTest *hit = (struct impHitTest *)msg;

        m68k_write16(ctx, m + 4, hit->imp_Point.X);
        m68k_write16(ctx, m + 6, hit->imp_Point.Y);
        if (msg->MethodID == IM_HITFRAME)
            method_size(ctx, m + 8, &hit->imp_Dimensions);
        return TRUE;
    }
    if (msg->MethodID == IM_ERASE || msg->MethodID == IM_ERASEFRAME)
    {
        struct impErase *erase = (struct impErase *)msg;

        m68k_write16(ctx, m + 8, erase->imp_Offset.X);
        m68k_write16(ctx, m + 10, erase->imp_Offset.Y);
        if (msg->MethodID == IM_ERASEFRAME)
            method_size(ctx, m + 12, &erase->imp_Dimensions);
        return method_port(ctx, m + 4, erase->imp_RPort, &s->rp);
    }
    struct impDraw *draw = (struct impDraw *)msg;

    m68k_write16(ctx, m + 8, draw->imp_Offset.X);
    m68k_write16(ctx, m + 10, draw->imp_Offset.Y);
    m68k_write32(ctx, m + 12, draw->imp_State);
    if (msg->MethodID == IM_DRAWFRAME)
        method_size(ctx, m + 20, &draw->imp_Dimensions);
    return method_port(ctx, m + 4, draw->imp_RPort, &s->rp) &&
           method_drawinfo(ctx, m + 16, draw->imp_DrInfo);
}

static BOOL method_out(struct M68KEmuContext *ctx, ULONG m, Msg msg, struct MethodShadows *s)
{
    switch (msg->MethodID)
    {
    case IM_DRAW:
    case IM_DRAWFRAME:
    case IM_ERASE:
    case IM_ERASEFRAME:
    case IM_HITTEST:
    case IM_HITFRAME:
        return image_method_out(ctx, m, msg, s);
    case OM_NEW:
    case OM_SET:
    case OM_UPDATE:
    case OM_NOTIFY:
        return method_ginfo(ctx, m + 8, ((struct opSet *)msg)->ops_GInfo, s);
    case GM_RENDER:
    {
        struct gpRender *render = (struct gpRender *)msg;

        m68k_write32(ctx, m + 12, render->gpr_Redraw);
        return method_port(ctx, m + 8, render->gpr_RPort, &s->rp) &&
               method_ginfo(ctx, m + 4, render->gpr_GInfo, s);
    }
    case GM_GOACTIVE:
    case GM_HANDLEINPUT:
    {
        struct gpInput *input = (struct gpInput *)msg;

        m68k_write16(ctx, m + 16, input->gpi_Mouse.X);
        m68k_write16(ctx, m + 18, input->gpi_Mouse.Y);
        return method_ginfo(ctx, m + 4, input->gpi_GInfo, s);
    }
    case GM_GOINACTIVE:
        m68k_write32(ctx, m + 8, ((struct gpGoInactive *)msg)->gpgi_Abort);
        return method_ginfo(ctx, m + 4, ((struct gpGoInactive *)msg)->gpgi_GInfo, s);
    case GM_LAYOUT:
        m68k_write32(ctx, m + 8, ((struct gpLayout *)msg)->gpl_Initial);
        return method_ginfo(ctx, m + 4, ((struct gpLayout *)msg)->gpl_GInfo, s);
    default:
        return TRUE;
    }
}

AROS_UFH3(static IPTR, m68k_class_hook,
    AROS_UFHA(struct Hook *, h, A0),
    AROS_UFHA(Object *, o, A2),
    AROS_UFHA(Msg, msg, A1))
{
    AROS_USERFUNC_INIT

    struct M68KClassRec *rec = (struct M68KClassRec *)h->h_Data;
    struct M68KEmuContext *ctx = rec->ctx;
    struct M68KTaskState *ts = m68k_ts_find(ctx, FindTask(NULL));
    ULONG entry = m68k_read32(ctx, rec->m68k + CL_ENTRY), mmsg, mobj, mtags = 0, mstore = 0, r;
    ULONG regs[15] = { 0 };
    struct MethodShadows shadows = { 0 };

    /* only the program's own tasks run its code; from elsewhere (an input
       handler rendering a gadget) the superclass does the work */
    if (!ts || !entry || ts->msgdepth >= 16 ||
        !(mmsg = M68KEmu_HeapAlloc(ctx, 32, 0)))
    {
        native_super_list(ctx, rec->native->cl_Super, msg);
        return DoSuperMethodA(rec->native, o, msg);
    }
    memset(ctx->mem + mmsg, 0, 32);
    m68k_write32(ctx, mmsg, msg->MethodID);
    if (!method_out(ctx, mmsg, msg, &shadows))
    {
        method_done(ctx, &shadows);
        M68KEmu_HeapFree(ctx, mmsg, 32);
        native_super_list(ctx, rec->native->cl_Super, msg);
        return DoSuperMethodA(rec->native, o, msg);
    }
    switch (msg->MethodID)
    {
    case OM_NEW:
    case OM_SET:
    case OM_UPDATE:
    case OM_NOTIFY:
        mtags = tags_out(ctx, ((struct opSet *)msg)->ops_AttrList);
        m68k_write32(ctx, mmsg + 4, mtags & 0x7fffffff);
        if (msg->MethodID != OM_NEW && msg->MethodID != OM_SET)
            m68k_write32(ctx, mmsg + 12, ((struct opUpdate *)msg)->opu_Flags);
        break;
    case OM_GET:
        if ((mstore = M68KEmu_HeapAlloc(ctx, 4, 0)))
        {
            m68k_write32(ctx, mstore, 0);
            m68k_write32(ctx, mmsg + 4, ((struct opGet *)msg)->opg_AttrID);
            m68k_write32(ctx, mmsg + 8, mstore);
        }
        break;
    }
    mobj = msg->MethodID == OM_NEW ? m68k_class_of(ctx, (Class *)o) : m68k_object_of(ctx, o);

    ts->msgstack[ts->msgdepth].m68k = mmsg;
    ts->msgstack[ts->msgdepth].native = msg;
    ts->msgstack[ts->msgdepth].obj = o;
    ts->msgdepth++;
    regs[8] = rec->m68k;            /* A0: the hook, which is the class */
    regs[9] = mmsg;                 /* A1 */
    regs[10] = mobj;                /* A2 */
    regs[14] = ctx->m68k_sysbase;   /* A6 */
    r = M68KEmu_Call68k(ctx, ts->cur_cpu, entry, regs);
    ts->msgdepth--;
    method_done(ctx, &shadows);

    if (mstore)
    {
        if (r && ((struct opGet *)msg)->opg_Storage)
            *((struct opGet *)msg)->opg_Storage = m68k_read32(ctx, mstore);
        M68KEmu_HeapFree(ctx, mstore, 4);
    }
    if (mtags & 0x80000000)
    {
        ULONG n = 0;
        while (m68k_read32(ctx, (mtags & 0x7fffffff) + 8 * n) != TAG_DONE)
            n++;
        M68KEmu_HeapFree(ctx, mtags & 0x7fffffff, 8 * (n + 1));
    }
    M68KEmu_HeapFree(ctx, mmsg, 32);
    if (msg->MethodID == OM_NEW)
    {
        void *no = r ? shadow_typed(ctx, r, SHADOW_BOBJ) : NULL;
        UWORD count = ts->gnew_count;

        /* made by the 68k class in 68k memory itself: native Intuition gets
           no object; the NewObjectA from 68k code that asked hands it on.
           Only a BOOPSI object's stand-in is a native object; an address
           standing for anything else is none, and none of the program's */
        if (r && !no && !shadow_lookup(ctx, r) && count &&
            ts->gnewstack[count - 1].cl == (APTR)o &&
            ts->gnewstack[count - 1].depth == ts->msgdepth)
            ts->gnewstack[count - 1].obj = r;
        return (IPTR)no;
    }
    if (msg->MethodID == OM_DISPOSE && !object_dispose_active(ts, o) &&
        !window_dispose_refused(ts, o))
        finish_object_dispose(ctx, mobj, o);
    return r;

    AROS_USERFUNC_EXIT
}

/* intuition -678: MakeClass(A0=classID, A1=superClassID, A2=superClassPtr, D0=instSize, D1=flags) */
IPTR m68k_MakeClass(struct M68KEmuContext *ctx, void *cpu)
{
    ULONG mid = THUNK_A(0), msid = THUNK_A(1), size = THUNK_D(0), mc;
    Class *super = THUNK_A(2) ? shadow_lookup(ctx, THUNK_A(2)) : NULL, *cl;
    struct M68KClassRec *rec;
    char *id = NULL;
    ULONG off, msuper;

    boopsi_init(ctx);
    if ((THUNK_A(2) && !super) || !class_room(ctx))
        return 0;
    if (mid && mid < ctx->mem_size && (id = AllocVec(strlen((char *)ctx->mem + mid) + 1, MEMF_ANY)))
        strcpy(id, (char *)ctx->mem + mid);
    cl = MakeClass((ClassID)id, super ? NULL : (msid ? (ClassID)(ctx->mem + msid) : NULL), super, size, 0);
    if (!cl)
    {
        FreeVec(id);
        return 0;
    }
    off = class_body(ctx, cl->cl_Super);
    if (!(mc = M68KEmu_HeapAlloc(ctx, CL_SIZE + 64, 0)))
    {
        FreeClass(cl);
        FreeVec(id);
        return 0;
    }
    /* the program's stand-in for the native superclass needs a shadow entry
       too: without it the class would have no superclass for 68k code */
    msuper = m68k_class_of(ctx, cl->cl_Super);
    if (cl->cl_Super && !msuper)
    {
        M68KEmu_HeapFree(ctx, mc, CL_SIZE + 64);
        FreeClass(cl);
        FreeVec(id);
        return 0;
    }
    memset(ctx->mem + mc, 0, CL_SIZE + 64);
    m68k_write32(ctx, mc + 24, msuper);
    if (id)
    {
        strncpy((char *)ctx->mem + mc + CL_SIZE, id, 63);
        m68k_write32(ctx, mc + CL_ID, mc + CL_SIZE);
    }
    m68k_write16(ctx, mc + 32, off);
    m68k_write16(ctx, mc + 34, size);

    /* the shadow table is shared with objects, ports and tasks and may be full:
       without its entry the program could neither use nor free the class */
    if (!shadow_register(ctx, mc, cl, SHADOW_BCLASS))
    {
        M68KEmu_HeapFree(ctx, mc, CL_SIZE + 64);
        FreeClass(cl);
        FreeVec(id);
        return 0;
    }
    rec = class_slot(ctx, ctx->num_m68kclasses++);
    rec->ctx = ctx;
    rec->m68k = mc;
    rec->native = cl;
    rec->body = (off + size + 3) & ~3;
    rec->id = id;
    cl->cl_Dispatcher.h_Entry = (HOOKFUNC)m68k_class_hook;
    cl->cl_Dispatcher.h_Data = rec;
    return mc;
}

/* intuition -684 AddClass, -708 RemoveClass (A0=class) */
IPTR m68k_AddClass(struct M68KEmuContext *ctx, void *cpu)
{
    Class *cl = THUNK_A(0) ? shadow_lookup(ctx, THUNK_A(0)) : NULL;
    if (cl)
        AddClass(cl);
    return 0;
}

IPTR m68k_RemoveClass(struct M68KEmuContext *ctx, void *cpu)
{
    Class *cl = THUNK_A(0) ? shadow_lookup(ctx, THUNK_A(0)) : NULL;
    if (cl)
        RemoveClass(cl);
    return 0;
}

/* intuition -714: FreeClass(A0=class) */
IPTR m68k_FreeClass(struct M68KEmuContext *ctx, void *cpu)
{
    ULONG mc = THUNK_A(0);
    Class *cl = mc ? shadow_lookup(ctx, mc) : NULL;
    struct M68KClassRec *rec = class_rec(ctx, cl);

    if (!rec || !FreeClass(cl))
        return FALSE;
    guest_class_gone(ctx, mc);
    FreeVec(rec->id);
    shadow_remove(ctx, mc);
    M68KEmu_HeapFree(ctx, mc, CL_SIZE + 64);
    class_drop(ctx, rec);
    return TRUE;
}

/* intuition -666: NextObject(A0=objectPtrPtr): the program's own lists of
   objects, in its memory: the node after the state, its object after the
   12-byte _Object header */
IPTR m68k_NextObject(struct M68KEmuContext *ctx, void *cpu)
{
    ULONG pp = THUNK_A(0), node, next;

    if (!m68k_in_mem(ctx, pp, 4) || !(node = m68k_read32(ctx, pp)) || !m68k_in_mem(ctx, node, 12))
        return 0;
    if (!(next = m68k_read32(ctx, node)))
        return 0;
    m68k_write32(ctx, pp, next);
    return node + O_HEADER;
}

/* intuition -672: FindClass(A0=classID): the class's m68k IClass */
IPTR m68k_FindClass(struct M68KEmuContext *ctx, void *cpu)
{
    ULONG id = THUNK_A(0);
    Class *cl;

    if (!id || id >= ctx->mem_size)
        return 0;
    boopsi_init(ctx);
    cl = FindClass((ClassID)(ctx->mem + id));
    return cl ? m68k_class_of(ctx, cl) : 0;
}
