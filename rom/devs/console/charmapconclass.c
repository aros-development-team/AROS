/*
    Copyright (C) 1995-2026, The AROS Development Team. All rights reserved.

    Desc: Code for CONU_CHARMAP console units.
*/

#define SDEBUG 0
//#define DEBUG 1
#define DEBUG 0
#include <aros/debug.h>

#include <proto/utility.h>
#include <proto/graphics.h>
#include <proto/intuition.h>
#include <proto/alib.h>

#include <exec/ports.h>
#include <intuition/intuition.h>
#include <intuition/imageclass.h>
#include <intuition/gadgetclass.h>
#include <intuition/sghooks.h>
#include <libraries/gadtools.h>
#include <graphics/rastport.h>
#include <aros/asmcall.h>

#include <string.h>
#include <stdlib.h>

#include "console_gcc.h"
#include "consoleif.h"

#include "charmap.h"

#undef ConsoleDevice
#define ConsoleDevice ((struct ConsoleBase *)cl->cl_UserData)

#define PROP_FLAGS \
        AUTOKNOB | FREEVERT | PROPNEWLOOK | PROPBORDERLESS

#define CODE_COPY       'C'
#define CODE_PASTE      'V'

extern const STRPTR CONCLIP_PORTNAME;

struct MyEditHookMsg
{
    struct Message msg;
    struct SGWork *sgw;
    WORD code;
};

struct Scroll
{
    struct Gadget scroller;     /* proportionnal gadget */
    struct Gadget down;         /* down gadget */
    struct Gadget up;           /* up gadget */
    struct PropInfo pinfo;      /* PropInfo for scroller */
    struct Image simage;        /* image for scroller */
    struct Image *upimage;      /* Boopsi image for up arrow */
    struct Image *downimage;    /* ditto for down arrow */
};

// FIXME: Abstract out the non-GUI aspects
struct charmapcondata
{
    /* Start of the scrollback buffer */
    struct charmap_line *top_of_scrollback;
    /* The line currently displayed at the top of the screen */
    struct charmap_line *top_of_window;
    /* Saved position for the top of the screen at the end of
       the buffer; where the buffer is reset to if there is
       output while scrolling */
    struct charmap_line *saved_top_of_window;
    ULONG saved_scrollback_pos;

    ULONG scrollback_size;      /* Total size of the scrollback buffer */
    ULONG scrollback_pos;       /* Position of the top of the window */

    ULONG scrollback_max;       /* Maximum number of lines in scrollback
                                   buffer on top of CHAR_YMAX(o) */

    BOOL unrendered;            /* Unrendered cursor while scrolled back? */

    /* FIXME: Belongs in snipmap class */
    /* Current selection */
    LONG select_x_min;
    LONG select_y_min;
    struct charmap_line *select_line_min;
    LONG select_x_max;
    LONG select_y_max;
    struct charmap_line *select_line_max;
    BOOL active_selection;      /* If true, mouse move will affect the selection */
    BOOL ignore_drag;


    UBYTE boopsigad;            /* Type of right prop gadget of window */
    struct Scroll *prop;

    /* Active gadget */
    APTR activeGad;

    /* Libraries */
    struct Library *ccd_GfxBase;
};

static VOID charmapcon_clear_selection(Class *cl, Object *o);


#ifdef GfxBase
#undef GfxBase
#endif
//#define GfxBase (((struct charmapcondata *)INST_DATA(cl, o))->ccd_GfxBase)

static VOID charmapcon_refresh(Class *cl, Object *o, LONG off);
static VOID charmap_swap_line_contents(struct charmap_line *a,
    struct charmap_line *b);

/* Create a system image using the supplied screen draw information.
 * Return the new object, or NULL; the caller owns the returned object. */
static struct Image *charmapcon_sysimage(Class *cl, struct DrawInfo *di,
    ULONG which)
{
    return (struct Image *)NewObject(NULL, "sysiclass",
        SYSIA_Which, which, SYSIA_DrawInfo, (IPTR) di, TAG_END);
}

/* Create and attach the scrollback controls for the console window.
 * Backdrop windows use a single BOOPSI gadget; normal windows use a
 * proportional gadget and two arrows. Allocation failures return without
 * attaching the requested complete control set. */
static VOID charmapcon_add_prop(Class *cl, Object *o)
{
    struct charmapcondata *data = INST_DATA(cl, o);
    struct Scroll *pg;
    struct Image *dummy;
    struct Window *win = CU(o)->cu_Window;

    UWORD height, size_width, size_height;

    /* If the window is a backdrop'ed one, use a simplified BOOPSI propgadget
     * because the next propgadget aspect depends on window activated state */
    if (win->Flags & WFLG_BACKDROP)
    {
        /* Yes this is actually a (struct Gadget *)... */
        if ((data->prop = pg =
                (struct Scroll *)NewObject(NULL, "propgclass", GA_Top, 0,
                    GA_Left, win->Width - 10, GA_Width, 10, GA_Height,
                    win->Height, GA_RelVerify, TRUE, GA_FollowMouse, TRUE,
                    GA_Immediate, TRUE, PGA_VertPot, MAXPOT, PGA_VertBody,
                    MAXBODY, PGA_Freedom, FREEVERT, PGA_NewLook, TRUE,
                    TAG_END)))
        {
            /* And finally, add it to the window */
            AddGList(win, (struct Gadget *)pg, 0, 1, NULL);
            RefreshGList((struct Gadget *)pg, win, NULL, 1);
        }

        data->boopsigad = TRUE;
        return;
    }
    data->boopsigad = FALSE;

    /* Get memory */
    if ((data->prop = pg =
            (void *)AllocMem(sizeof(*pg), MEMF_PUBLIC | MEMF_CLEAR)))
    {
        /* Fill in the fields that do not depend on the window. Everything
         * else starts as zero. */
        pg->scroller.Flags = GFLG_RELRIGHT | GFLG_RELHEIGHT;
        pg->scroller.Activation = GACT_RIGHTBORDER | GACT_FOLLOWMOUSE |
            GACT_IMMEDIATE | GACT_RELVERIFY;
        pg->scroller.GadgetType = GTYP_PROPGADGET;

        pg->down.Flags = pg->up.Flags = GFLG_RELRIGHT | GFLG_RELBOTTOM |
            GFLG_GADGHIMAGE | GFLG_GADGIMAGE;
        pg->down.Activation = pg->up.Activation =
            GACT_RIGHTBORDER | GACT_RELVERIFY | GACT_IMMEDIATE;
        pg->down.GadgetType = pg->up.GadgetType = GTYP_BOOLGADGET;
        pg->down.GadgetID = 1;
        pg->up.GadgetID = 2;

        pg->pinfo.Flags = PROP_FLAGS;
        pg->pinfo.HorizPot = pg->pinfo.VertPot = MAXPOT;
        pg->pinfo.HorizBody = pg->pinfo.VertBody = MAXBODY;

        struct DrawInfo *di;

        di = (void *)GetScreenDrawInfo(win->WScreen);

        /* We need to get size-gadget height, to adjust properly arrows */
        if ((dummy = charmapcon_sysimage(cl, di, SIZEIMAGE)))
        {
            size_width = dummy->Width;  /* width of up/down-gadgets */
            size_height = dummy->Height;        /* bottom offset */

            /* We don't need the image anymore */
            DisposeObject(dummy);

            /* Get the boopsi image of the up and down arrow */
            if ((pg->upimage = charmapcon_sysimage(cl, di, UPIMAGE)))
            {
                pg->up.GadgetRender = pg->up.SelectRender =
                    (APTR) pg->upimage;
                height = pg->upimage->Height;

                if ((pg->downimage =
                        charmapcon_sysimage(cl, di, DOWNIMAGE)))
                {
                    struct Gadget *G = (void *)pg;
                    WORD hoffset = size_width / 4;

                    pg->down.GadgetRender = pg->down.SelectRender =
                        (APTR) pg->downimage;

                    /* Release drawinfo */
                    FreeScreenDrawInfo(win->WScreen, di);

                    /* Now init all sizes/positions relative to window's
                     * borders */
                    G->Height =
                        -(win->BorderTop + size_height + 2 * height + 2);
                    G->TopEdge = win->BorderTop + 1;
                    G->Width = size_width - hoffset * 2 + 2;
                    G->LeftEdge = -(size_width - hoffset);
                    G++;
                    pg->up.LeftEdge = G->LeftEdge = -(size_width - 1);
                    G->Width = pg->up.Width = size_width;
                    G->Height = pg->up.Height = height;
                    G->TopEdge = -(size_height + height - 1);
                    pg->up.TopEdge = G->TopEdge - height;

                    /* Other fields */
                    pg->scroller.GadgetRender = (APTR) &pg->simage;
                    pg->scroller.SpecialInfo = (APTR) &pg->pinfo;

                    /* Link gadgets */
                    pg->scroller.NextGadget = &pg->up;
                    pg->up.NextGadget = &pg->down;

                    /* And finally, add them to the window */
                    AddGList(win, &pg->scroller, 0, 3, NULL);
                    RefreshGList(&pg->scroller, win, NULL, 3);

                    return;
                }
                DisposeObject(pg->upimage);
            }
        }
        FreeMem(pg, sizeof(*pg));
        FreeScreenDrawInfo(win->WScreen, di);
    }
    return;
}

