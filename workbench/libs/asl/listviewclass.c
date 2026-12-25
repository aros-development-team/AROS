/*
    Copyright (C) 1995-2011, The AROS Development Team. All rights reserved.
*/

#include <proto/alib.h>
#include <proto/exec.h>
#include <proto/dos.h>
#include <proto/utility.h>
#include <proto/intuition.h>
#include <proto/graphics.h>
#include <proto/cybergraphics.h>
#include <proto/layers.h>
#include <exec/memory.h>
#include <intuition/screens.h>
#include <intuition/icclass.h>
#include <intuition/cghooks.h>
#include <intuition/imageclass.h>
#include <intuition/gadgetclass.h>
#include <graphics/gfx.h>
#include <cybergraphx/cybergraphics.h>

#include <string.h>

#include "asl_intern.h"
#include "layout.h"

#define SDEBUG 0
#define DEBUG 0

#include <aros/debug.h>

#define CLASS_ASLBASE ((struct AslBase_intern *)cl->cl_UserData)
#define HOOK_ASLBASE  ((struct AslBase_intern *)hook->h_Data)

#define AslBase CLASS_ASLBASE

/***********************************************************************************/

#undef AslBase
#define AslBase HOOK_ASLBASE

/************************
**  ASLLVRenderHook()  **
************************/
AROS_UFH3(IPTR, ASLLVRenderHook,
    AROS_UFHA(struct Hook *,            hook,           A0),
    AROS_UFHA(struct Node *,            node,           A2),
    AROS_UFHA(struct ASLLVDrawMsg *,    msg,            A1)
)
{
    AROS_USERFUNC_INIT

    IPTR retval;

    if (msg->lvdm_MethodID == LV_DRAW)
    {
        struct DrawInfo *dri = msg->lvdm_DrawInfo;
        struct RastPort *rp  = msg->lvdm_RastPort;

        WORD min_x = msg->lvdm_Bounds.MinX;
        WORD min_y = msg->lvdm_Bounds.MinY;
        WORD max_x = msg->lvdm_Bounds.MaxX;
        WORD max_y = msg->lvdm_Bounds.MaxY;

        UWORD erasepen = BACKGROUNDPEN;
        UWORD textpen = TEXTPEN;

        SetDrMd(rp, JAM1);


        switch (msg->lvdm_State)
        {
            case ASLLVR_SELECTED:
                erasepen = FILLPEN;
                textpen = FILLTEXTPEN;

                /* Fall through */

            case ASLLVR_NORMAL:
            {
                WORD numfit;
                struct TextExtent te;

                SetAPen(rp, dri->dri_Pens[erasepen]);
                RectFill(rp, min_x, min_y, max_x, max_y);

                if (node) if (node->ln_Name)
                {
                    UWORD len = strlen(node->ln_Name);

                    numfit = TextFit(rp,
                                     node->ln_Name,
                                     len,
                                     &te,
                                     NULL,
                                     1,
                                     max_x - min_x + 1 - BORDERLVITEMSPACINGX * 2,
                                     max_y - min_y + 1);

                    if (numfit < len) numfit++;

                    SetAPen(rp, dri->dri_Pens[textpen]);

                    /* Render text */
                    Move(rp, min_x + BORDERLVITEMSPACINGX,
                             min_y + BORDERLVITEMSPACINGY + rp->Font->tf_Baseline);
                    Text(rp, node->ln_Name, numfit);
                }

            } break;
        }

        retval = ASLLVCB_OK;
     }
     else
     {
        retval = ASLLVCB_UNKNOWN;
     }

     return retval;

     AROS_USERFUNC_EXIT
}

/***********************************************************************************/

#undef AslBase
#define AslBase CLASS_ASLBASE

static struct Node *findnode(Class *cl, Object *o, WORD which)
{
    struct AslListViewData      *data;
    struct Node                 *node = NULL;

    data = INST_DATA(cl, o);

    if (data->nodetable)
    {
        if ((which < data->total) && (which >= 0)) node = data->nodetable[which];
    } else {
        node = FindListNode(data->labels, which);
    }

    return node;
}

/***********************************************************************************/

