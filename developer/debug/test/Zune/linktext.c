/*
    Copyright (C) 2026, The AROS Development Team. All rights reserved.

    Test of Linktext.mcc. "linktext CHECK" exits with the number of
    failures. It checks content validation without a window, then opens a
    small window and sends input events to the object through
    MUIM_HandleEvent: a press whose release never arrives must end on a
    mouse move or tick without the left button, on window deactivation and
    when the object is disabled, and the scroller notification must exist
    only while the object is set up. Without arguments it opens a window,
    and every action is printed with the length and text of its target.
*/

#include <devices/inputevent.h>
#include <intuition/intuition.h>
#include <libraries/mui.h>
#include <proto/exec.h>
#include <proto/intuition.h>
#include <proto/muimaster.h>
#include <clib/alib_protos.h>
#include <zune/linktext.h>
#include <stdio.h>
#include <string.h>

static const char paragraph[] =
    "A long address wraps with its paragraph: "
    "https://example.org/a/long/address/that/goes/over/several/lines/of/this/window?x=1&y=%2F "
    "and the text goes on. A short label: Project website. The same target again: this site. "
    "Endings stay: bang, semicolon.\n\nSecond paragraph.";

static struct MUI_LinktextSpan spans[5];

static void span(int i, const char *label, const char *target, IPTR id)
{
    spans[i].Start = strstr(paragraph, label) - paragraph;
    spans[i].Length = strlen(label);
    spans[i].Flags = 0;
    spans[i].Target = (CONST_STRPTR)target;
    spans[i].ID = id;
}

static void make_spans(void)
{
    span(0, "https://example.org/a/long/address/that/goes/over/several/lines/of/this/window?x=1&y=%2F",
         "https://example.org/a/long/address/that/goes/over/several/lines/of/this/window?x=1&y=%2F", 1);
    span(1, "Project website", "https://example.org/project", 2);
    span(2, "this site", "https://example.org/project", 3);
    span(3, "bang", "https://example.org/download?token=abc!", 4);
    span(4, "semicolon", "https://example.org/x;", 5);
}

static int fails;

static void expect(Object *o, const char *what, CONST_STRPTR text, ULONG count, ULONG want)
{
    ULONG r = DoMethod(o, MUIM_Linktext_SetContent, (IPTR)text, (ULONG)~0UL, (IPTR)spans, count);
    if (r != want)
    {
        printf("FAIL %s: status %lu, wanted %lu\n", what, (unsigned long)r, (unsigned long)want);
        fails++;
    }
    else
        printf("ok   %s\n", what);
}

/* Thirty short lines: more than the three the object shows. */
static char longtext[30 * 12];
static struct MUI_LinktextSpan nospans[1];

static Object *ev_view;

static void send(ULONG class, UWORD code, UWORD qual, WORD x, WORD y)
{
    struct IntuiMessage im;
    memset(&im, 0, sizeof(im));
    im.Class = class;
    im.Code = code;
    im.Qualifier = qual;
    im.MouseX = x;
    im.MouseY = y;
    DoMethod(ev_view, MUIM_HandleEvent, (IPTR)&im, MUIKEY_NONE);
}

static IPTR first_line(void)
{
    IPTR first = 0;
    get(ev_view, MUIA_Linktext_First, &first);
    return first;
}

static void result(const char *what, int ok)
{
    printf("%s %s\n", ok ? "ok  " : "FAIL", what);
    if (!ok)
        fails++;
}

/*
    Presses in the middle of the object, then lets "end" try to end the
    press without a release. A tick with the button held and the pointer
    below the object scrolls the text while a press is held, so an
    unchanged top line afterwards shows that the press has ended.
*/
static void press_ends(const char *what, Object *grp, void (*end)(Object *grp, WORD x, WORD y))
{
    IPTR left = 0, top = 0, width = 0, height = 0;
    WORD x, y, below;

    get(ev_view, MUIA_LeftEdge, &left);
    get(ev_view, MUIA_TopEdge, &top);
    get(ev_view, MUIA_Width, &width);
    get(ev_view, MUIA_Height, &height);
    x = left + width / 2;
    y = top + height / 2;
    below = top + height + 20;

    set(ev_view, MUIA_Linktext_First, 0);
    send(IDCMP_MOUSEBUTTONS, SELECTDOWN, IEQUALIFIER_LEFTBUTTON, x, y);
    end(grp, x, y);
    send(IDCMP_INTUITICKS, 0, IEQUALIFIER_LEFTBUTTON, x, below);
    result(what, first_line() == 0);
    send(IDCMP_MOUSEBUTTONS, SELECTUP, 0, x, y);
}

static void end_move(Object *grp, WORD x, WORD y) { send(IDCMP_MOUSEMOVE, 0, 0, x, y + 1); }
static void end_tick(Object *grp, WORD x, WORD y) { send(IDCMP_INTUITICKS, 0, 0, x, y); }
static void end_inactive(Object *grp, WORD x, WORD y) { send(IDCMP_INACTIVEWINDOW, 0, 0, x, y); }