/* Update the scrollback gadget from the current row count and position.
 * Does nothing when no scrollback gadget is installed. */
static VOID charmapcon_adj_prop(Class *cl, Object *o)
{
    struct charmapcondata *data = INST_DATA(cl, o);
    struct Window *w = CU(o)->cu_Window;
    ULONG VertBody, VertPot;

    if (!data->prop)
        return;

    ULONG hidden =
        data->scrollback_size >
        CHAR_YMAX(o) ? data->scrollback_size - CHAR_YMAX(o) - 1 : 0;

    if (hidden > 0)
    {
        VertPot = (data->scrollback_pos) * MAXPOT / hidden;
        VertBody = CHAR_YMAX(o) * MAXBODY / data->scrollback_size;
    }
    else
    {
        VertPot = 0;
        VertBody = MAXBODY;
    }

    if (VertPot > MAXPOT)
    {
        VertPot = MAXPOT;
        D(bug("VERTPOT SET TOO HIGH. Adjusted\n"));
    }

    NewModifyProp((struct Gadget *)&(data->prop->scroller), w, NULL,
        ((struct PropInfo *)data->prop->scroller.SpecialInfo)->Flags,
        MAXPOT, VertPot, MAXBODY, VertBody, 1);
}

/* Detach and dispose the scrollback gadgets and their owned images.
 * Clear activeGad before disposal; no action is needed for a NULL prop. */
void charmapcon_free_prop(Class *cl, Object *o)
{
    struct charmapcondata *data = INST_DATA(cl, o);
    struct Window *win = CU(o)->cu_Window;

    if (data->prop)
    {
        /* Timer events repeat activeGad while a scroll gadget is held.  Do
         * not leave it pointing into the block we are about to free. */
        data->activeGad = NULL;

        if (win)
        {
            if (data->boopsigad)
                RemoveGadget(win, (struct Gadget *)data->prop);
            else
                RemoveGList(win, &data->prop->scroller, 3);
        }
        if (data->boopsigad)
            DisposeObject(data->prop);
        else
        {
            /* Free elements */
            DisposeObject(data->prop->upimage);
            DisposeObject(data->prop->downimage);

            /* Free struct */
            FreeMem(data->prop, sizeof(*data->prop));
        }
        data->prop = NULL;
    }
}



/***********  CharMapCon::New()  **********************/

/* Create the superclass object, then initialize the private scrollback state.
 * Keep the graphics library open for the object lifetime. Return NULL if
 * the graphics library or superclass object could not be obtained. */
static Object *charmapcon_new(Class *cl, Object *o, struct opSet *msg)
{
    EnterFunc(bug("CharMapCon::New()\n"));
    APTR newGfxBase = TaggedOpenLibrary(TAGGEDOPEN_GRAPHICS);
    if (newGfxBase == NULL)
        return NULL;

    o = (Object *) Console_Super(cl, o, (Msg) msg);
    if (o)
    {
        struct charmapcondata *data = INST_DATA(cl, o);

        /* Clear for checking inside dispose() whether stuff was allocated.
           Basically this is bug-prevention.
         */
        SetMem(data, 0, sizeof(struct charmapcondata));

        data->scrollback_max = 1000;    /* FIXME: Don't hardcode it */
        data->ccd_GfxBase = newGfxBase;
        charmapcon_add_prop(cl, o);

        ReturnPtr("CharMapCon::New", Object *, o);
    }

    CloseLibrary(newGfxBase);
    ReturnPtr("CharMapCon::New", Object *, NULL);

}

/***********  CharMapCon::Dispose()  **************************/

/* Release the stored rows, scrollback controls and graphics library,
 * then dispose the superclass object. */
static VOID charmapcon_dispose(Class *cl, Object *o, Msg msg)
{
    struct charmapcondata *data = INST_DATA(cl, o);

    charmap_dispose_lines(data->top_of_scrollback);
    charmapcon_free_prop(cl, o);

    CloseLibrary(data->ccd_GfxBase);

    Console_Super(cl, o, msg);
}

/*********  CharMapCon::DoCommand()  ****************************/

/* Find the row at ycp relative to the displayed top, creating missing rows.
 * Return NULL on allocation failure; earlier successful allocations remain.
 * Trim old history when possible and adjust matching selection endpoints. */
static struct charmap_line *charmapcon_find_line(Class *cl, Object *o,
    ULONG ycp)
{
    struct charmapcondata *data = INST_DATA(cl, o);

    // Find the line. This is inefficient but the number of lines on screen
    // should never be very high.
    // FIXME: Optimizing the case of appending to the end (e.g. know what line
    // is on the last line of the buffer).

    struct charmap_line *line = data->top_of_window;
    if (!line)
    {
        D(bug("Initializing charmap\n"));
        line = charmap_newline(0, 0);
        if (!line)
            return NULL;

        data->top_of_window = data->top_of_scrollback = line;
        data->scrollback_size = 1;
    }

    D(bug("Finding line %ld\n", ycp));
    while (ycp > 0)
    {
        if (!line->next)
        {
            if (!charmap_newline(0, line))
                return NULL;
            data->scrollback_size += 1;
        }
        line = line->next;
        ycp -= 1;
    }

    while (data->scrollback_size > data->scrollback_max + CHAR_YMAX(o) &&
        data->top_of_window != data->top_of_scrollback)
    {
        data->scrollback_size -= 1;
        data->scrollback_pos -= 1;

        /* FIXME: Needs testing... */
        if (data->select_line_max == data->select_line_min &&
            data->select_line_min == data->top_of_scrollback)
        {
            /* The entire selection has scrolled out, but we keep it in case
               it is still active
             */
            data->select_line_min = data->select_line_min->next;
            data->select_line_max = data->select_line_min;
            data->select_x_min = 0;
            data->select_x_max = 0;
            data->select_y_min += 1;
            data->select_y_max += 1;
        }
        else if (data->top_of_scrollback == data->select_line_min)
        {
            data->select_line_min = data->select_line_min->next;
            data->select_y_min += 1;
            data->select_x_min = 0;
        }
        else if (data->top_of_scrollback == data->select_line_max)
        {
            /* "Reversed" selection */
            data->select_line_max = data->select_line_max->next;
            data->select_y_max += 1;
            data->select_x_max = 0;
        }

        data->top_of_scrollback =
            charmap_dispose_line(data->top_of_scrollback);
    }

    return line;
}