static void makenodetable(Class *cl, Object *o)
{
    struct AslListViewData *data;

    data = INST_DATA(cl, o);

    if (data->nodetable)
    {
        FreeVec(data->nodetable);
        data->nodetable = NULL;
    }

    /* data->total must be correct here */

    if (data->total > 0)
    {
        if ((data->nodetable = AllocVec(sizeof(struct Node *) * data->total, MEMF_PUBLIC)))
        {
            struct Node *node, **nodeptr = data->nodetable;
            ForeachNode(data->labels, node)
            {
                *nodeptr++ = node;
            }
        }
    }
}

/***********************************************************************************/

static void renderitem(Class *cl, Object *o, struct Node *node, WORD liney, struct RastPort *rp)
{
    struct AslListViewData      *data;
    struct ASLLVDrawMsg         msg;

    data = INST_DATA(cl, o);

    if (data->font) SetFont(rp, data->font);

    msg.lvdm_MethodID = ASLLV_DRAW;
    msg.lvdm_RastPort = rp;
    msg.lvdm_DrawInfo = data->ld->ld_Dri;
    msg.lvdm_Bounds.MinX  = data->minx + BORDERLVSPACINGX;
    msg.lvdm_Bounds.MaxX  = data->maxx - BORDERLVSPACINGX;
    msg.lvdm_Bounds.MinY  = data->miny + BORDERLVSPACINGY + liney * data->lineheight -
                            (data->toppixel % data->lineheight);
    msg.lvdm_Bounds.MaxY  = msg.lvdm_Bounds.MinY + data->lineheight - 1;
    msg.lvdm_State = node ? (IS_SELECTED(node) ? ASLLVR_SELECTED : ASLLVR_NORMAL) : ASLLVR_NORMAL;

    if (data->renderrect)
    {
        if (!AndRectRect(data->renderrect, &msg.lvdm_Bounds, NULL)) return;
    }

    CallHookPkt(data->renderhook, node, &msg);
}

/***********************************************************************************/

static void renderallitems(Class *cl, Object *o, struct RastPort *rp)
{
    struct AslListViewData *data;
    struct Node *node;
    LONG i, visible;

    data = INST_DATA(cl, o);

    node = findnode(cl, o, data->top);

    visible = data->visiblepixels + data->lineheight - 1 + (data->toppixel % data->lineheight);
    visible /= data->lineheight;

    //kprintf("renderallitem: lineheight %d visible %d visiblepixels %d  toppixel %d\n",
    //        data->lineheight, visible, data->visiblepixels, data->toppixel);

    for(i = 0; i < visible; i++)
    {
        if (node) if (!node->ln_Succ) node = NULL;

        renderitem(cl, o, node , i, rp);

        if (node) node = node->ln_Succ;
    }
}

/***********************************************************************************/

static void rendersingleitem(Class *cl, Object *o, struct GadgetInfo *gi, WORD which)
{
    struct AslListViewData *data;

    data = INST_DATA(cl, o);

    if (!gi) return;
    if (which < data->top) return;
    if (which >= data->total) return;

    if ((which - data->top) <
        (data->visiblepixels + data->lineheight - 1 + (data->toppixel % data->lineheight)) / data->lineheight)
    {
        struct RastPort *rp;

        if ((rp = ObtainGIRPort(gi)))
        {
            struct gpRender gpr;

            data->rendersingleitem = which;

            gpr.MethodID   = GM_RENDER;
            gpr.gpr_GInfo  = gi;
            gpr.gpr_RPort  = rp;
            gpr.gpr_Redraw = GREDRAW_UPDATE;

            DoMethodA(o, (Msg)&gpr);

            ReleaseGIRPort(rp);

        } /* if ((rp = ObtainGIRPort(msg->gpi_GInfo))) */

    } /* if ((which >= data->top) && ... */

}

/***********************************************************************************/

static WORD mouseitem(Class *cl, Object *o, WORD mousex, WORD mousey)
{
    struct AslListViewData      *data;
    WORD                        result = -5;

    data = INST_DATA(cl, o);

    if (mousey < BORDERLVSPACINGY)
    {
        result = -1;
    }
    else if (mousey > data->maxy - data->miny - BORDERLVSPACINGY)
    {
        result = -2;
    }
    else if (mousex < BORDERLVSPACINGX)
    {
        result = -3;
    }
    else if (mousex > data->maxx - data->minx - BORDERLVSPACINGX)
    {
        result = -4;
    }
    else
    {
        LONG i = (mousey - BORDERLVSPACINGY + (data->toppixel % data->lineheight)) / data->lineheight;
        LONG visible;

        visible = data->visiblepixels + data->lineheight - 1 + (data->toppixel % data->lineheight);
        visible /= data->lineheight;

        if (i < visible)
        {
            struct Node *node;

            i += data->top;

            if ((node = findnode(cl, o, i)))
            {
                result = i;
            }
        }
    }

    //kprintf("mouseitem : %d\n", result);

    return result;
}

