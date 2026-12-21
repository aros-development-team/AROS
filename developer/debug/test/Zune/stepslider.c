/*
    Copyright (C) 2026, The AROS Development Team. All rights reserved.

    Stepslider.mcc: a window with three sliders (four steps, a reversed
    one, a disabled one), a longer range and two sliders on the pages of a
    Register group. The text beside each slider shows the value from its
    notification.

    stepslider CHECK runs the checks that need no user and prints
    "PASS n of n" or the failed checks; the return code is 0 or 20. The
    checks of the two pages press the left button through input.device
    (IND_WRITEEVENT), as a mouse would do: do not move the mouse meanwhile.
*/

#include <exec/types.h>
#include <exec/io.h>
#include <devices/input.h>
#include <devices/inputevent.h>
#include <dos/dos.h>
#include <intuition/intuition.h>
#include <intuition/screens.h>
#include <libraries/mui.h>
#include <zune/stepslider.h>

#include <proto/exec.h>
#include <proto/dos.h>
#include <proto/intuition.h>
#include <proto/muimaster.h>
#include <clib/alib_protos.h>

#include <stdio.h>
#include <string.h>

#define ID_LEVEL   1
#define ID_REVERSE 2
#define ID_LONG    3

static CONST_STRPTR levels[] = { "Store only", "Fast", "Normal", "Best" };
static CONST_STRPTR pages[] = { "First", "Second", NULL };

static struct IOStdReq *inputio;

static LONG checks, failed;

static void Check(BOOL ok, CONST_STRPTR what)
{
    checks++;
    if (!ok)
    {
        failed++;
        printf("FAIL %s\n", what);
    }
}

static LONG Value(Object *obj)
{
    return (LONG)XGET(obj, MUIA_Numeric_Value);
}

static void ShowValue(Object *text, Object *slider, BOOL named)
{
    static char buf[3][32];
    static int next;
    char *b = buf[next];
    LONG v = Value(slider);

    next = (next + 1) % 3;
    if (named && v >= 0 && v <= 3)
        snprintf(b, sizeof(buf[0]), "%s", levels[v]);
    else
        snprintf(b, sizeof(buf[0]), "%ld", (long)v);
    set(text, MUIA_Text_Contents, (IPTR)b);
}

/* Returns the number of ReturnIDs waiting in the application */
static LONG Pending(Object *app, ULONG id)
{
    ULONG sigs = 0;
    LONG count = 0, i;

    for (i = 0; i < 20; i++)
    {
        IPTR rid = DoMethod(app, MUIM_Application_NewInput, (IPTR)&sigs);

        if (rid == id)
            count++;
        else if (rid == 0)
            break;
    }
    return count;
}

static void SendEvent(struct InputEvent *ie)
{
    inputio->io_Command = IND_WRITEEVENT;
    inputio->io_Data = ie;
    inputio->io_Length = sizeof(*ie);
    DoIO((struct IORequest *)inputio);
}

/* Lets the application handle the input that has arrived */
static void Handle(Object *app)
{
    ULONG sigs = 0;
    LONG i;

    for (i = 0; i < 5; i++)
    {
        Delay(2);
        while (DoMethod(app, MUIM_Application_NewInput, (IPTR)&sigs))
            ;
    }
}

/* Pointer to a place in the object, num/den of its width from the left */
static void PointAt(Object *app, Object *win, Object *obj, LONG num,
    LONG den)
{
    struct Window *w = (struct Window *)XGET(win, MUIA_Window_Window);
    struct IEPointerPixel pp;
    struct InputEvent ie;

    memset(&ie, 0, sizeof(ie));
    pp.iepp_Screen = w->WScreen;
    pp.iepp_Position.X = w->LeftEdge + (LONG)XGET(obj, MUIA_LeftEdge)
        + ((LONG)XGET(obj, MUIA_Width) - 1) * num / den;
    pp.iepp_Position.Y = w->TopEdge + (LONG)XGET(obj, MUIA_TopEdge)
        + (LONG)XGET(obj, MUIA_Height) / 3;
    ie.ie_Class = IECLASS_NEWPOINTERPOS;
    ie.ie_SubClass = IESUBCLASS_PIXEL;
    ie.ie_EventAddress = &pp;
    SendEvent(&ie);
    Handle(app);
}