/* Set the current foreground, background and style in an allocated cell range.
 * The caller must provide a range within the row capacity. */
static VOID charmap_set_attrs(Class *cl, Object *o,
    struct charmap_line *line, ULONG x, ULONG len)
{
    SetMem(line->fgpen + x, CU(o)->cu_FgPen, len);
    SetMem(line->bgpen + x, CU(o)->cu_BgPen, len);
    SetMem(line->flags + x, CU(o)->cu_TxFlags, len);
}

/* Fill an allocated cell range with spaces and the current pens and style.
 * Does not change the stored extents; the caller manages those. */
static VOID charmap_blank(Class *cl, Object *o,
    struct charmap_line *line, ULONG x, ULONG len)
{
    charmap_set_attrs(cl, o, line, x, len);
    SetMem(line->text + x, ' ', len);
}

/* Move an allocated range across all cell planes. Ranges may overlap.
 * The caller must ensure source and destination fit in the allocation. */
static VOID charmap_move_cells(struct charmap_line *line, ULONG to,
    ULONG from, ULONG len)
{
    LONG i;

    for (i = 0; i < CHARMAP_PLANES; i++)
        memmove(line->plane[i] + to, line->plane[i] + from, len);
}

/* Store a text run at the supplied cell coordinates and extend the extents.
 * Fill a gap beyond the former stored raster with spaces. If row lookup or
 * growth fails, return without storing the run; no drawing is done here. */
static VOID charmap_ascii(Class *cl, Object *o, ULONG xcp, ULONG ycp,
    char *str, ULONG len)
{
    struct charmap_line *line = charmapcon_find_line(cl, o, ycp);
    if (!line)
        return;

    ULONG oldsize = line->render_size;
    ULONG newsize = xcp + len;

    /* Extending within the existing allocation needs no clearing here: all
     * newly exposed cells are initialized below, including any gap between
     * the old end and xcp.  Avoid four SetMem() calls for every appended
     * character. */
    if (line->render_size < newsize)
    {
        if (newsize <= line->capacity)
            line->render_size = newsize;
        else
            charmap_resize(ConsoleDevice, line, newsize);

        if (line->render_size < newsize)
            return;
    }
    if (line->size < newsize)
        line->size = newsize;

    /* A console's interactive hot path is a one-character write.  Direct
     * stores avoid four library calls for four bytes. */
    if (len == 1)
    {
        line->fgpen[xcp] = CU(o)->cu_FgPen;
        line->bgpen[xcp] = CU(o)->cu_BgPen;
        line->flags[xcp] = CU(o)->cu_TxFlags;
        line->text[xcp] = str[0];
    }
    else
    {
        charmap_set_attrs(cl, o, line, xcp, len);
        memcpy(line->text + xcp, str, len);
    }

    // If cursor output is moved further right on the screen than
    // the last output, we need to fill the line
    if (oldsize < xcp)
        charmap_blank(cl, o, line, oldsize, xcp - oldsize);
}

/* Move the viewport towards later rows, creating rows if required.
 * Update scrollback and selection positions; stop on allocation failure.
 * Trim excess history when possible. */
static VOID charmap_scroll_up(Class *cl, Object *o, ULONG y)
{
    struct charmapcondata *data = INST_DATA(cl, o);

    if (!data->top_of_window)
        return;

    while (y--)
    {
        if (!data->top_of_window->next)
        {
            if (!charmap_newline(0, data->top_of_window))
                break;
            data->scrollback_size += 1;
        }
        data->top_of_window = data->top_of_window->next;
        data->scrollback_pos += 1;
        data->select_y_max -= 1;
        data->select_y_min -= 1;
    }

    if (data->scrollback_size - CHAR_YMAX(o) - 1 <= data->scrollback_pos &&
        data->unrendered)
    {
        Console_RenderCursor(o);
        data->unrendered = 0;
    }

    while (data->scrollback_size > data->scrollback_max + CHAR_YMAX(o) &&
        data->top_of_window != data->top_of_scrollback)
    {
        data->scrollback_size -= 1;
        data->scrollback_pos -= 1;
        data->top_of_scrollback =
            charmap_dispose_line(data->top_of_scrollback);
    }
}

/* Move the viewport towards existing earlier rows, stopping at the first.
 * Save the live viewport and hide the cursor when first entering history. */
static VOID charmap_scroll_down(Class *cl, Object *o, ULONG y)
{
    // FIXME: Need to adjust cursor position or reset to bottom when editing.
    struct charmapcondata *data = INST_DATA(cl, o);
    if (!data->unrendered)
    {
        Console_UnRenderCursor(o);
        data->unrendered = 1;
        data->saved_scrollback_pos = data->scrollback_pos;
        data->saved_top_of_window = data->top_of_window;

        // FIXME: Select position.
    }
    if (data->top_of_window)
    {
        while (y-- && data->top_of_window->prev)
        {
            data->top_of_window = data->top_of_window->prev;
            data->scrollback_pos -= 1;
            data->select_y_max += 1;
            data->select_y_min += 1;
        }
    }
}

/* Navigate to the requested scrollback position using the row helpers.
 * Refresh the whole viewport for large moves, otherwise scroll the raster
 * and refresh the exposed rows. The actual movement may be shorter. */
static VOID charmapcon_scroll_to(Class *cl, Object *o, ULONG y)
{
    struct charmapcondata *data = INST_DATA(cl, o);
    struct Library *GfxBase = data->ccd_GfxBase;
    struct Window *w = CU(o)->cu_Window;
    struct RastPort *rp = w->RPort;
    LONG off = data->scrollback_pos - y;
    LONG old_pos = data->scrollback_pos;

    if (off == 0)
        return;

    Console_UnRenderCursor(o);

    if (off > 0)
        charmap_scroll_down(cl, o, off);
    else
        charmap_scroll_up(cl, o, -off);

    /* Correct offset to account for the fact we might reach the
     * top or bottom of the buffer:
     */
    off = old_pos - data->scrollback_pos;

    /* A whole screenful? If so we have no choice but a full refresh
     * (though we could double buffer... Not sure that's worth the
     * memory cost)
     */
    if (abs(off) > CHAR_YMAX(o))
    {
        charmapcon_refresh(cl, o, 0);
        Console_RenderCursor(o);
        return;
    }

    /* Avoid a full refresh by scrolling the rastport.
     * Use "standard" background to reduce flicker
     */
    SetBPen(rp, CU(o)->cu_BgPen);
    if (off > 0)
    {
        ScrollRaster(rp,
            0,
            -YRSIZE * off,
            GFX_XMIN(o), GFX_YMIN(o), GFX_XMAX(o), GFX_YMAX(o));
    }
    else
    {
        ScrollRaster(rp,
            0,
            -YRSIZE * off,
            GFX_XMIN(o), GFX_YMIN(o), GFX_XMAX(o), GFX_YMAX(o));

    }

    /* Partial refresh */
    charmapcon_refresh(cl, o, off);

    Console_RenderCursor(o);
}


