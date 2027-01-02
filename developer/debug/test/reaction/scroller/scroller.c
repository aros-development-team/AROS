/*
    Copyright (C) 2027, The AROS Development Team. All rights reserved.

    scroller.gadget and its superclass propgclass have to agree about the
    position, whichever attributes a program uses.
*/

#include <intuition/classes.h>
#include <intuition/gadgetclass.h>
#include <gadgets/scroller.h>
#include <proto/exec.h>
#include <proto/intuition.h>

#include <stdio.h>

#include "../../crt/test.h"

struct IntuitionBase *IntuitionBase = NULL;

static struct Library *classBase;
static Object *scroller;

void cleanup()
{
    if (scroller) DisposeObject(scroller);
    if (classBase) CloseLibrary(classBase);
    if (IntuitionBase) CloseLibrary((struct Library *)IntuitionBase);
}

static ULONG get(ULONG attr)
{
    IPTR value = ~0;

    GetAttr(attr, scroller, &value);
    return value;
}

int main(void)
{
    IntuitionBase = (struct IntuitionBase *)OpenLibrary("intuition.library", 39);
    classBase = OpenLibrary("gadgets/scroller.gadget", 0);
    TEST(IntuitionBase && classBase);

    scroller = NewObject(NULL, "scroller.gadget",
        SCROLLER_Total, 100, SCROLLER_Visible, 10, SCROLLER_Top, 5, TAG_DONE);
    TEST(scroller != NULL);
    TEST(get(SCROLLER_Top) == 5);

    /* Expected: propgclass, which draws the knob, knows the position */
    TEST(get(PGA_Top) == 5);

    SetAttrs(scroller, SCROLLER_Top, 30, TAG_DONE);
    TEST(get(PGA_Top) == 30);

    /* Expected: the names of propgclass work too */
    SetAttrs(scroller, PGA_Top, 20, TAG_DONE);
    TEST(get(SCROLLER_Top) == 20);
    SetAttrs(scroller, PGA_Total, 50, TAG_DONE);
    TEST(get(SCROLLER_Total) == 50);

    /* Expected: the position stays in the range */
    SetAttrs(scroller, SCROLLER_Top, 49, TAG_DONE);
    TEST(get(SCROLLER_Top) == 40);

    cleanup();
    return OK;
}