static void end_disabled(Object *grp, WORD x, WORD y)
{
    set(ev_view, MUIA_Disabled, TRUE);
    set(ev_view, MUIA_Disabled, FALSE);
}

static void end_nested(Object *grp, WORD x, WORD y)
{
    set(grp, MUIA_Disabled, TRUE);
    set(grp, MUIA_Disabled, FALSE);
}

/*
    A Scrollbar registers the notification on its Prop child, so the
    checks that ask the scroller about its notifications use a Prop.
*/
static Object *make_app(Object **win, Object **grp, Object **view, Object **bar, BOOL bar_first, BOOL prop)
{
    *bar = prop ? PropObject, MUIA_Prop_Horiz, FALSE, End : ScrollbarObject, End;
    *view = MUI_NewObject(MUIC_Linktext,
        MUIA_Linktext_Scroller, (IPTR)*bar,
        MUIA_Linktext_Lines, 3,
        MUIA_Linktext_FixHeight, TRUE,
        TAG_DONE);
    if (*view == NULL)
    {
        MUI_DisposeObject(*bar);
        return NULL;
    }
    return ApplicationObject,
        MUIA_Application_Title, (IPTR)"Linktext check",
        SubWindow, (IPTR)(*win = WindowObject,
            MUIA_Window_Title, (IPTR)"Linktext check",
            WindowContents, (IPTR)(*grp = HGroup,
                Child, (IPTR)(bar_first ? *bar : *view),
                Child, (IPTR)(bar_first ? *view : *bar),
            End),
        End),
    End;
}

static void check_window(void)
{
    Object *app, *win, *grp, *view, *bar;
    IPTR open = FALSE, first = 0;
    int i;

    for (i = 0; i < 30; i++)
        sprintf(longtext + strlen(longtext), "line %d\n", i + 1);

    app = make_app(&win, &grp, &view, &bar, FALSE, TRUE);
    if (app == NULL)
    {
        result("window objects", 0);
        return;
    }
    ev_view = view;
    DoMethod(view, MUIM_Linktext_SetContent, (IPTR)longtext, (ULONG)~0UL, (IPTR)nospans, 0);
    set(win, MUIA_Window_Open, TRUE);
    get(win, MUIA_Window_Open, &open);
    if (!open)
    {
        result("window opens", 0);
        MUI_DisposeObject(app);
        return;
    }

    /* The control: a held press scrolls, so the test can see one. */
    {
        IPTR left = 0, top = 0, width = 0, height = 0;
        get(view, MUIA_LeftEdge, &left);
        get(view, MUIA_TopEdge, &top);
        get(view, MUIA_Width, &width);
        get(view, MUIA_Height, &height);
        set(view, MUIA_Linktext_First, 0);
        send(IDCMP_MOUSEBUTTONS, SELECTDOWN, IEQUALIFIER_LEFTBUTTON, left + width / 2, top + height / 2);
        send(IDCMP_INTUITICKS, 0, IEQUALIFIER_LEFTBUTTON, left + width / 2, top + height + 20);
        result("a held press scrolls below the object", first_line() == 1);
        send(IDCMP_MOUSEBUTTONS, SELECTUP, 0, left + width / 2, top + height / 2);
        send(IDCMP_INTUITICKS, 0, IEQUALIFIER_LEFTBUTTON, left + width / 2, top + height + 20);
        result("the release ends the press", first_line() == 1);
    }
    press_ends("mouse move without the button ends a press", grp, end_move);
    press_ends("tick without the button ends a press", grp, end_tick);
    press_ends("window deactivation ends a press", grp, end_inactive);
    press_ends("MUIA_Disabled ends a press", grp, end_disabled);
    press_ends("a disabled parent ends a press", grp, end_nested);

    /* The scroller notification exists only while the object is set up. */
    set(bar, MUIA_Prop_First, 2);
    get(view, MUIA_Linktext_First, &first);
    result("the scroller moves the text", first == 2);
    set(win, MUIA_Window_Open, FALSE);
    result("closing the window removes the scroller notification",
        DoMethod(bar, MUIM_KillNotifyObj, MUIA_Prop_First, (IPTR)view) == 0);
    set(win, MUIA_Window_Open, TRUE);
    set(bar, MUIA_Prop_First, 4);
    get(view, MUIA_Linktext_First, &first);
    result("reopening adds it again", first == 4);
    set(win, MUIA_Window_Open, FALSE);

    /* The scroller outlives the object and is used after it is gone. */
    DoMethod(grp, OM_REMMEMBER, (IPTR)view);
    MUI_DisposeObject(view);
    set(win, MUIA_Window_Open, TRUE);
    set(bar, MUIA_Prop_First, 1);
    result("the scroller works after the object is disposed", TRUE);
    set(win, MUIA_Window_Open, FALSE);
    MUI_DisposeObject(app);

    /* Repeated creation and disposal, with the scroller disposed first
       and last. */
    for (i = 0; i < 40; i++)
    {
        app = make_app(&win, &grp, &view, &bar, i & 1, i & 2);
        if (app == NULL)
            break;
        DoMethod(view, MUIM_Linktext_SetContent, (IPTR)longtext, (ULONG)~0UL, (IPTR)nospans, 0);
        set(win, MUIA_Window_Open, TRUE);
        set(bar, MUIA_Prop_First, i % 5);
        set(win, MUIA_Window_Open, FALSE);
        MUI_DisposeObject(app);
    }
    result("40 objects created, shown and disposed", i == 40);
}