/* Delete stored cells within the visible width, retaining hidden columns.
 * Move the remaining visible cells, then shrink or blank the vacated tail.
 * Update the logical extent without discarding retained erased raster. */
static VOID charmap_delete_chars(Class *cl, Object *o, ULONG x, ULONG y,
    ULONG count)
{
    struct charmap_line *line = charmapcon_find_line(cl, o, y);
    ULONG end = CHAR_XMAX(o) + 1;
    ULONG visible, remaining;
    BOOL has_erased_tail;

    if (!line || x >= line->render_size || x >= end || count == 0)
        return;

    has_erased_tail = line->size < line->render_size;
    visible = MIN(line->render_size, end);
    count = MIN(count, visible - x);
    remaining = visible - x - count;
    if (remaining)
        charmap_move_cells(line, x, x + count, remaining);

    if (!has_erased_tail && line->render_size <= end)
        charmap_resize(ConsoleDevice, line, visible - count);
    else
    {
        charmap_blank(cl, o, line, visible - count, count);
        SetMem(line->flags + visible - count, 0, count);
        if (line->size <= end && x < line->size)
            line->size -= MIN(count, line->size - x);
    }
}

/* Insert spaces into the stored visible row. Preserve hidden columns and
 * discard visible cells pushed past the right edge. If growth fails, leave
 * the row unchanged. Keep both text and raster extents consistent. */
static VOID charmap_insert_chars(Class *cl, Object *o, ULONG x, ULONG y,
    ULONG count)
{
    struct charmap_line *line = charmapcon_find_line(cl, o, y);
    ULONG end = CHAR_XMAX(o) + 1;
    ULONG oldsize, newsize, tail;

    if (!line || x >= line->render_size || x >= end || count == 0)
        return;

    oldsize = line->render_size;
    count = MIN(count, end - x);
    newsize = MAX(oldsize, MIN(oldsize + count, end));
    if (newsize != oldsize)
    {
        charmap_resize(ConsoleDevice, line, newsize);
        if (line->render_size != newsize)
            return;
    }
    if (x < line->size && line->size < end)
        line->size = MIN(line->size + count, end);

    tail = MIN(oldsize, end - count) - x;
    if (tail)
        charmap_move_cells(line, x + count, x, tail);
    charmap_blank(cl, o, line, x, count);
    SetMem(line->flags + x, 0, count);
}

/* Blank the stored part of the visible row from x, using the current pens.
 * Clear style flags; retain raster extent and any hidden suffix. Reduce
 * logical text extent only when no text lies beyond the visible edge.
 * No allocation is made by this helper. */
static VOID charmap_erase_row(Class *cl, Object *o,
    struct charmap_line *line, ULONG x)
{
    ULONG end = CHAR_XMAX(o) + 1;
    ULONG count;

    if (!line || x >= end || x >= line->render_size)
        return;

    /* Keep erased, previously stored cells for redraw, without making
     * the erased tail part of the selection text. Never allocate merely
     * to represent cells that have not yet been stored. */
    count = MIN(line->render_size, end) - x;
    charmap_blank(cl, o, line, x, count);
    SetMem(line->flags + x, 0, count);
    if (line->size <= end && x < line->size)
        line->size = x;
}

/* Clear the selection and update stored cells for cursor-to-end erase.
 * Line erase starts at the cursor. Display erase handles later visible rows;
 * the superclass dispatches the current-row erase separately. */
static VOID charmap_erase(Class *cl, Object *o, BOOL display)
{
    struct charmapcondata *data = INST_DATA(cl, o);
    struct charmap_line *line = data->top_of_window;
    ULONG y;

    charmapcon_clear_selection(cl, o);

    /* Erasing unused cells need not allocate new history rows. */
    for (y = 0; line && y < YCP; y++)
        line = line->next;

    if (!display)
        charmap_erase_row(cl, o, line, XCP);
    else
    {
        /* StdCon's display erase dispatches the current-row erase itself. */
        while (line && y < CHAR_YMAX(o))
        {
            line = line->next;
            y++;
            charmap_erase_row(cl, o, line, 0);
        }
    }
}

/* Release the cell allocations for rows from the displayed top onwards.
 * Keep the row nodes and preceding history; reset both stored extents. */
static VOID charmap_formfeed(Class *cl, Object *o)
{
    struct charmapcondata *data = INST_DATA(cl, o);
    struct charmap_line *line = data->top_of_window;

    while (line)
    {
        charmap_resize(ConsoleDevice, line, 0);
        line = line->next;
    }
}

/* Exchange both extents, capacity and all cell planes between two rows.
 * Keep the row links and node identities unchanged. */
static VOID charmap_swap_line_contents(struct charmap_line *a,
    struct charmap_line *b)
{
    ULONG size = a->size;
    ULONG render_size = a->render_size;
    ULONG capacity = a->capacity;
    char *text = a->text;
    BYTE *fgpen = a->fgpen;
    BYTE *bgpen = a->bgpen;
    BYTE *flags = a->flags;

    a->size = b->size;
    a->render_size = b->render_size;
    a->capacity = b->capacity;
    a->text = b->text;
    a->fgpen = b->fgpen;
    a->bgpen = b->bgpen;
    a->flags = b->flags;
    b->size = size;
    b->render_size = render_size;
    b->capacity = capacity;
    b->text = text;
    b->fgpen = fgpen;
    b->bgpen = bgpen;
    b->flags = flags;
}

/* Insert count blank lines at row 'first' (del == FALSE): the lines from
 * there on move down and the last ones are lost. Or delete count lines at
 * row 'first' (del == TRUE): the lines below move up and blank lines appear
 * at the bottom. The count is limited to the rows from 'first' on.
 *
 * Scrolling the terminal contents down is an insert at the first row. That
 * is distinct from charmap_scroll_down(), which navigates backwards through
 * the scrollback history and saves a viewport that the next output
 * restores. */
/* Insert or delete stored rows within the visible region starting at first.
 * Swap row contents and release the displaced tail or head cell allocation.
 * Return without shifting if the last visible row cannot be obtained. */
static VOID charmap_shift_lines(Class *cl, Object *o, ULONG count,
    ULONG first, BOOL del)
{
    ULONG y;

    count = MIN(count, CHAR_YMAX(o) - first + 1);
    if (!charmapcon_find_line(cl, o, CHAR_YMAX(o)))
        return;

    while (count--)
    {
        /* Carry the contents of one line from the bottom up to 'first', or
         * from 'first' down to the bottom, and empty it there */
        struct charmap_line *line =
            charmapcon_find_line(cl, o, del ? first : CHAR_YMAX(o));

        for (y = first; y < CHAR_YMAX(o); y++)
        {
            struct charmap_line *other = del ? line->next : line->prev;

            charmap_swap_line_contents(line, other);
            line = other;
        }
        charmap_resize(ConsoleDevice, line, 0);
    }
}

/* Restore the saved live viewport before processing output, then update
 * the CharMap model for supported commands and delegate drawing to the
 * superclass. Update the scrollback gadget when the position or size changes. */
static VOID charmapcon_docommand(Class *cl, Object *o,
    struct P_Console_DoCommand *msg)
{
    IPTR *params = msg->Params;
    struct charmapcondata *data = INST_DATA(cl, o);

    EnterFunc(bug
        ("CharMapCon::DoCommand(o=%p, cmd=%d, params=%p) x=%d, y=%d, ymax=%d\n",
            o, msg->Command, params, XCP, YCP, CHAR_YMAX(o)));

    // This is a bit of a hack: Set position to bottom in order to prevent
    // output while scrolled.

