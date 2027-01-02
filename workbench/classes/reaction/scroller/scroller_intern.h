/*
    Copyright (C) 2026-2027, The AROS Development Team. All rights reserved.

    Desc: Internal header for scroller.gadget
*/

#ifndef SCROLLER_INTERN_H
#define SCROLLER_INTERN_H

#include <exec/types.h>
#include <intuition/intuition.h>
#include <intuition/classes.h>
#include <intuition/gadgetclass.h>
#include <gadgets/scroller.h>

#ifdef __AROS__
#include <aros/debug.h>
#endif

#include LC_LIBDEFS_FILE

#include <exec/libraries.h>

/* Module library base with stored class pointer */
struct ScrollerBase_intern
{
    struct Library lib;
    Class *rc_Class;
};

#define G(obj) ((struct Gadget *)(obj))

struct ScrollerData
{
    /* total, visible, top and orientation are kept by propgclass */
    BOOL  arrows;       /* Whether to display arrow buttons at the ends     */
    ULONG arrowdelta;   /* Units to scroll when an arrow button is pressed  */
    BOOL  dragging;     /* The user holds the knob                          */
    ULONG notified;     /* Top position last sent to the target             */
};

#endif /* SCROLLER_INTERN_H */