static void Button(Object *app, BOOL down)
{
    struct InputEvent ie;

    memset(&ie, 0, sizeof(ie));
    ie.ie_Class = IECLASS_RAWMOUSE;
    ie.ie_Code = down ? IECODE_LBUTTON : (IECODE_LBUTTON | IECODE_UP_PREFIX);
    ie.ie_Qualifier = IEQUALIFIER_RELATIVEMOUSE
        | (down ? IEQUALIFIER_LEFTBUTTON : 0);
    SendEvent(&ie);
    Handle(app);
}

/*
 * Two sliders on the two pages of a Register group have the same place in
 * the window. A click must reach the one on the page in front, the knob
 * must follow the pointer only while the button is held, and a page change
 * must end a drag.
 */
static void RunPageChecks(Object *app, Object *win, Object *reg,
    Object *first, Object *second)
{
    struct MsgPort *port = CreateMsgPort();

    inputio = port ? (struct IOStdReq *)CreateIORequest(port,
        sizeof(*inputio)) : NULL;
    if (!inputio
        || OpenDevice("input.device", 0, (struct IORequest *)inputio, 0))
    {
        Check(FALSE, "input.device opens");
        if (inputio)
            DeleteIORequest((struct IORequest *)inputio);
        if (port)
            DeleteMsgPort(port);
        return;
    }

    set(reg, MUIA_Group_ActivePage, 0);
    Handle(app);

    PointAt(app, win, first, 1, 1);
    Button(app, TRUE);
    Check(Value(first) == 3, "press on the page in front sets its slider");
    Check(Value(second) == 2, "slider on the other page keeps its value");
    PointAt(app, win, first, 1, 3);
    Check(Value(first) == 1, "the held knob follows the pointer");
    Button(app, FALSE);
    PointAt(app, win, first, 0, 1);
    Check(Value(first) == 1, "the released knob stays where it was left");

    set(reg, MUIA_Group_ActivePage, 1);
    Handle(app);
    PointAt(app, win, second, 0, 1);
    Button(app, TRUE);
    Button(app, FALSE);
    Check(Value(second) == 0, "press after a page change sets its slider");
    Check(Value(first) == 1, "slider now behind keeps its value");

    /* Hidden while the knob is held: the drag ends without the release */
    PointAt(app, win, second, 1, 1);
    Button(app, TRUE);
    Check(Value(second) == 3, "knob held again");
    set(reg, MUIA_Group_ActivePage, 0);
    Handle(app);
    PointAt(app, win, first, 0, 1);
    Check(Value(first) == 1 && Value(second) == 3,
        "a page change ends the drag");
    Button(app, FALSE);
    set(reg, MUIA_Group_ActivePage, 1);
    Handle(app);
    PointAt(app, win, second, 1, 3);
    Check(Value(first) == 1 && Value(second) == 3,
        "the drag does not go on when the page is back");

    set(first, MUIA_Numeric_Value, 2);
    set(second, MUIA_Numeric_Value, 2);

    CloseDevice((struct IORequest *)inputio);
    DeleteIORequest((struct IORequest *)inputio);
    DeleteMsgPort(port);
}