    ULONG old_scrollback_size = data->scrollback_size;
    ULONG old_scrollback_pos = data->scrollback_pos;

    if (data->unrendered)
    {
        data->unrendered = 0;
        data->scrollback_pos = data->saved_scrollback_pos;
        data->select_y_min += old_scrollback_pos - data->scrollback_pos;
        data->select_y_max += old_scrollback_pos - data->scrollback_pos;
        data->top_of_window = data->saved_top_of_window;
        charmapcon_refresh(cl, o, 0);
        Console_RenderCursor(o);
    }

    switch (msg->Command)
    {
    case C_ASCII:
        charmapcon_clear_selection(cl, o);
        charmap_ascii(cl, o, XCP, YCP, (char *)&params[0], 1);
        break;

    case C_ASCII_STRING:
        charmapcon_clear_selection(cl, o);
        charmap_ascii(cl, o, XCP, YCP, (char *)params[0], (int)params[1]);
        break;

    case C_FORMFEED:
        charmap_formfeed(cl, o);
        break;

    case C_ERASE_IN_LINE:
        charmap_erase(cl, o, FALSE);
        break;

    case C_ERASE_IN_DISPLAY:
        charmap_erase(cl, o, TRUE);
        break;

    case C_DELETE_CHAR:
        {
            IPTR count = params[0] ? params[0] : 1;
            IPTR max_count = CHAR_XMAX(o) - XCP + 1;

            if (count > max_count)
                count = max_count;

            charmap_delete_chars(cl, o, XCP, YCP, (ULONG) count);
        }
        break;

    case C_INSERT_CHAR:
        {
            IPTR count = params[0] ? params[0] : 1;
            IPTR max_count = CHAR_XMAX(o) - XCP + 1;

            if (count > max_count)
                count = max_count;

            charmap_insert_chars(cl, o, XCP, YCP, (ULONG) count);
        }
        break;

    case C_SCROLL_UP:
        {
            IPTR count = params[0];
            IPTR max_count = CHAR_YMAX(o) + 1;

            if (count > max_count)
                count = max_count;
            D(bug("C_SCROLL_UP area (%d, %d) to (%d, %d), %d\n",
                    GFX_XMIN(o), GFX_YMIN(o), GFX_XMAX(o), GFX_YMAX(o),
                    YRSIZE * (ULONG)count));
            charmap_scroll_up(cl, o, (ULONG)count);
            break;
        }

    case C_SCROLL_DOWN:
        {
            IPTR count = params[0];
            IPTR max_count = CHAR_YMAX(o) + 1;

            if (count > max_count)
                count = max_count;
            D(bug("C_SCROLL_DOWN area (%d, %d) to (%d, %d), %d\n",
                    GFX_XMIN(o), GFX_YMIN(o), GFX_XMAX(o), GFX_YMAX(o),
                    YRSIZE * (ULONG)count));
            charmap_shift_lines(cl, o, (ULONG)count, 0, FALSE);
            break;
        }

    case C_INSERT_LINE:
        {
            IPTR count = params[0];
            IPTR max_count = CHAR_YMAX(o) - YCP + 1;

            if (count > max_count)
                count = max_count;
            charmap_shift_lines(cl, o, (ULONG)count, YCP, FALSE);
            break;
        }

    case C_DELETE_LINE:
        {
            IPTR count = params[0];
            IPTR max_count = CHAR_YMAX(o) - YCP + 1;

            if (count > max_count)
                count = max_count;
            charmap_shift_lines(cl, o, (ULONG)count, YCP, TRUE);
            break;
        }

    case C_SET_RAWEVENTS:
        {
            UBYTE i;

            /* A program requesting menu selections through the classic
             * console.device raw-event protocol owns the window's UI.  The
             * AROS scrollback gadgets are an extension and change the usable
             * dimensions expected by such programs. */
            for (i = 0; i < msg->NumParams; i++)
            {
                if (params[i] == IECLASS_MENULIST && data->prop)
                {
                    charmapcon_free_prop(cl, o);
                    RefreshWindowFrame(CU(o)->cu_Window);
                    break;
                }
            }
            break;
        }
    }

    /* The superclass does the rendering of every command */
    Console_Super(cl, o, (Msg) msg);

    if (old_scrollback_size != data->scrollback_size ||
        old_scrollback_pos != data->scrollback_pos)
        charmapcon_adj_prop(cl, o);

    ReturnVoid("CharMapCon::DoCommand");
}

/* Redraw the specified inclusive range of visible rows from the stored
 * raster, clipping the range to console bounds. Apply selection highlighting
 * only to text cells. Temporarily remove the cursor when in range and
 * release any temporary raster allocated by this call. */
