/*
    Copyright (C) 2026-2027, The AROS Development Team. All rights reserved.

    Desc: Scroller gadget class implementation
*/
#define DEBUG 0

#include <proto/exec.h>
#include <proto/intuition.h>
#include <proto/utility.h>
#include <proto/graphics.h>
#include <proto/alib.h>

#include <intuition/intuition.h>
#include <intuition/classes.h>
#include <intuition/classusr.h>
#include <intuition/cghooks.h>
#include <intuition/gadgetclass.h>
#include <intuition/imageclass.h>
#include <gadgets/scroller.h>
#include <utility/tagitem.h>

#include <string.h>

#include "scroller_intern.h"

#define ScrollerBase ((struct Library *)(cl->cl_UserData))

/* ======================================================================== */

static IPTR prop_get(Class *cl, Object *o, ULONG attr)
{
    IPTR value = 0;
    struct opGet get = { OM_GET, attr, &value };

    DoSuperMethodA(cl, o, (Msg)&get);
    return value;
}

/*
 * propgclass draws and moves the knob, so it holds the range. Pass it the
 * SCROLLER_ attributes under the names it knows.
 *
 * Returns the number of attributes in prop, which has room for four and the
 * end of the list.
 */
static ULONG scroller_set(struct ScrollerData *data, struct TagItem *taglist,
    struct TagItem *prop)
{
    struct TagItem *tag;
    IPTR value[4];
    BOOL given[4] = { FALSE, FALSE, FALSE, FALSE };
    static const Tag names[4] = { PGA_Freedom, PGA_Total, PGA_Visible, PGA_Top };
    ULONG i, n = 0;

    while ((tag = NextTagItem(&taglist)) != NULL)
    {
        switch (tag->ti_Tag)
        {
        case SCROLLER_Orientation:
            value[0] = (tag->ti_Data & SORIENT_HORIZ) ? FREEHORIZ : FREEVERT;
            given[0] = TRUE;
            break;

        case SCROLLER_Total:
            value[1] = tag->ti_Data;
            given[1] = TRUE;
            break;

        case SCROLLER_Visible:
            value[2] = tag->ti_Data;
            given[2] = TRUE;
            break;

        case SCROLLER_Top:
            /* a player that shows its position here must not pull the knob
             * out of the user's hand */
            value[3] = tag->ti_Data;
            given[3] = !data->dragging;
            break;

        case SCROLLER_Arrows:
            data->arrows = (BOOL)tag->ti_Data;
            break;

        case SCROLLER_ArrowDelta:
            data->arrowdelta = (ULONG)tag->ti_Data;
            break;
        }
    }

    for (i = 0; i < 4; i++)
    {
        if (given[i])
        {
            prop[n].ti_Tag  = names[i];
            prop[n].ti_Data = value[i];
            n++;
        }
    }
    prop[n].ti_Tag  = TAG_DONE;
    prop[n].ti_Data = 0;

    return n;
}

/* propgclass tells the target about PGA_Top; send SCROLLER_Top as well */
static void scroller_notify(Class *cl, Object *o, struct GadgetInfo *gi, BOOL final)
{
    struct ScrollerData *data = INST_DATA(cl, o);
    ULONG top = prop_get(cl, o, PGA_Top);

    if (final || top != data->notified)
    {
        struct TagItem attrs[] =
        {
            { SCROLLER_Top, top             },
            { GA_ID,        G(o)->GadgetID  },
            { TAG_DONE,     0               }
        };
        struct opUpdate notify =
        {
            OM_NOTIFY, attrs, gi, final ? 0 : OPUF_INTERIM
        };

        data->notified = top;
        DoSuperMethodA(cl, o, (Msg)&notify);
    }
}

/* ======================================================================== */

IPTR Scroller__OM_NEW(Class *cl, Object *o, struct opSet *msg)
{
    IPTR retval;
    struct TagItem prop[5];

    D(bug("[Scroller] OM_NEW: enter\n"));

    retval = DoSuperMethodA(cl, o, (Msg)msg);
    D(bug("[Scroller] OM_NEW: obj=%p\n", (void *)retval));
    if (!retval)
        return (IPTR)0;

    o = (Object *)retval;

    struct ScrollerData *data = INST_DATA(cl, o);
    memset(data, 0, sizeof(struct ScrollerData));

    /* propgclass starts with a vertical knob that fills the gadget */
    data->arrows      = TRUE;
    data->arrowdelta  = 1;

    if (scroller_set(data, msg->ops_AttrList, prop))
    {
        struct opSet set = { OM_SET, prop, NULL };

        DoSuperMethodA(cl, o, (Msg)&set);
    }
    data->notified = prop_get(cl, o, PGA_Top);

    return retval;
}

/* ======================================================================== */

IPTR Scroller__OM_DISPOSE(Class *cl, Object *o, Msg msg)
{
    D(bug("[Scroller] OM_DISPOSE: obj=%p\n", (void *)o));

    return DoSuperMethodA(cl, o, msg);
}

/* ======================================================================== */

