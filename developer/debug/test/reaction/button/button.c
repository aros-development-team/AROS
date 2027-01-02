/*
    Copyright (C) 2027, The AROS Development Team. All rights reserved.

    An image in a button.gadget is just its glyph: the button keeps its size,
    and all of it can be clicked.
*/

#include <intuition/classes.h>
#include <intuition/gadgetclass.h>
#include <intuition/imageclass.h>
#include <gadgets/button.h>
#include <proto/exec.h>
#include <proto/intuition.h>
#include <clib/alib_protos.h>

#include <stdio.h>

#include "../../crt/test.h"

struct IntuitionBase *IntuitionBase = NULL;

static struct Library *classBase;
static Object *button;

void cleanup()
{
    if (button) DisposeObject(button);
    if (classBase) CloseLibrary(classBase);
    if (IntuitionBase) CloseLibrary((struct Library *)IntuitionBase);
}

int main(void)
{
    static UWORD bits[8] = { 0xff00, 0xff00, 0xff00, 0xff00, 0xff00, 0xff00, 0xff00, 0xff00 };
    static struct Image image = { 0, 0, 8, 8, 1, bits, 1, 0, NULL };
    struct gpHitTest hit;

    IntuitionBase = (struct IntuitionBase *)OpenLibrary("intuition.library", 39);
    classBase = OpenLibrary("gadgets/button.gadget", 0);
    TEST(IntuitionBase && classBase);

    button = NewObject(NULL, "button.gadget",
        GA_Width, 100, GA_Height, 40, TAG_DONE);
    TEST(button != NULL);

    SetAttrs(button, GA_Image, (IPTR)&image, TAG_DONE);

    /* Expected: the image does not change the size of the button */
    TEST(((struct Gadget *)button)->Width == 100);
    TEST(((struct Gadget *)button)->Height == 40);

    /* Expected: a click beside the image is a click on the button */
    hit.MethodID    = GM_HITTEST;
    hit.gpht_GInfo  = NULL;
    hit.gpht_Mouse.X = 90;
    hit.gpht_Mouse.Y = 35;
    TEST(DoMethodA(button, (Msg)&hit) == GMR_GADGETHIT);

    cleanup();
    return OK;
}
