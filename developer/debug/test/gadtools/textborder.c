/*
    Copyright (C) 2027, The AROS Development Team. All rights reserved.

    A TEXT_KIND gadget with a border but without a text is only the border:
    what is drawn inside of it has to stay.
*/

#include <intuition/intuition.h>
#include <libraries/gadtools.h>
#include <proto/exec.h>
#include <proto/gadtools.h>
#include <proto/graphics.h>
#include <proto/intuition.h>

#include <stdio.h>

#include "../crt/test.h"

struct IntuitionBase *IntuitionBase = NULL;
struct GfxBase *GfxBase = NULL;
struct Library *GadToolsBase = NULL;

static struct Screen *screen;
static struct Window *window;
static struct Gadget *glist;
static APTR vi;

void cleanup()
{
    if (window) CloseWindow(window);
    if (glist) FreeGadgets(glist);
    if (vi) FreeVisualInfo(vi);
    if (screen) UnlockPubScreen(NULL, screen);
    if (GadToolsBase) CloseLibrary(GadToolsBase);
    if (GfxBase) CloseLibrary((struct Library *)GfxBase);
    if (IntuitionBase) CloseLibrary((struct Library *)IntuitionBase);
}

int main(void)
{
    struct TagItem viTags[] = { { TAG_DONE, 0 } };
    struct TagItem gadTags[] = { { GTTX_Border, TRUE }, { TAG_DONE, 0 } };
    struct TagItem textTags[] = { { GTTX_Text, (IPTR)"Text" }, { TAG_DONE, 0 } };
    struct NewGadget ng = { 0 };
    struct Gadget *gad;
    LONG drawn;

    IntuitionBase = (struct IntuitionBase *)OpenLibrary("intuition.library", 39);
    GfxBase = (struct GfxBase *)OpenLibrary("graphics.library", 39);
    GadToolsBase = OpenLibrary("gadtools.library", 39);
    TEST(IntuitionBase && GfxBase && GadToolsBase);

    screen = LockPubScreen(NULL);
    TEST(screen != NULL);
    vi = GetVisualInfoA(screen, viTags);
    TEST(vi != NULL);

    {
        struct TagItem winTags[] =
        {
            { WA_PubScreen,     (IPTR)screen                },
            { WA_Left,          20                          },
            { WA_Top,           40                          },
            { WA_InnerWidth,    200                         },
            { WA_InnerHeight,   80                          },
            { WA_Flags,         WFLG_SMART_REFRESH | WFLG_DRAGBAR | WFLG_ACTIVATE },
            { WA_Title,         (IPTR)"textborder"          },
            { TAG_DONE,         0                           }
        };

        window = OpenWindowTagList(NULL, winTags);
    }
    TEST(window != NULL);

    gad = CreateContext(&glist);
    TEST(gad != NULL);
    ng.ng_LeftEdge   = window->BorderLeft + 20;
    ng.ng_TopEdge    = window->BorderTop + 20;
    ng.ng_Width      = 160;
    ng.ng_Height     = 40;
    ng.ng_VisualInfo = vi;
    gad = CreateGadgetA(TEXT_KIND, gad, &ng, gadTags);
    TEST(gad != NULL);

    SetAPen(window->RPort, 1);
    RectFill(window->RPort, ng.ng_LeftEdge, ng.ng_TopEdge,
        ng.ng_LeftEdge + ng.ng_Width - 1, ng.ng_TopEdge + ng.ng_Height - 1);

    /* On true colour screens this need not be the number of the pen */
    drawn = ReadPixel(window->RPort, ng.ng_LeftEdge + 80, ng.ng_TopEdge + 8);
    TEST(drawn != ReadPixel(window->RPort, window->BorderLeft + 5, window->BorderTop + 5));

    AddGList(window, glist, -1, -1, NULL);
    RefreshGList(glist, window, NULL, -1);
    GT_RefreshWindow(window, NULL);

    /* Expected: only the border is drawn */
    TEST(ReadPixel(window->RPort, ng.ng_LeftEdge + 80, ng.ng_TopEdge + 8) == drawn);

    /* Expected: with a text the gadget owns its inside */
    GT_SetGadgetAttrsA(gad, window, NULL, textTags);
    TEST(ReadPixel(window->RPort, ng.ng_LeftEdge + 150, ng.ng_TopEdge + 8) != drawn);

    cleanup();
    return OK;
}