/***********************************************************************************/

/* propgclass stores PGA_Top, PGA_Total and PGA_Visible as UWORD. If the height
   of the list in pixels doesn't fit, the scroller has to work with lines. */

static LONG scrollerunit(struct AslListViewData *data)
{
    return (data->totalpixels > 0xFFFF) ? data->lineheight : 1;
}

/***********************************************************************************/

static LONG scrollertop(struct AslListViewData *data)
{
    LONG unit = scrollerunit(data);

    /* Round up, so that the scroller is at its end when the list is */
    return (data->toppixel + unit - 1) / unit;
}

/***********************************************************************************/

static void notifyall(Class *cl, Object *o, struct GadgetInfo *gi, STACKULONG flags)
{
    struct AslListViewData      *data = INST_DATA(cl, o);
    LONG                        unit = scrollerunit(data);
    struct TagItem              tags[] =
    {
        {ASLLV_Top              , data->top                 },
        {ASLLV_ScrollerTop      , scrollertop(data)         },
        {ASLLV_Total            , data->total               },
        {ASLLV_ScrollerTotal    , data->totalpixels / unit  },
        {ASLLV_Visible          , data->visible             },
        {ASLLV_ScrollerVisible  , data->visiblepixels / unit},
        {ASLLV_DeltaFactor      , data->lineheight / unit   },
        {TAG_DONE                                           }
    };
    struct opUpdate              opu;

    opu.MethodID     = OM_NOTIFY;
    opu.opu_AttrList = tags;
    opu.opu_GInfo    = gi;
    opu.opu_Flags    = flags;

    D(bug("asl listview notify all: top = %d (%d) total = %d (%d) visible  = %d (%d)\n",
         data->top, data->toppixel,
         data->total, data->totalpixels,
         data->visible, data->visiblepixels));

    DoSuperMethodA(cl, o, (Msg)&opu);

};

/***********************************************************************************/

static void notifytop(Class *cl, Object *o, struct GadgetInfo *gi, STACKULONG flags)
{
    struct AslListViewData      *data = INST_DATA(cl, o);
    struct TagItem              tags[] =
    {
        {ASLLV_Top          , data->top         },
        {ASLLV_ScrollerTop  , scrollertop(data) },
        {TAG_DONE                               }
    };
    struct opUpdate             opu;

    opu.MethodID     = OM_NOTIFY;
    opu.opu_AttrList = tags;
    opu.opu_GInfo    = gi;
    opu.opu_Flags    = flags;

    D(bug("asl listview notify top: top = %d\n", data->top));

    DoSuperMethodA(cl, o, (Msg)&opu);

};

/***********************************************************************************/

