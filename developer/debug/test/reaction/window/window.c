/*
    Copyright (C) 2027, The AROS Development Team. All rights reserved.

    WM_HANDLEINPUT returns WMHI_LASTMSG only when the port is empty. Programs
    stop reading there, so a message that window.class has no use for must not
    hide the messages behind it.
*/

#include <classes/window.h>
#include <intuition/classes.h>
#include <intuition/intuition.h>
#include <proto/alib.h>
#include <proto/exec.h>
#include <proto/intuition.h>

#include <stdio.h>

#include "../../crt/test.h"

struct IntuitionBase *IntuitionBase = NULL;

static struct Library *classBase;
static struct MsgPort *port;
static Object *object;

void cleanup()
{
    if (object) DisposeObject(object);
    if (port) DeleteMsgPort(port);
    if (classBase) CloseLibrary(classBase);
    if (IntuitionBase) CloseLibrary((struct Library *)IntuitionBase);
}

int main(void)
{
    static struct IntuiMessage msgs[2];
    struct Window *window;
    BOOL closed = FALSE;
    ULONG result;
    WORD code;
    int i;

    IntuitionBase = (struct IntuitionBase *)OpenLibrary("intuition.library", 39);
    classBase = OpenLibrary("window.class", 0);
    port = CreateMsgPort();
    TEST(IntuitionBase && classBase && port);

    object = NewObject(NULL, "window.class",
        WA_Title, (IPTR)"window.class test",
        WA_Width, 200, WA_Height, 80,
        WA_CloseGadget, TRUE, WA_DragBar, TRUE,
        WA_IDCMP, IDCMP_CLOSEWINDOW,
        TAG_DONE);
    TEST(object != NULL);
    window = (struct Window *)DoMethod(object, WM_OPEN, (IPTR)NULL);
    TEST(window != NULL);

    msgs[0].Class = IDCMP_DISKINSERTED;
    msgs[1].Class = IDCMP_CLOSEWINDOW;
    for (i = 0; i < 2; i++)
    {
        msgs[i].IDCMPWindow = window;
        msgs[i].ExecMessage.mn_ReplyPort = port;
        msgs[i].ExecMessage.mn_Length = sizeof(msgs[i]);
        PutMsg(window->UserPort, &msgs[i].ExecMessage);
    }

    while ((result = DoMethod(object, WM_HANDLEINPUT, (IPTR)&code)) != WMHI_LASTMSG)
    {
        if ((result & WMHI_CLASSMASK) == WMHI_CLOSEWINDOW)
            closed = TRUE;
    }

    /* Both have to come back before the program ends */
    while (DoMethod(object, WM_HANDLEINPUT, (IPTR)&code) != WMHI_LASTMSG);
    for (i = 0; i < 2; )
    {
        if (GetMsg(port))
            i++;
        else
            DoMethod(object, WM_HANDLEINPUT, (IPTR)&code);
    }

    /* Expected: the loop did not stop at the first message */
    TEST(closed);

    cleanup();
    return OK;
}
