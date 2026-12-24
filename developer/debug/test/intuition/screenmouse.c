/* Copyright (C) 2026-2027, The AROS Development Team. All rights reserved. */

/* Check that a new screen and its first window know where the mouse is,
   also when the mouse hasn't moved since they were opened. */

#include <aros/debug.h>
#include <devices/input.h>
#include <devices/inputevent.h>
#include <proto/dos.h>
#include <proto/exec.h>
#include <proto/intuition.h>

static struct Screen *workbench;

/* Put the mouse at 100,50 on the Workbench screen. */
static void move_mouse(void)
{
    struct IEPointerPixel position = {workbench, {100, 50}};
    struct InputEvent event = {0};
    struct MsgPort *port = CreateMsgPort();
    struct IOStdReq *io = (struct IOStdReq *)CreateIORequest(port, sizeof(*io));

    event.ie_Class = IECLASS_NEWPOINTERPOS;
    event.ie_SubClass = IESUBCLASS_PIXEL;
    event.ie_EventAddress = &position;

    if (io && OpenDevice("input.device", 0, (struct IORequest *)io, 0) == 0)
    {
        io->io_Command = IND_WRITEEVENT;
        io->io_Data = &event;
        io->io_Length = sizeof(event);
        DoIO((struct IORequest *)io);
        CloseDevice((struct IORequest *)io);
        Delay(10);
    }
    DeleteIORequest((struct IORequest *)io);
    DeleteMsgPort(port);
}

static int check(CONST_STRPTR what, WORD x, WORD y)
{
    if (x == workbench->MouseX && y == workbench->MouseY)
        return 0;

    bug("screenmouse: the mouse is at %d,%d but the new %s says %d,%d\n",
        workbench->MouseX, workbench->MouseY, what, x, y);
    return 1;
}

int main(void)
{
    struct Screen *screen;
    int rc = RETURN_FAIL;

    workbench = LockPubScreen("Workbench");
    if (!workbench)
        return RETURN_FAIL;

    move_mouse();
    if (workbench->MouseX == 0 && workbench->MouseY == 0)
    {
        bug("screenmouse: could not move the mouse\n");
        UnlockPubScreen(NULL, workbench);
        return RETURN_FAIL;
    }

    screen = OpenScreenTags(NULL, SA_LikeWorkbench, TRUE, TAG_DONE);
    if (screen)
    {
        int errors = check("screen", screen->MouseX, screen->MouseY);
        struct Window *window = OpenWindowTags(NULL, WA_CustomScreen, (IPTR)screen,
            WA_Top, 20, WA_Width, 200, WA_Height, 100, TAG_DONE);
        if (window)
        {
            /* Window coordinates count from the corner of the window. */
            errors += check("window", window->LeftEdge + window->MouseX,
                window->TopEdge + window->MouseY);
            rc = errors ? RETURN_ERROR : RETURN_OK;
            CloseWindow(window);
        }
        CloseScreen(screen);
    }

    UnlockPubScreen(NULL, workbench);
    return rc;
}