IPTR AslListView__OM_SET(Class * cl, Object * o, struct opSet * msg)
{
    struct AslListViewData      *data = INST_DATA(cl, o);
    struct TagItem              *tag, *tstate = msg->ops_AttrList;
    IPTR                        retval, tidata;
    BOOL                        redraw = FALSE, notify_all = FALSE, notify_top = FALSE;
    LONG                        newtop;

    retval = DoSuperMethod(cl, o, OM_SET, (IPTR) msg->ops_AttrList, (IPTR) msg->ops_GInfo);

    while((tag = NextTagItem(&tstate)))
    {
        tidata = tag->ti_Data;

        switch(tag->ti_Tag)
        {
            case ASLLV_Top:
            case ASLLV_TopPixel:
            case ASLLV_ScrollerTop:
                newtop = (LONG)tidata;
                if (tag->ti_Tag == ASLLV_Top)
                {
                    newtop *= data->lineheight;
                }
                else if (tag->ti_Tag == ASLLV_ScrollerTop)
                {
                    /* The scroller also reports back the values which it got
                       from us. Ignore them, because they may be rounded. */
                    if (newtop == scrollertop(data)) break;

                    newtop *= scrollerunit(data);
                }

                if (newtop + data->visiblepixels > data->totalpixels)
                {
                    newtop = data->totalpixels - data->visiblepixels;
                }
                if (newtop < 0) newtop = 0;

                if (newtop != data->toppixel)
                {
                    data->scroll    = redraw ? 0 : newtop - data->toppixel;
                    data->top       = newtop / data->lineheight;
                    data->toppixel  = newtop;
                    notify_top      = TRUE;
                    redraw          = TRUE;
                }
                break;

            case ASLLV_MakeVisible:
                newtop = (LONG)tidata * data->lineheight;

                if (newtop < 0)
                {
                    newtop = 0;
                }
                else if (newtop >= data->totalpixels)
                {
                    newtop = data->totalpixels - 1;
                    if (newtop < 0) newtop = 0;
                }

                /* No need to do anything if it is already visible */

                if (newtop < data->toppixel)
                {
                    /* new_top already okay */

                    data->scroll   = redraw ? 0 : newtop - data->toppixel;
                    data->top      = newtop / data->lineheight;
                    data->toppixel = newtop;
                    notify_top     = TRUE;
                    redraw         = TRUE;
                }
                else if (newtop > data->toppixel + data->visiblepixels - data->lineheight)
                {
                    newtop -= (data->visiblepixels - data->lineheight);
                    data->scroll   = redraw ? 0 : newtop - data->toppixel;
                    data->top      = newtop / data->lineheight;
                    data->toppixel = newtop;
                    notify_top     = TRUE;
                    redraw         = TRUE;
                }
                break;

            case ASLLV_Active:
                {
                    struct Node *node;
                    WORD        old_active = data->active;

                    data->active = (WORD)tidata;

                    if (data->domultiselect)
                    {
                        WORD n = 0;
                        ForeachNode(data->labels, node)
                        {
                            if (IS_MULTISEL(node) && IS_SELECTED(node) && (n != data->active))
                            {
                                MARK_UNSELECTED(node);
                                rendersingleitem(cl, o, msg->ops_GInfo, n);
                            }
                            n++;
                        }
                    } else {
                        if ((node = findnode(cl, o, old_active)))
                        {
                            MARK_UNSELECTED(node);
                            rendersingleitem(cl, o, msg->ops_GInfo, old_active);
                        }
                    }

                    if ((node = findnode(cl, o, data->active)))
                    {
                        if (!data->domultiselect || IS_MULTISEL(node))
                        {
                            MARK_SELECTED(node);
                            rendersingleitem(cl, o, msg->ops_GInfo, data->active);
                        }
                    }

                }
                break;

            case ASLLV_Labels:
                data->labels = tidata ? (struct List *)tidata : &data->emptylist;
                data->total = CountNodes(data->labels, 0);
                data->totalpixels = data->total * data->lineheight;
                data->active = -1;

                if (!data->layouted)
                {
                    data->visible = data->total;
                    data->visiblepixels = data->visible * data->lineheight;
                }

                if (data->toppixel + data->visiblepixels > data->totalpixels)
                {
                    data->toppixel = data->totalpixels - data->visiblepixels;
                }
                if (data->toppixel < 0) data->toppixel = 0;
                data->top = data->toppixel / data->lineheight;

                if (!data->layouted)
                {
                    data->visiblepixels = data->totalpixels;
                    data->visible = data->total;
                }

                makenodetable(cl, o);

                notify_all = TRUE;
                redraw     = TRUE;
                break;

            case ASLLV_DoMultiSelect:
                data->domultiselect = tidata ? TRUE : FALSE;
                break;

            case ASLLV_DoSaveMode:
                data->dosavemode = tidata ? TRUE : FALSE;
                break;

            case ASLLV_ReadOnly:
                data->readonly = tidata ? TRUE : FALSE;
                break;

            case ASLLV_Font:
                data->font = (struct TextFont *)tidata;
                break;

        } /* switch(tag->ti_Tag) */

    } /* while((tag = NextTagItem(&tsate))) */

    if (redraw)
    {
        struct RastPort *rp;
        struct gpRender gpr;

        if ((rp = ObtainGIRPort(msg->ops_GInfo)))
        {
            gpr.MethodID   = GM_RENDER;
            gpr.gpr_GInfo  = msg->ops_GInfo;
            gpr.gpr_RPort  = rp;
            gpr.gpr_Redraw = GREDRAW_UPDATE;

            DoMethodA(o, (Msg)&gpr);

            ReleaseGIRPort(rp);
        }
    }

    if (notify_all)
    {
        notifyall(cl, o, msg->ops_GInfo, 0);
    }
    else if (notify_top)
    {
        notifytop(cl, o, msg->ops_GInfo, 0);
    }

    return retval;
}