static VOID charmapcon_refresh_lines(Class *cl, Object *o, LONG fromLine,
    LONG toLine)
{
    struct Window *w = CU(o)->cu_Window;
    struct RastPort *rp = w->RPort;
    struct charmapcondata *data = INST_DATA(cl, o);
    struct Library *GfxBase = data->ccd_GfxBase;
    struct TmpRas localTmpRas;
    struct TmpRas *savedTmpRas = rp->TmpRas;
    PLANEPTR scratch = NULL;
    UWORD scratchWidth = GFX_XMAX(o) - GFX_XMIN(o) + 1;
    UWORD scratchHeight = rp->Font->tf_YSize;
    ULONG scratchSize = RASSIZE(scratchWidth, scratchHeight);
    BOOL cursor_in_range;

    if (fromLine < CHAR_YMIN(o))
        fromLine = CHAR_YMIN(o);
    if (toLine > CHAR_YMAX(o))
        toLine = CHAR_YMAX(o);

    D(bug("fromLine: %ld, toLine: %ld, char_ymax: %ld\n", fromLine, toLine,
            CHAR_YMAX(o)));

    if (toLine < fromLine)
        return;

    cursor_in_range = YCP >= fromLine && YCP <= toLine;

    if (!savedTmpRas || savedTmpRas->Size < scratchSize)
    {
        scratch = AllocRaster(scratchWidth, scratchHeight);
        if (scratch)
            rp->TmpRas = InitTmpRas(&localTmpRas, scratch, scratchSize);
    }

    if (cursor_in_range)
        Console_UnRenderCursor(o);

    D(bug("Rendering charmap\n"));

    struct charmap_line *line = charmapcon_find_line(cl, o, fromLine);
    ULONG y = GFX_YMIN(o) + fromLine * YRSIZE + rp->Font->tf_Baseline;
    ULONG yc = fromLine;
    UBYTE flags = 255;

    LONG selectstart_x, selectstart_y, selectend_x, selectend_y;
    if (data->select_y_min == data->select_y_max)
    {
        selectstart_y = selectend_y = data->select_y_min;
        selectstart_x = MIN(data->select_x_min, data->select_x_max);
        selectend_x = MAX(data->select_x_min, data->select_x_max);
    }
    else if (data->select_y_min < data->select_y_max)
    {
        selectstart_y = data->select_y_min;
        selectstart_x = data->select_x_min;
        selectend_y = data->select_y_max;
        selectend_x = data->select_x_max;
    }
    else
    {
        selectstart_y = data->select_y_max;
        selectstart_x = data->select_x_max;
        selectend_y = data->select_y_min;
        selectend_x = data->select_x_min;
    }

    while (line && yc <= toLine)
    {
        const char *str = line->text;
        ULONG start = 0;
        ULONG remaining_space = CHAR_XMAX(o) + 1;
        Move(rp, GFX_XMIN(o), y);
        while (line->render_size > start && remaining_space > 0 && str[start])
        {
            /* Identify a batch of characters with the same fgpen/bgpen
               to avoid having to move/set pens and do Text() on single
               characters */

            UBYTE fgpen = line->fgpen[start];
            UBYTE bgpen = line->bgpen[start];

            /* Is any part of this line part of a selection?
             * If so, we bake in a state transition on "stop".
             * This code is messy - there must be a nicer way.
             */
            ULONG stop = 9999999;
            BOOL in_selection = 0;

            if (yc > selectstart_y && yc < selectend_y)
            {
                in_selection = 1;
            }
            else if (yc == selectstart_y)
            {
                if (yc == selectend_y)
                {
                    if (start >= selectstart_x && start < selectend_x)
                    {
                        in_selection = 1;
                        stop = selectend_x;
                    }
                    else if (start < selectstart_x)
                    {
                        stop = selectstart_x;
                    }
                }
                else
                {
                    if (start >= selectstart_x)
                        in_selection = 1;
                    else
                        stop = selectstart_x;
                }
            }
            else if (yc == selectend_y)
            {
                /* In this case, the selection *ends* on selectend_x */
                if (start < selectend_x)
                {
                    in_selection = 1;
                    stop = selectend_x;
                }
            }

            /* Erased cells beyond the text extent are raster state,
             * not selectable text. Split a run at the text boundary. */
            if (start >= line->size)
                in_selection = FALSE;
            else if (stop > line->size)
                stop = line->size;

            if (stop == start)
                stop += 1;

            if (in_selection)
            {
                fgpen = line->bgpen[start];
                bgpen = line->fgpen[start];
            }

            ULONG len = 0;
            while (line->render_size > start + len && str[start + len] &&
                len < remaining_space &&
                line->fgpen[start] == line->fgpen[start + len] &&
                line->bgpen[start] == line->bgpen[start + len] &&
                line->flags[start] == line->flags[start + len] &&
                start + len < stop)
                len += 1;

            setabpen(GfxBase, rp, line->flags[start], fgpen, bgpen);
            if ((line->flags[start] & CON_TXTFLAGS_MASK) !=
                (flags & CON_TXTFLAGS_MASK))
            {
                SetSoftStyle(rp, line->flags[start], CON_TXTFLAGS_MASK);
            }
            flags = line->flags[start];

            Text(rp, &str[start], len);

            start += len;
            remaining_space -= len;
        }

        /* Clear to EOL, without overwriting scroll bar (ClearEOL does) */
        SetAPen(rp, CU(o)->cu_BgPen);
        RectFill(rp,
            GFX_X(o, start), GFX_Y(o, yc),
            GFX_XMAX(o), GFX_Y(o, yc + 1) - 1);
        y += YRSIZE;
        yc++;

        /* We want to make sure we have lines covering the window once
           there's something to scroll back, as that simplies resize handling
           etc.
         */
        if (!line->next && yc <= toLine)
        {
            if (charmap_newline(0, line))
                data->scrollback_size += 1;
        }
        line = line->next;
    }

    if (yc < toLine)
    {
        SetAPen(rp, CU(o)->cu_BgPen);
        RectFill(rp,
            GFX_XMIN(o), GFX_Y(o, yc), GFX_XMAX(o), GFX_Y(o, toLine));
    }

    if (cursor_in_range)
        Console_RenderCursor(o);

    if (scratch)
    {
        rp->TmpRas = savedTmpRas;
        FreeRaster(scratch, scratchWidth, scratchHeight);
    }

}

/* Collapse a nonempty selection to its starting endpoint, reset drag state
 * and redraw the formerly selected rows. */
static VOID charmapcon_clear_selection(Class *cl, Object *o)
{
    struct charmapcondata *data = INST_DATA(cl, o);

    if (data->select_x_min != data->select_x_max ||
        data->select_y_min != data->select_y_max)
    {
        LONG fromLine = MIN(data->select_y_min, data->select_y_max);
        LONG toLine = MAX(data->select_y_min, data->select_y_max);

        data->select_x_max = data->select_x_min;
        data->select_y_max = data->select_y_min;
        data->select_line_max = data->select_line_min;
        data->active_selection = FALSE;
        data->ignore_drag = FALSE;
        charmapcon_refresh_lines(cl, o, fromLine, toLine);
    }
}


/* Refresh the full visible range when off is zero, the top off rows when
 * positive, or the bottom -off rows when negative. */
static VOID charmapcon_refresh(Class *cl, Object *o, LONG off)
{
    LONG fromLine = 0;
    LONG toLine = CHAR_YMAX(o) - CHAR_YMIN(o);

    if (off > 0)
        toLine = off - 1;
    if (off < 0)
        fromLine = CHAR_YMAX(o) + off + 1;

    charmapcon_refresh_lines(cl, o, fromLine, toLine);
}


/* Count or copy the selected text using the logical row extent. End columns
 * are exclusive and clipped to stored text. Append carriage returns between
 * rows and at the final row when maxx equals its text extent. A non-NULL
 * destination must have room for the counted bytes; no NUL is appended. */
static ULONG charmapcon_walk_selection(char *bufpos,
    struct charmap_line *first,
    struct charmap_line *last, ULONG minx, ULONG maxx)
{
    struct charmap_line *cur = first;
    ULONG size = 0;

    while (cur)
    {
        if (cur->text)
        {
            /* empty lines may not have text ptrs */
            ULONG from = 0, to = cur->size, len;

            if (cur == first)
            {
                if (cur == last)
                {
                    from = MIN(minx, maxx);
                    to = MAX(minx, maxx);
                }
                else
                {
                    from = minx;
                }
            }
            else if (cur == last)
            {
                to = maxx;
            }

            /* The selection is in screen cells, and those may lie past the
             * end of the text a line holds */
            if (to > cur->size)
                to = cur->size;
            if (from > to)
                from = to;
            len = to - from;

            if (bufpos)
            {
                CopyMem(cur->text + from, bufpos, len);
                bufpos += len;
            }
            size += len;
        }
        if (cur != last || (cur == last && maxx == cur->size))  /* line feed */
        {
            if (bufpos)
            {
                *bufpos = '\r';
                bufpos += 1;
            }
            size += 1;
        }
        if (cur == last)
            break;
        cur = cur->next;
    }
    return size;
}

/* Allocate exactly the counted selection length and copy those bytes.
 * Return NULL on allocation failure. The caller owns a non-NULL result
 * and must free it with FreeMem and the original size; no NUL is appended. */
static char *charmapcon_get_selection(ULONG size,
    struct charmap_line *first,
    struct charmap_line *last, ULONG minx, ULONG maxx)
{
    char *buf = AllocMem(size, MEMF_ANY);

    if (buf)
        charmapcon_walk_selection(buf, first, last, minx, maxx);

    return buf;
}

struct ConClipData
{
    ULONG flags;                /* always zero? */
    ULONG size;                 /* does not include NUL termination */
    APTR buffer;                /* NUL-terminated string! */
};

/* FIXME: Belongs in snipmapcon - here temporarily until refactored out
   selection code */
/* Copy the selected logical text, preferring the ConClip message port when
 * there are no snippet hooks. That path waits for the borrowed message to
 * be returned. Otherwise replace the stored buffer under its semaphore
 * and notify hooks with a temporary NUL-terminated copy. Hooks run under
 * the semaphore and must not mutate the hook list or retain the payload. */