IPTR Scroller__OM_SET(Class *cl, Object *o, struct opSet *msg)
{
    IPTR retval;
    struct TagItem prop[5];
    ULONG n;

    D(bug("[Scroller] OM_SET: obj=%p\n", (void *)o));

    if ((n = scroller_set(INST_DATA(cl, o), msg->ops_AttrList, prop)) > 0)
    {
        /* OM_UPDATE comes here too, with flags after the common part */
        struct opUpdate set;

        set.MethodID     = msg->MethodID;
        set.opu_AttrList = prop;
        set.opu_GInfo    = msg->ops_GInfo;
        set.opu_Flags    = msg->MethodID == OM_UPDATE ? ((struct opUpdate *)msg)->opu_Flags : 0;

        /* one call, so that the gadget is only drawn once */
        prop[n].ti_Tag  = TAG_MORE;
        prop[n].ti_Data = (IPTR)msg->ops_AttrList;

        retval = DoSuperMethodA(cl, o, (Msg)&set);
    }
    else
        retval = DoSuperMethodA(cl, o, (Msg)msg);

    /* propgclass leaves the drawing to a subclass, and programs do not look
     * at the result of SetGadgetAttrs() */
    if (retval && msg->ops_GInfo && OCLASS(o) == cl)
    {
        struct RastPort *rp = ObtainGIRPort(msg->ops_GInfo);

        if (rp)
        {
            DoMethod(o, GM_RENDER, (IPTR)msg->ops_GInfo, (IPTR)rp, GREDRAW_REDRAW);
            ReleaseGIRPort(rp);
            retval = 0;
        }
    }

    return retval;
}

/* ======================================================================== */

IPTR Scroller__OM_GET(Class *cl, Object *o, struct opGet *msg)
{
    struct ScrollerData *data = INST_DATA(cl, o);

    switch (msg->opg_AttrID)
    {
    case SCROLLER_Total:
        *msg->opg_Storage = prop_get(cl, o, PGA_Total);
        return (IPTR)TRUE;

    case SCROLLER_Visible:
        *msg->opg_Storage = prop_get(cl, o, PGA_Visible);
        return (IPTR)TRUE;

    case SCROLLER_Top:
        *msg->opg_Storage = prop_get(cl, o, PGA_Top);
        return (IPTR)TRUE;

    case SCROLLER_Orientation:
        *msg->opg_Storage = prop_get(cl, o, PGA_Freedom);
        return (IPTR)TRUE;

    case SCROLLER_Arrows:
        *msg->opg_Storage = (IPTR)data->arrows;
        return (IPTR)TRUE;

    case SCROLLER_ArrowDelta:
        *msg->opg_Storage = (IPTR)data->arrowdelta;
        return (IPTR)TRUE;
    }

    return DoSuperMethodA(cl, o, (Msg)msg);
}

/* ======================================================================== */

IPTR Scroller__GM_RENDER(Class *cl, Object *o, struct gpRender *msg)
{
    D(bug("[Scroller] GM_RENDER: obj=%p redraw=%ld\n", (void *)o, msg->gpr_Redraw));

    IPTR retval;
    struct ScrollerData *data = INST_DATA(cl, o);
    struct RastPort *rp = msg->gpr_RPort;
    struct GadgetInfo *gi = msg->gpr_GInfo;

    /* Let PROPGCLASS handle the proportional knob rendering */
    retval = DoSuperMethodA(cl, o, (Msg)msg);

    if (data->arrows && rp && gi)
    {
        WORD x = G(o)->LeftEdge;
        WORD y = G(o)->TopEdge;
        WORD w = G(o)->Width;
        WORD h = G(o)->Height;

        /*
         * Draw thin frames at each end to indicate arrow button regions.
         * A full implementation would render proper arrow imagery here.
         */
        SetAPen(rp, gi->gi_DrInfo ? gi->gi_DrInfo->dri_Pens[SHINEPEN] : 2);

        if (prop_get(cl, o, PGA_Freedom) == FREEVERT)
        {
            /* Top arrow region frame */
            Move(rp, x, y);
            Draw(rp, x + w - 1, y);
            Draw(rp, x + w - 1, y + w - 1);
            Draw(rp, x, y + w - 1);
            Draw(rp, x, y);

            /* Bottom arrow region frame */
            Move(rp, x, y + h - w);
            Draw(rp, x + w - 1, y + h - w);
            Draw(rp, x + w - 1, y + h - 1);
            Draw(rp, x, y + h - 1);
            Draw(rp, x, y + h - w);
        }
        else
        {
            /* Left arrow region frame */
            Move(rp, x, y);
            Draw(rp, x + h - 1, y);
            Draw(rp, x + h - 1, y + h - 1);
            Draw(rp, x, y + h - 1);
            Draw(rp, x, y);

            /* Right arrow region frame */
            Move(rp, x + w - h, y);
            Draw(rp, x + w - 1, y);
            Draw(rp, x + w - 1, y + h - 1);
            Draw(rp, x + w - h, y + h - 1);
            Draw(rp, x + w - h, y);
        }
    }

    return retval;
}

/* ======================================================================== */

IPTR Scroller__GM_GOACTIVE(Class *cl, Object *o, struct gpInput *msg)
{
    IPTR retval = DoSuperMethodA(cl, o, (Msg)msg);

    ((struct ScrollerData *)INST_DATA(cl, o))->dragging = (retval == GMR_MEACTIVE);

    /* a click beside the knob moves it at once and ends the input */
    if (msg->gpi_IEvent)
        scroller_notify(cl, o, msg->gpi_GInfo, retval != GMR_MEACTIVE);

    return retval;
}

/* ======================================================================== */

IPTR Scroller__GM_HANDLEINPUT(Class *cl, Object *o, struct gpInput *msg)
{
    IPTR retval = DoSuperMethodA(cl, o, (Msg)msg);

    scroller_notify(cl, o, msg->gpi_GInfo, retval != GMR_MEACTIVE);

    return retval;
}

/* ======================================================================== */

IPTR Scroller__GM_GOINACTIVE(Class *cl, Object *o, struct gpGoInactive *msg)
{
    IPTR retval = DoSuperMethodA(cl, o, (Msg)msg);

    ((struct ScrollerData *)INST_DATA(cl, o))->dragging = FALSE;
    if (msg->gpgi_Abort == 1)
        scroller_notify(cl, o, msg->gpgi_GInfo, TRUE);

    return retval;
}