/***********************************************************************************/

IPTR AslListView__OM_NEW(Class * cl, Object * o, struct opSet * msg)
{
    struct AslListViewData      *data;
    struct TagItem              fitags[] =
    {
        {IA_FrameType, FRAME_BUTTON},
        {IA_EdgesOnly, TRUE        },
        {TAG_DONE, 0UL}
    };

    struct Gadget *g = (struct Gadget *)DoSuperMethodA(cl, o, (Msg)msg);
    if (g)
    {
        data = INST_DATA(cl, g);

        /* We want to get a GM_LAYOUT message, no matter if gadget is GFLG_RELRIGHT/RELBOTTOM/
           RELWIDTH/RELHEIGHT or not */
        g->Flags |= GFLG_RELSPECIAL;

        data->frame = NewObjectA(NULL, FRAMEICLASS, fitags);
        data->ld = (struct LayoutData *)GetTagData(GA_UserData, 0, msg->ops_AttrList);

        if (!data->ld || !data->frame)
        {
            CoerceMethod(cl, (Object *)g, OM_DISPOSE);
            g = NULL;
        }
        else
        {
           data->itemheight = GetTagData(ASLLV_ItemHeight, data->ld->ld_Font->tf_YSize, msg->ops_AttrList);
           data->spacing    = GetTagData(ASLLV_Spacing, BORDERLVITEMSPACINGY * 2, msg->ops_AttrList);

           data->lineheight = data->itemheight + data->spacing;

           NEWLIST(&data->emptylist);
           data->labels = &data->emptylist;
           data->active = -1;
           data->rendersingleitem = -1;

           data->renderhook = (struct Hook *)GetTagData(ASLLV_CallBack, 0, msg->ops_AttrList);
           data->default_renderhook.h_Entry = (APTR) AROS_ASMSYMNAME(ASLLVRenderHook);
           data->default_renderhook.h_SubEntry = NULL;
           data->default_renderhook.h_Data = (APTR)AslBase;
           if (!data->renderhook) data->renderhook = &data->default_renderhook;

           AslListView__OM_SET(cl, (Object *)g, msg);
        }
    }

    return (IPTR)g;
}

/***********************************************************************************/

IPTR AslListView__OM_GET(Class * cl, Object * o, struct opGet *msg)
{
    struct AslListViewData      *data;
    IPTR                        retval = 1;

    data = INST_DATA(cl, o);

    switch(msg->opg_AttrID)
    {
        case ASLLV_Active:
            *msg->opg_Storage = data->active;
            break;

        case ASLLV_Top:
            *msg->opg_Storage = data->top;
            break;

        case ASLLV_TopPixel:
            *msg->opg_Storage = data->toppixel;
            break;

        case ASLLV_Total:
            *msg->opg_Storage = data->total;
            break;

        case ASLLV_TotalPixels:
            *msg->opg_Storage = data->totalpixels;
            break;

        case ASLLV_Visible:
            *msg->opg_Storage = data->visible;
            break;

        case ASLLV_VisiblePixels:
            *msg->opg_Storage = data->visiblepixels;
            break;

        default:
            retval = DoSuperMethodA(cl, o, (Msg)msg);
            break;

    } /* switch(msg->opg_AttrID) */

    return retval;
}

/***********************************************************************************/

IPTR AslListView__OM_DISPOSE(Class * cl, Object * o, Msg msg)
{
    struct AslListViewData      *data;
    IPTR                        retval;

    data = INST_DATA(cl, o);
    if (data->frame) DisposeObject(data->frame);
    if (data->nodetable) FreeVec(data->nodetable);
    retval = DoSuperMethodA(cl, o, msg);

    return retval;
}

/***********************************************************************************/