static VOID charmapcon_copy(Class *cl, Object *o, Msg copymsg)
{
    struct charmapcondata *data = INST_DATA(cl, o);
    struct MsgPort replyport, *port;
    struct SGWork sgw;
    struct MyEditHookMsg msg;
    char *buf;

    struct charmap_line *first, *last;
    ULONG minx, maxx, size;

    /* Create a string from the contents of the scrollback buffer */
    if (data->select_y_min < data->select_y_max)
    {
        first = data->select_line_min;
        last = data->select_line_max;
        minx = data->select_x_min;
        maxx = data->select_x_max;
    }
    else
    {
        first = data->select_line_max;
        last = data->select_line_min;
        minx = data->select_x_max;
        maxx = data->select_x_min;
    }

    size = charmapcon_walk_selection(NULL, first, last, minx, maxx);
    buf = charmapcon_get_selection(size, first, last, minx, maxx);
    D(bug("%d bytes copied\n"));

    /* If Conclip is running, we prefer using that */
    if (IsListEmpty(&ConsoleDevice->sniphooks)
        && (port = FindPort(CONCLIP_PORTNAME)))
    {
        /* AROS conclip format */
        D(bug("AROS conclip\n"));
        
        SetMem( &replyport, 0, sizeof( replyport ) );

        replyport.mp_Node.ln_Type = NT_MSGPORT;
        replyport.mp_Flags = PA_SIGNAL;
        replyport.mp_SigBit = SIGB_SINGLE;
        replyport.mp_SigTask = FindTask(NULL);
        NewList(&replyport.mp_MsgList);

        memset( &sgw, 0, sizeof( struct SGWork ) );
        sgw.WorkBuffer = buf;
        sgw.Code = CODE_COPY;
        sgw.EditOp = EO_BIGCHANGE;
        sgw.NumChars = size;

        msg.msg.mn_Node.ln_Type = NT_MESSAGE;
        msg.msg.mn_ReplyPort = &replyport;
        msg.msg.mn_Length = sizeof(msg);

        msg.code = CODE_COPY;
        msg.sgw = &sgw;

        SetSignal(0, SIGF_SINGLE);
        PutMsg(port, &msg.msg);
        WaitPort(&replyport);

        FreeMem(buf, size);
        return;
    }

    ObtainSemaphore(&ConsoleDevice->copyBufferLock);
    FreeMem((APTR) ConsoleDevice->copyBuffer,
        ConsoleDevice->copyBufferSize);

    ConsoleDevice->copyBuffer = buf;
    if (ConsoleDevice->copyBuffer)
        ConsoleDevice->copyBufferSize = size;
    else
        ConsoleDevice->copyBufferSize = 0;

    if (!IsListEmpty(&ConsoleDevice->sniphooks))
    {
        /* OS2-3.x compatible conclip format */
        struct Hook *conhook;
        struct ConClipData ccd;

        D(bug("AOS conclip\n"));
        if (ConsoleDevice->copyBufferSize)
        {
            ccd.flags = 0;
            ccd.size = ConsoleDevice->copyBufferSize;
            /* must be NUL-terminated */
            ccd.buffer = AllocVec(ccd.size + 1, MEMF_CLEAR);
            if (ccd.buffer)
            {
                CopyMem(ConsoleDevice->copyBuffer, ccd.buffer, ccd.size);
                ForeachNode(&ConsoleDevice->sniphooks, conhook)
                {
                    D(bug("Calling AOS conclip hook %p\n", conhook));
                    CALLHOOKPKT(conhook, NULL, &ccd);
                }
                FreeVec(ccd.buffer);
            }
        }
    }
    ReleaseSemaphore(&ConsoleDevice->copyBufferLock);
}


/**********************************
**  CharMapCon::NewWindowSize()  **
**********************************/
/* Apply superclass window geometry, adjust the viewport when the cursor
 * would fall below it, or restore earlier rows when growing at the bottom.
 * Redraw the stored visible rows if the console has a row chain. */
static VOID charmapcon_newwindowsize(Class *cl, Object *o,
    struct P_Console_NewWindowSize *msg)
{
    struct charmapcondata *data = INST_DATA(cl, o);

    WORD old_ycp = YCP;
    WORD old_ymax = CHAR_YMAX(o);

    Console_Super(cl, o, (Msg) msg);
    D(bug("CharMapCon::NewWindowSize(o=%p) x=%d, y=%d, ymax=%d\n",
            o, XCP, YCP, CHAR_YMAX(o)));

    // Is console empty? Unlikely, but anyway.
    if (!data->top_of_window)
        return;

    // Scroll up if new window size has forced the cursor up
    if (old_ycp > CHAR_YMAX(o))
    {
        charmap_scroll_up(cl, o, old_ycp - CHAR_YMAX(o));
    }
    else if (!data->unrendered && old_ycp == old_ymax &&
        CHAR_YMAX(o) > old_ymax)
    {
        WORD grow = CHAR_YMAX(o) - old_ymax;
        WORD moved = 0;

        while (grow-- > 0 && data->top_of_window->prev &&
            data->scrollback_pos > 0)
        {
            data->top_of_window = data->top_of_window->prev;
            data->scrollback_pos -= 1;
            data->select_y_max += 1;
            data->select_y_min += 1;
            moved += 1;
        }

        YCP += moved;
        YCCP += moved;
    }

    charmapcon_refresh(cl, o, 0);
}

/* Map window-relative mouse coordinates to a console cell and look up its
 * row. Return FALSE outside the console area; inside, the row pointer may
 * be NULL if lookup could not allocate it. */
static BOOL charmapcon_mouse_cell(Class *cl, Object *o, LONG *xp, LONG *yp,
    struct charmap_line **linep)
{
    struct Window *w = CU(o)->cu_Window;
    LONG x, y;

    /*
     * Take window-relative mouse position.
     * The original code here failed when the screen was moved away from (0, 0)
     *  position. x and y were unaware of shifted display (ie_X and ie_Y are
     * raw physical coordinates, and w->LeftEdge and w->TopEdge are screen-
     * relative), and this caused lockups here.
     * TODO: Verify this intuition's behavior with AmigaOS3.1 using screentest
     * program. (sonic)
     *
     x = e->ie_X - w->LeftEdge;
     y = e->ie_Y - w->TopEdge;
     */
    x = w->MouseX;
    y = w->MouseY;

    /* Inside the console area? */
    if (x >= GFX_XMIN(o) && x <= GFX_XMAX(o) &&
        y >= GFX_YMIN(o) && y <= GFX_YMAX(o))
    {
        /* charmapcon_find_line() may adjust the selection when it trims the
         * scrollback, so the cell is stored before the call and the line
         * after it */
        *xp = (x - GFX_XMIN(o)) / XRSIZE;
        *yp = (y - GFX_YMIN(o)) / YRSIZE;
        *linep = charmapcon_find_line(cl, o, *yp);
        return TRUE;
    }
    return FALSE;
}

/* Start, update or finish a selection from the left-button state and mouse
 * position. Refresh changed selection rows; a drag started outside the
 * console is ignored until the button is released. */
static VOID charmapcon_handlemouse(Class *cl, Object *o,
    struct P_Console_HandleGadgets *msg)
{
    struct charmapcondata *data = INST_DATA(cl, o);
    struct InputEvent *e = msg->Event;

    /* We have the following states:
     * - No active selection and no mouse button => ignore
     * - No active selection and left mouse button => Start selection
     * - Active selection and no mouse button => End selection
     * - Active selection and left mouse button => Update selection
     */

    /* Active selection */

    if (!(e->ie_Qualifier & IEQUALIFIER_LEFTBUTTON))
    {
        /* End selection */
        data->active_selection = 0;
        data->ignore_drag = 0;
        return;
    }