static int check(void)
{
    Object *o = MUI_NewObject(MUIC_Linktext, TAG_DONE);
    if (o == NULL)
    {
        printf("FAIL no Linktext.mcc\n");
        return 1;
    }
    make_spans();
    expect(o, "valid content", (CONST_STRPTR)paragraph, 5, MUIV_Linktext_Status_OK);
    expect(o, "no content", NULL, 0, MUIV_Linktext_Status_OK);
    spans[4].Start = 100000;
    expect(o, "span past the end", (CONST_STRPTR)paragraph, 5, MUIV_Linktext_Status_Range);
    spans[4].Start = 0xFFFFFFF0;
    spans[4].Length = 0x20;
    expect(o, "span wrapping around", (CONST_STRPTR)paragraph, 5, MUIV_Linktext_Status_Range);
    make_spans();
    spans[1].Start = spans[0].Start + 1;
    expect(o, "overlapping spans", (CONST_STRPTR)paragraph, 5, MUIV_Linktext_Status_Order);
    make_spans();
    spans[0].Target = (CONST_STRPTR)"";
    expect(o, "empty target", (CONST_STRPTR)paragraph, 5, MUIV_Linktext_Status_Target);
    MUI_DisposeObject(o);
    check_window();
    return fails;
}

AROS_UFH3(static IPTR, action,
    AROS_UFHA(struct Hook *, hook, A0),
    AROS_UFHA(Object *, obj, A2),
    AROS_UFHA(struct MUI_LinktextAction *, a, A1))
{
    AROS_USERFUNC_INIT

    printf("%s link %lu id %lu length %lu: %s\n",
        a->Action == MUIV_Linktext_Action_Open ? "open" : "copy",
        (unsigned long)a->Link, (unsigned long)a->ID,
        (unsigned long)a->TargetLength, (const char *)a->Target);
    fflush(stdout);
    return a->Action == MUIV_Linktext_Action_Open;

    AROS_USERFUNC_EXIT
}

int main(int argc, char **argv)
{
    static struct Hook hook;
    Object *app, *win, *view, *bar;
    ULONG sigs = 0;

    if (argc > 1)
        return check();

    make_spans();
    hook.h_Entry = (HOOKFUNC)action;
    bar = ScrollbarObject, End;
    app = ApplicationObject,
        MUIA_Application_Title, (IPTR)"Linktext test",
        SubWindow, (IPTR)(win = WindowObject,
            MUIA_Window_Title, (IPTR)"Linktext",
            WindowContents, (IPTR)(HGroup,
                MUIA_Group_Spacing, 0,
                Child, (IPTR)(view = MUI_NewObject(MUIC_Linktext,
                    MUIA_Frame, MUIV_Frame_ReadList,
                    MUIA_Background, (IPTR)MUII_ReadListBack,
                    MUIA_CycleChain, 1,
                    MUIA_Linktext_ActionHook, (IPTR)&hook,
                    MUIA_Linktext_Scroller, (IPTR)bar,
                    MUIA_Linktext_Lines, 8,
                    TAG_DONE)),
                Child, (IPTR)bar,
            End),
        End),
    End;
    if (app == NULL)
    {
        printf("no window: is Linktext.mcc installed?\n");
        return 20;
    }
    if (DoMethod(view, MUIM_Linktext_SetContent, (IPTR)paragraph, (ULONG)~0UL, (IPTR)spans, 5) != MUIV_Linktext_Status_OK)
        printf("the content was refused\n");
    DoMethod(win, MUIM_Notify, MUIA_Window_CloseRequest, TRUE, (IPTR)app, 2,
        MUIM_Application_ReturnID, MUIV_Application_ReturnID_Quit);
    set(win, MUIA_Window_Open, TRUE);
    while (DoMethod(app, MUIM_Application_NewInput, (IPTR)&sigs) != (ULONG)MUIV_Application_ReturnID_Quit)
        if (sigs)
            sigs = Wait(sigs | SIGBREAKF_CTRL_C);
    MUI_DisposeObject(app);
    return 0;
}