IPTR AslListView__GM_GOACTIVE(Class *cl, Object *o, struct gpInput *msg)
{
    struct AslListViewData      *data;
    WORD                        i;
    IPTR                        retval = GMR_NOREUSE;

    data = INST_DATA(cl, o);
    if ((data->total < 1) || (data->readonly)) return retval;

    i = mouseitem(cl, o, msg->gpi_Mouse.X, msg->gpi_Mouse.Y);

    if (i >= 0)
    {
        struct Node *node;

        if ((node = findnode(cl, o, i)))
        {
            ULONG sec, micro;

            CurrentTime(&sec, &micro);

            if (data->domultiselect && IS_MULTISEL(node) &&
                (msg->gpi_IEvent->ie_Qualifier & (IEQUALIFIER_LSHIFT | IEQUALIFIER_RSHIFT)))
            {
                data->multiselecting = TRUE;
            }
            else
            {
                data->multiselecting = FALSE;

                if (data->domultiselect)
                {
                    struct Node *node;
                    WORD        n = 0;

                    ForeachNode(data->labels, node)
                    {
                        if (IS_MULTISEL(node) && IS_SELECTED(node) && (n != data->active))
                        {
                            MARK_UNSELECTED(node);
                            rendersingleitem(cl, o, msg->gpi_GInfo, n);
                        }
                        n++;
                    }
                }
            }

            data->doubleclicked = FALSE;
            if (data->active == i)
            {
                if (DoubleClick(data->clicksec, data->clickmicro, sec, micro))
                {
                    data->doubleclicked = TRUE;
                }
            }
            else
            {
                if (!data->multiselecting && (data->active >= 0))
                {
                    struct Node *oldnode = findnode(cl, o, data->active);

                    MARK_UNSELECTED(oldnode);
                    rendersingleitem(cl, o, msg->gpi_GInfo, data->active);
                }

                MARK_SELECTED(node);
                rendersingleitem(cl, o, msg->gpi_GInfo, i);

                data->active = i;

            } /* if (data->active != i) */

            data->clicksec   = sec;
            data->clickmicro = micro;

            retval = GMR_MEACTIVE;

        } /* if ((node = findnode(cl, o, i))) */

    } /* if (i >= 0) */

    return retval;
}

/***********************************************************************************/

IPTR AslListView__GM_HANDLEINPUT(Class *cl, Object *o, struct gpInput *msg)
{
    struct AslListViewData *data;
    UWORD                  code;
    IPTR                   retval = GMR_MEACTIVE;

    data = INST_DATA(cl, o);

    switch(msg->gpi_IEvent->ie_Class)
    {
        case IECLASS_TIMER:
            code = IECODE_NOBUTTON;
            /* fall through */

        case IECLASS_RAWMOUSE:
            code = msg->gpi_IEvent->ie_Code;

            switch(code)
            {
                case SELECTUP:
                    *msg->gpi_Termination =
                        (data->doubleclicked ? ASLLV_CODE_DOUBLECLICK : 0) |
                        (data->multiselecting ? ASLLV_CODE_MULTISELECT : 0);
                    retval = GMR_VERIFY | GMR_NOREUSE;
                    break;

                case IECODE_NOBUTTON:
                {
                    WORD n = mouseitem(cl, o, msg->gpi_Mouse.X, msg->gpi_Mouse.Y);

                    if ((n == -1) && (data->active > 0)) n = data->active - 1;
                    if ((n == -2) && (data->active < data->total - 1)) n = data->active + 1;

                    if ((n >= 0) && (n != data->active))
                    {
                        struct Node *old = findnode(cl, o, data->active);
                        struct Node *new = findnode(cl, o, n);

                        if (data->multiselecting && new)
                        {
                            if (!IS_MULTISEL(new)) new = NULL;
                        }

                        if (new && old)
                        {
                            if (!data->multiselecting)
                            {
                                MARK_UNSELECTED(old);
                                rendersingleitem(cl, o, msg->gpi_GInfo, data->active);
                            }
                            else
                            {
                                ULONG i;
                                struct Node *tmp;

                                if (n > data->active)
                                {
                                    if (n-data->active > 1)
                                    {
                                        for (i = data->active+1; i < n; i++)
                                        {
                                            tmp = findnode(cl, o, i);

                                            if (!IS_SELECTED(tmp))
                                            {
                                                MARK_SELECTED(tmp);
                                                rendersingleitem(cl, o, msg->gpi_GInfo, i);
                                            }
                                        }
                                    }
                                }
                                else if(data->active-n > 1)
                                {
                                    for(i = data->active-1; i > n; i--)
                                    {
                                        tmp = findnode(cl, o, i);

                                        if (!IS_SELECTED(tmp))
                                        {
                                            MARK_SELECTED(findnode(cl, o, i));
                                            rendersingleitem(cl, o, msg->gpi_GInfo, i);
                                        }
                                    }
                                }
                            }

                            MARK_SELECTED(new);
                            rendersingleitem(cl, o, msg->gpi_GInfo, n);

                            data->active = n;
                        }

                        if ((n * data->lineheight < data->toppixel) ||
                            (n * data->lineheight > data->toppixel + data->visiblepixels - data->lineheight))
                        {
                            struct RastPort *rp;

                            if (n * data->lineheight < data->toppixel)
                            {
                                LONG newtop = n * data->lineheight;
                                data->scroll = newtop - data->toppixel;
                                data->toppixel = newtop;
                                data->top = newtop / data->lineheight;
                            }
                            else
                            {
                                LONG newtop = n * data->lineheight - (data->visiblepixels - data->lineheight);

                                data->scroll = newtop - data->toppixel;
                                data->toppixel = newtop;
                                data->top = newtop / data->lineheight;
                            }

                            if ((rp = ObtainGIRPort(msg->gpi_GInfo)))
                            {
                                struct gpRender gpr;

                                gpr.MethodID   = GM_RENDER;
                                gpr.gpr_GInfo  = msg->gpi_GInfo;
                                gpr.gpr_RPort  = rp;
                                gpr.gpr_Redraw = GREDRAW_UPDATE;

                                DoMethodA(o, (Msg)&gpr);

                                ReleaseGIRPort(rp);
                            }

                            notifytop(cl, o, msg->gpi_GInfo, OPUF_INTERIM);

                        } /* if ((n < data->top) || (n >= data->top + data->visible)) */

                    } /* if ((n >= 0) && (n != data->active)) */
                    break;
                }

            } /* switch(msg->gpi_IEvent->ie_Code) */
            break;

    } /* switch(msg->gpi_IEvent->ie_Class) */

    return retval;
}