    if (!data->active_selection)
    {
        if (e->ie_Qualifier & IEQUALIFIER_LEFTBUTTON && !data->ignore_drag)
        {
            /* We need to clear these lines
             */
            LONG old_min_y =
                MIN(data->select_y_min, data->select_y_max);
            LONG old_max_y =
                MAX(data->select_y_min, data->select_y_max);
            BOOL clear_old_selection =
                data->select_x_min != data->select_x_max ||
                data->select_y_min != data->select_y_max;

            /* Inside the console area? */
            if (charmapcon_mouse_cell(cl, o, &data->select_x_min,
                    &data->select_y_min, &data->select_line_min))
            {
                D(bug("activated selection with x: %ld, y: %ld\n",
                    data->select_x_min, data->select_y_min));

                /* Yes, so start selection */
                data->active_selection = 1;
                data->ignore_drag = 0;

                data->select_x_max = data->select_x_min;
                data->select_y_max = data->select_y_min;

                /* Clear a previous non-empty selection.  Equal endpoints
                 * select no cells, so refreshing that line only redraws its
                 * contents and needlessly removes/restores the cursor. */
                /* FIXME: Determine exactly which lines are affected, as
                   follows:

                   - If max_y has increased, render from old_max_y to new
                   - If min_y has decreased, refresh from new min y to old
                   - If both have changed, refresh in two batches.
                   - If there's been a reversal of the relative positions of
                   y_min/y_max, refresh the entire range.
                 */
                if (clear_old_selection)
                    charmapcon_refresh_lines(cl, o, old_min_y, old_max_y);

            }
            else
                data->ignore_drag = 1;
        }
        return;
    }

    /* Update selection. */
    {
        LONG xmax, ymax;

        xmax = data->select_x_max;
        ymax = data->select_y_max;

        if (charmapcon_mouse_cell(cl, o, &data->select_x_max,
                &data->select_y_max, &data->select_line_max))
        {
            /* FIXME: More intelligent refresh */
            if (xmax != data->select_x_max || ymax != data->select_y_max)
            {
                charmapcon_refresh_lines(cl, o, MIN(ymax,
                        MIN(data->select_y_min, data->select_y_max)), MAX(ymax,
                        MAX(data->select_y_min, data->select_y_max)));
            }
        }
        else
        {
            /* FIXME: Outside the console area, we need to scroll the window
               and just update the selection based on that */
        }
    }
}

/* Route activation, mouse and key events and handle scrollback gadget state.
 * Clear selection for raw keys; ignore gadget handling when no controls
 * are installed. Navigation uses the stored history and viewport helpers. */
static VOID charmapcon_handlegadgets(Class *cl, Object *o,
    struct P_Console_HandleGadgets *msg)
{
    struct InputEvent *e = msg->Event;

    if (e->ie_Class == IECLASS_ACTIVEWINDOW ||
        e->ie_Class == IECLASS_INACTIVEWINDOW)
    {
        Console_Super(cl, o, (Msg)msg);
        return;
    }

    if (e->ie_Class == IECLASS_RAWMOUSE)
    {
        charmapcon_handlemouse(cl, o, msg);
        return;
    }

    if (e->ie_Class == IECLASS_RAWKEY)
    {
        charmapcon_clear_selection(cl, o);
        return;
    }

    struct charmapcondata *data = INST_DATA(cl, o);

    /* Classic applications can own the window UI without the optional AROS
     * scrollback gadgets.  Gadget and timer events may already be queued when
     * those gadgets are removed. */
    if (!data->prop)
    {
        data->activeGad = NULL;
        return;
    }

    if (e->ie_Class == IECLASS_GADGETUP)
    {
        data->activeGad = 0;
        return;
    }

    if (e->ie_Class == IECLASS_GADGETDOWN)
    {
        /* We pass 0 from consoletask if the mouse wheel is being used */
        if ((IPTR) e->ie_EventAddress == 1)
            data->activeGad = (APTR) &(data->prop->up);
        else if ((IPTR) e->ie_EventAddress == 2)
            data->activeGad = (APTR) &(data->prop->down);
        else
            data->activeGad = e->ie_EventAddress;
    }

    if (data->activeGad == (APTR) &(data->prop->scroller))
    {
        ULONG hidden =
            data->scrollback_size >
            CHAR_YMAX(o) ? data->scrollback_size - CHAR_YMAX(o) - 1 : 0;
        ULONG pos =
            (((struct PropInfo *)((struct Gadget *)&(data->prop->
                        scroller))->SpecialInfo)->VertPot * hidden +
            (MAXPOT / 2)) / MAXPOT;

        if (pos != data->scrollback_pos)
            charmapcon_scroll_to(cl, o, pos);
    }
    else if (data->activeGad == (APTR) &(data->prop->down))
    {
        if (data->scrollback_pos + CHAR_YMAX(o) < data->scrollback_size - 1)
        {
            charmap_scroll_up(cl, o, 1);
            charmapcon_refresh(cl, o, 0);
            charmapcon_adj_prop(cl, o);
        }
    }
    else if (data->activeGad == (APTR) &(data->prop->up))
    {
        if (data->top_of_window != data->top_of_scrollback)
        {
            charmap_scroll_down(cl, o, 1);
            charmapcon_refresh(cl, o, 0);
            charmapcon_adj_prop(cl, o);
        }
    }
}



/* Dispatch CharMap construction, disposal, output, resize, gadget and copy
 * methods. Delegate other methods to the superclass; return its result
 * or the new object for construction, otherwise zero. */
AROS_UFH3S(IPTR, dispatch_charmapconclass,
    AROS_UFHA(Class *, cl, A0),
    AROS_UFHA(Object *, o, A2), AROS_UFHA(Msg, msg, A1))
{
    AROS_USERFUNC_INIT

    IPTR retval = 0UL;

    switch (msg->MethodID)
    {
    case OM_NEW:
        retval = (IPTR) charmapcon_new(cl, o, (struct opSet *)msg);
        break;

    case OM_DISPOSE:
        charmapcon_dispose(cl, o, msg);
        break;

    case M_Console_DoCommand:
        charmapcon_docommand(cl, o, (struct P_Console_DoCommand *)msg);
        break;

    case M_Console_NewWindowSize:
        charmapcon_newwindowsize(cl, o,
            (struct P_Console_NewWindowSize *)msg);
        break;

    case M_Console_HandleGadgets:
        //D(bug("CharMapCon::HandleGadgets\n"));
        charmapcon_handlegadgets(cl, o,
            (struct P_Console_HandleGadgets *)msg);
        break;

        /* FIXME: Belongs in snimapcon - here temporarily until refactored out
           selection code */
    case M_Console_Copy:
        charmapcon_copy(cl, o, msg);
        break;

    default:
        retval = Console_Super(cl, o, msg);
        break;
    }

    return retval;

    AROS_USERFUNC_EXIT
}

#undef ConsoleDevice

/* Create the private CharMap subclass of StdCon and install its dispatcher
 * and console base pointer. Return NULL if class allocation fails. */
Class *makeCharMapConClass(struct ConsoleBase *ConsoleDevice)
{

    Class *cl;

    cl = MakeClass(NULL, NULL, STDCONCLASSPTR,
        sizeof(struct charmapcondata), 0UL);
    if (cl)
    {
        cl->cl_Dispatcher.h_Entry = (APTR) dispatch_charmapconclass;
        cl->cl_Dispatcher.h_SubEntry = NULL;

        cl->cl_UserData = (IPTR) ConsoleDevice;

        return (cl);
    }
    return (NULL);
}