static void RunChecks(Object *app, Object *win, Object *level,
    Object *reverse, Object *disabled, Object *longer, Object *reg,
    Object *first, Object *second)
{
    Object *bad;
    LONG height;

    Pending(app, ID_LEVEL);

    Check(Value(level) == 2, "initial value");
    set(level, MUIA_Numeric_Value, 3);
    Check(Value(level) == 3, "set value");
    Check(Pending(app, ID_LEVEL) == 1, "one notification for one change");
    set(level, MUIA_Numeric_Value, 3);
    Check(Pending(app, ID_LEVEL) == 0, "no notification for the same value");
    set(level, MUIA_Numeric_Value, 9);
    Check(Value(level) == 3, "value above Max is clamped");
    set(level, MUIA_Numeric_Value, -4);
    Check(Value(level) == 0, "value below Min is clamped");
    DoMethod(level, MUIM_Numeric_Increase, 1);
    Check(Value(level) == 1, "Increase");
    DoMethod(level, MUIM_Numeric_Decrease, 1);
    Check(Value(level) == 0, "Decrease");
    set(level, MUIA_Numeric_Default, 2);
    DoMethod(level, MUIM_Numeric_SetDefault);
    Check(Value(level) == 2, "SetDefault");

    set(level, MUIA_Numeric_Max, 1);
    Check(Value(level) == 1, "smaller Max clamps the value");
    set(level, MUIA_Numeric_Max, 3);
    set(level, MUIA_Numeric_Value, 2);
    Pending(app, ID_LEVEL);

    Check(XGET(reverse, MUIA_Numeric_Reverse) != 0, "Reverse is kept");
    Check(Value(reverse) == 1, "reversed slider keeps its value");
    Check(XGET(disabled, MUIA_Disabled) != 0, "Disabled is kept");
    Check(Value(longer) == 40, "long range value");

    /* One object in its own group has the size the class asks for */
    height = (LONG)XGET(level, MUIA_Height);
    Check(height > 0 && height == (LONG)XGET(reverse, MUIA_Height),
        "all sliders have the same fixed height");
    Check((LONG)XGET(level, MUIA_Width) >= 4 * 4,
        "width has room for four steps");
    Check((LONG)XGET(level, MUIA_Width) == (LONG)XGET(longer, MUIA_Width),
        "sliders in one column have one width");

    /* An object that is never shown must be disposable */
    bad = StepsliderObject, MUIA_Numeric_Min, 5, MUIA_Numeric_Max, 5, End;
    Check(bad != NULL, "single-step object");
    if (bad)
    {
        Check(Value(bad) == 5, "single-step value");
        MUI_DisposeObject(bad);
    }

    RunPageChecks(app, win, reg, first, second);

    /* Close and open again: Setup, Show, Hide and Cleanup run twice */
    set(win, MUIA_Window_Open, FALSE);
    set(win, MUIA_Window_Open, TRUE);
    Check(XGET(win, MUIA_Window_Open) != 0, "window opens again");
    Check(Value(level) == 2, "value kept across close and open");

    if (failed)
        printf("FAILED %ld of %ld\n", (long)failed, (long)checks);
    else
        printf("PASS %ld of %ld\n", (long)checks, (long)checks);
}