/***********************************************************************************/

IPTR AslListView__GM_LAYOUT(Class *cl, struct Gadget *g, struct gpLayout *msg)
{
    struct AslListViewData      *data;
    IPTR                        retval = 0;

    data = INST_DATA(cl, g);

    if (msg->gpl_GInfo)
    {
        LONG newtop = data->toppixel;
        LONG newvisible = data->visiblepixels;

        getgadgetcoords(g, msg->gpl_GInfo, &data->minx, &data->miny, &data->width, &data->height);

        data->maxx = data->minx + data->width  - 1;
        data->maxy = data->miny + data->height - 1;

        newvisible = (data->height - BORDERLVSPACINGY * 2);
        if (newtop + newvisible > data->totalpixels)
        {
            newtop = data->totalpixels - newvisible;
        }
        if (newtop < 0) newtop = 0;

        if ((newtop != data->toppixel) || (newvisible != data->visiblepixels) || (!data->layouted))
        {
            data->toppixel = newtop;
            data->top = newtop / data->lineheight;
            data->visiblepixels = newvisible;
            data->visible = newvisible / data->lineheight;

            notifyall(cl, (Object *)g, msg->gpl_GInfo, 0);
        }

        data->layouted = TRUE;

        retval = 1;
    }

    return retval;
}

/***********************************************************************************/

IPTR AslListView__GM_RENDER(Class *cl, Object *o, struct gpRender *msg)
{
    struct AslListViewData      *data;
    struct Region               *clip, *oldclip = NULL;
    BOOL                        updating = FALSE;
    IPTR                        retval = 0;

    data = INST_DATA(cl, o);

    if (msg->gpr_Redraw == GREDRAW_REDRAW)
    {
        struct TagItem im_tags[] =
        {
            {IA_Width           , data->width           },
            {IA_Height          , data->height          },
            {IA_Recessed        , data->readonly        },
            {TAG_DONE                                   }
        };

        SetAttrsA(data->frame, im_tags);

        DrawImageState(msg->gpr_RPort,
                       (struct Image *)data->frame,
                       data->minx,
                       data->miny,
                       IDS_NORMAL,
                       msg->gpr_GInfo->gi_DrInfo);
    #if AVOID_FLICKER
        {
            struct IBox ibox, fbox;

            fbox.Left = data->minx;
            fbox.Top = data->miny;
            fbox.Width = data->maxx  - data->minx + 1;
            fbox.Height = data->maxy - data->miny + 1;

            ibox.Left = data->minx + BORDERLVSPACINGX;
            ibox.Top = data->miny  + BORDERLVSPACINGY;
            ibox.Width = (data->maxx - data->minx + 1) - BORDERLVSPACINGX * 2;
            ibox.Height = (data->maxy - data->miny + 1) - BORDERLVSPACINGY * 2;

            PaintInnerFrame(msg->gpr_RPort,
                            msg->gpr_GInfo->gi_DrInfo,
                            data->frame,
                            &fbox,
                            &ibox,
                            msg->gpr_GInfo->gi_DrInfo->dri_Pens[data->dosavemode ? TEXTPEN : BACKGROUNDPEN],
                            AslBase);

        }

    #endif

    }

    if ((clip = NewRectRegion(data->minx + BORDERLVSPACINGX,
                              data->miny + BORDERLVSPACINGY,
                              data->maxx - BORDERLVSPACINGX,
                              data->maxy - BORDERLVSPACINGY)))
    {
        struct Layer *lay = msg->gpr_GInfo->gi_Layer;

        updating = (lay->Flags & LAYERUPDATING) != 0;

        if (updating) EndUpdate(lay, FALSE);
        oldclip = InstallClipRegion(lay, clip);
        if (updating) BeginUpdate(lay);
    }

    if (msg->gpr_Redraw == GREDRAW_REDRAW)
    {
        renderallitems(cl, o, msg->gpr_RPort);

    } /* if (msg->gpr_Redraw == GREDRAW_REDRAW) */
    else if (msg->gpr_Redraw == GREDRAW_UPDATE)
    {
        if (data->rendersingleitem == -1)
        {
            LONG abs_scroll = (data->scroll >= 0) ? data->scroll : -data->scroll;

            if ((abs_scroll == 0) || (abs_scroll > data->visiblepixels / 2))
            {
                renderallitems(cl, o, msg->gpr_RPort);
            }
            else
            {
                struct Rectangle rect;
                WORD             scrollx1 = data->minx + BORDERLVSPACINGX;
                WORD             scrolly1 = data->miny + BORDERLVSPACINGY;
                WORD             scrollx2 = data->maxx - BORDERLVSPACINGX;
                WORD             scrolly2 = data->maxy - BORDERLVSPACINGY;
                BOOL             mustrefresh, update;

                ScrollRaster(msg->gpr_RPort, 0, data->scroll,
                             scrollx1, scrolly1, scrollx2, scrolly2);

                mustrefresh = (msg->gpr_GInfo->gi_Layer->Flags & LAYERREFRESH) != 0;

                rect.MinX = scrollx1;
                rect.MaxX = scrollx2;

                if (data->scroll >= 0)
                {
                    rect.MinY = scrolly2 - abs_scroll;
                    rect.MaxY = scrolly2;
                }
                else
                {
                    rect.MinY = scrolly1;
                    rect.MaxY = scrolly1 + abs_scroll;
                }

                data->renderrect = &rect;
                renderallitems(cl, o, msg->gpr_RPort);
                data->renderrect = NULL;

                /* the LAYERUPDATING check should not be necessary,
                   as then we should always have a GREDRAW_REDRAW,
                   while here we are in GREDRAW_UPDATE. But just
                   to be sure ... */

                if (mustrefresh && !(msg->gpr_GInfo->gi_Layer->Flags & LAYERUPDATING))
                {
                    if(!(update = BeginUpdate(msg->gpr_GInfo->gi_Layer)))
                    {
                        EndUpdate(msg->gpr_GInfo->gi_Layer, FALSE);
                    }

                    renderallitems(cl, o, msg->gpr_RPort);

                    if(update) EndUpdate(msg->gpr_GInfo->gi_Layer, TRUE);
                }

            }
        }
        else
        {
            if (data->rendersingleitem >= data->top)
            {
                struct Node *node = findnode(cl, o, data->rendersingleitem);

                renderitem(cl, o, node, data->rendersingleitem - data->top, msg->gpr_RPort);
            }
        }

        data->scroll = 0;
        data->rendersingleitem = -1;

    } /* if (msg->gpr_Redraw == GREDRAW_UPDATE) */

    if (clip)
    {
        struct Layer *lay = msg->gpr_GInfo->gi_Layer;

        if (updating) EndUpdate(lay, FALSE);
        InstallClipRegion(lay, oldclip);
        if (updating) BeginUpdate(lay);

        DisposeRegion(clip);
    }

    return retval;
}

/***********************************************************************************/