int main(int argc, char **argv)
{
    Object *app, *win, *level, *reverse, *disabled, *longer;
    Object *reg, *first, *second;
    Object *t_level, *t_reverse, *t_long;
    BOOL check = argc > 1 && !strcmp(argv[1], "CHECK");
    ULONG sigs = 0;
    BOOL running = TRUE;

    app = ApplicationObject,
        MUIA_Application_Title, (IPTR)"Stepslider",
        MUIA_Application_Base, (IPTR)"STEPSLIDERTEST",
        SubWindow, (IPTR)(win = WindowObject,
            MUIA_Window_Title, (IPTR)"Stepslider.mcc",
            MUIA_Window_ID, MAKE_ID('S', 'T', 'S', 'L'),
            WindowContents, (IPTR)(ColGroup(3),
                Child, (IPTR)Label("Compression"),
                Child, (IPTR)(level = StepsliderObject,
                    MUIA_Numeric_Min, 0,
                    MUIA_Numeric_Max, 3,
                    MUIA_Numeric_Value, 2,
                    MUIA_CycleChain, 1,
                End),
                Child, (IPTR)(t_level = TextObject,
                    MUIA_FixWidthTxt, (IPTR)"Store only",
                End),
                Child, (IPTR)Label("Reversed"),
                Child, (IPTR)(reverse = StepsliderObject,
                    MUIA_Numeric_Min, 1,
                    MUIA_Numeric_Max, 5,
                    MUIA_Numeric_Value, 1,
                    MUIA_Numeric_Reverse, TRUE,
                    MUIA_CycleChain, 1,
                End),
                Child, (IPTR)(t_reverse = TextObject,
                    MUIA_Text_Contents, (IPTR)"0",
                End),
                Child, (IPTR)Label("Disabled"),
                Child, (IPTR)(disabled = StepsliderObject,
                    MUIA_Numeric_Min, 0,
                    MUIA_Numeric_Max, 2,
                    MUIA_Numeric_Value, 1,
                    MUIA_Disabled, TRUE,
                End),
                Child, (IPTR)HVSpace,
                Child, (IPTR)Label("0 to 200"),
                Child, (IPTR)(longer = StepsliderObject,
                    MUIA_Numeric_Min, 0,
                    MUIA_Numeric_Max, 200,
                    MUIA_Numeric_Value, 40,
                    MUIA_CycleChain, 1,
                End),
                Child, (IPTR)(t_long = TextObject,
                    MUIA_Text_Contents, (IPTR)"000",
                End),
                Child, (IPTR)Label("Pages"),
                Child, (IPTR)(reg = RegisterGroup(pages),
                    Child, (IPTR)(first = StepsliderObject,
                        MUIA_Numeric_Min, 0,
                        MUIA_Numeric_Max, 3,
                        MUIA_Numeric_Value, 2,
                        MUIA_CycleChain, 1,
                    End),
                    Child, (IPTR)(second = StepsliderObject,
                        MUIA_Numeric_Min, 0,
                        MUIA_Numeric_Max, 3,
                        MUIA_Numeric_Value, 2,
                        MUIA_CycleChain, 1,
                    End),
                End),
                Child, (IPTR)HVSpace,
            End),
        End),
    End;

    if (!app)
    {
        printf("FAIL no application (Stepslider.mcc missing?)\n");
        return RETURN_FAIL;
    }

    DoMethod(win, MUIM_Notify, MUIA_Window_CloseRequest, TRUE,
        (IPTR)app, 2, MUIM_Application_ReturnID,
        MUIV_Application_ReturnID_Quit);
    DoMethod(level, MUIM_Notify, MUIA_Numeric_Value, MUIV_EveryTime,
        (IPTR)app, 2, MUIM_Application_ReturnID, ID_LEVEL);
    DoMethod(reverse, MUIM_Notify, MUIA_Numeric_Value, MUIV_EveryTime,
        (IPTR)app, 2, MUIM_Application_ReturnID, ID_REVERSE);
    DoMethod(longer, MUIM_Notify, MUIA_Numeric_Value, MUIV_EveryTime,
        (IPTR)app, 2, MUIM_Application_ReturnID, ID_LONG);

    ShowValue(t_level, level, TRUE);
    ShowValue(t_reverse, reverse, FALSE);
    ShowValue(t_long, longer, FALSE);

    set(win, MUIA_Window_Open, TRUE);
    if (!XGET(win, MUIA_Window_Open))
    {
        printf("FAIL the window does not open\n");
        MUI_DisposeObject(app);
        return RETURN_FAIL;
    }

    if (check)
    {
        RunChecks(app, win, level, reverse, disabled, longer, reg, first,
            second);
        running = FALSE;
    }

    while (running)
    {
        switch (DoMethod(app, MUIM_Application_NewInput, (IPTR)&sigs))
        {
        case MUIV_Application_ReturnID_Quit:
            running = FALSE;
            break;
        case ID_LEVEL:
            ShowValue(t_level, level, TRUE);
            break;
        case ID_REVERSE:
            ShowValue(t_reverse, reverse, FALSE);
            break;
        case ID_LONG:
            ShowValue(t_long, longer, FALSE);
            break;
        }

        if (running && sigs)
        {
            sigs = Wait(sigs | SIGBREAKF_CTRL_C);
            if (sigs & SIGBREAKF_CTRL_C)
                running = FALSE;
        }
    }

    MUI_DisposeObject(app);
    return failed ? RETURN_FAIL : RETURN_OK;
}
