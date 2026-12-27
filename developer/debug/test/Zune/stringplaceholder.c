/*
    Copyright (C) 2026, The AROS Development Team. All rights reserved.

    MUIA_String_Placeholder: a window with empty string objects that show
    a hint until they become active or get contents: left aligned, centred,
    right aligned, a hint longer than the field, a secret field and a field
    without a hint.

    stringplaceholder CHECK runs the checks that need no user and prints
    "PASS n of n" or the failed checks; the return code is 0 or 20. The
    checks that compare drawings read the pixels of the window, which must
    not be covered while they run.
*/

#include <exec/types.h>
#include <exec/memory.h>
#include <dos/dos.h>
#include <libraries/mui.h>

#include <proto/exec.h>
#include <proto/dos.h>
#include <proto/graphics.h>
#include <proto/intuition.h>
#include <proto/muimaster.h>
#include <clib/alib_protos.h>

#include <stdio.h>
#include <string.h>

static CONST_STRPTR hint = "Search packages";
static CONST_STRPTR other_hint = "Type a name";
static CONST_STRPTR long_hint =
    "A hint that is much longer than the field it is shown in can ever be";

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

static Object *Field(CONST_STRPTR placeholder, LONG format, BOOL secret)
{
    return StringObject,
        StringFrame,
        MUIA_CycleChain, 1,
        MUIA_String_Format, format,
        MUIA_String_Secret, secret,
        placeholder ? MUIA_String_Placeholder : TAG_IGNORE,
            (IPTR) placeholder,
        End;
}

static BOOL Same(CONST_STRPTR a, CONST_STRPTR b)
{
    return a && b && !strcmp(a, b);
}

/* The pixels inside an object, one pen or colour value each. */
static ULONG *Pixels(Object *obj, ULONG *count)
{
    LONG w = _mwidth(obj), h = _mheight(obj), x, y;
    ULONG *pix;

    *count = 0;
    if (w <= 0 || h <= 0)
        return NULL;
    pix = AllocVec(w * h * sizeof(ULONG), MEMF_ANY);
    if (!pix)
        return NULL;
    for (y = 0; y < h; y++)
        for (x = 0; x < w; x++)
            pix[y * w + x] =
                ReadPixel(_rp(obj), _mleft(obj) + x, _mtop(obj) + y);
    *count = w * h;
    return pix;
}

/* Number of pixels that differ between two objects of the same size, or
 * between an object and an earlier copy of its pixels; -1 on failure. */
static LONG Differ(Object *a, Object *b, ULONG *before, ULONG before_count)
{
    ULONG ca, cb = before_count, i;
    ULONG *pa = Pixels(a, &ca), *pb = b ? Pixels(b, &cb) : before;
    LONG n = -1;

    if (pa && pb && ca == cb)
    {
        n = 0;
        for (i = 0; i < ca; i++)
            if (pa[i] != pb[i])
                n++;
    }
    FreeVec(pa);
    if (b)
        FreeVec(pb);
    return n;
}

static void RunChecks(Object *win, Object *with, Object *without)
{
    ULONG *active_pix, active_count;

    Check(Same((CONST_STRPTR) XGET(with, MUIA_String_Placeholder), hint),
        "MUIA_String_Placeholder reads back");
    Check(Same((CONST_STRPTR) XGET(with, MUIA_String_InactiveContents),
        hint), "MUIA_String_InactiveContents reads the same string");
    Check(XGET(without, MUIA_String_Placeholder) == 0,
        "no placeholder by default");
    Check(Same((CONST_STRPTR) XGET(with, MUIA_String_Contents), ""),
        "the contents stay empty");

    Check(Differ(with, without, NULL, 0) > 0,
        "empty and inactive: the placeholder is drawn");

    set(with, MUIA_String_Placeholder, NULL);
    Check(Differ(with, without, NULL, 0) == 0,
        "placeholder set to NULL: drawn like a field without one");

    set(with, MUIA_String_InactiveContents, (IPTR) other_hint);
    Check(Same((CONST_STRPTR) XGET(with, MUIA_String_Placeholder),
        other_hint), "set through MUIA_String_InactiveContents reads back");
    Check(Differ(with, without, NULL, 0) > 0,
        "a placeholder set on a shown object is drawn");
    set(with, MUIA_String_Placeholder, (IPTR) hint);

    /* Contents replace the placeholder. */
    set(with, MUIA_String_Contents, (IPTR) "abc");
    set(without, MUIA_String_Contents, (IPTR) "abc");
    Check(Differ(with, without, NULL, 0) == 0,
        "with contents: drawn like a field without a placeholder");
    set(with, MUIA_String_Contents, (IPTR) "");
    set(without, MUIA_String_Contents, (IPTR) "");
    Check(Differ(with, without, NULL, 0) > 0,
        "contents removed: the placeholder is drawn again");
    Check(Same((CONST_STRPTR) XGET(with, MUIA_String_Contents), ""),
        "the contents are empty again, not the placeholder");

    /* An active object does not show it: removing the placeholder must
     * not change the drawing. */
    set(win, MUIA_Window_ActiveObject, (IPTR) with);
    active_pix = Pixels(with, &active_count);
    Check(active_pix != NULL, "pixels of the active object");
    Check(Differ(with, without, NULL, 0) > 0,
        "the active object differs from an inactive one");
    set(with, MUIA_String_Placeholder, NULL);
    Check(Differ(with, NULL, active_pix, active_count) == 0,
        "active: the drawing is the same without the placeholder");
    set(with, MUIA_String_Placeholder, (IPTR) hint);
    Check(Differ(with, NULL, active_pix, active_count) == 0,
        "active: the drawing is the same with the placeholder again");
    FreeVec(active_pix);

    /* Back to inactive: shown again. */
    set(win, MUIA_Window_ActiveObject, (IPTR) without);
    set(win, MUIA_Window_ActiveObject, MUIV_Window_ActiveObject_None);
    Check(Differ(with, without, NULL, 0) > 0,
        "inactive again: the placeholder is drawn");
}

int main(int argc, char **argv)
{
    Object *app, *win, *with, *without, *centred, *right, *longer, *secret;
    BOOL check = argc > 1 && !stricmp(argv[1], "CHECK");
    ULONG sigs = 0;

    with = Field(hint, MUIV_String_Format_Left, FALSE);
    without = Field(NULL, MUIV_String_Format_Left, FALSE);
    centred = Field("Centred hint", MUIV_String_Format_Center, FALSE);
    right = Field("Right aligned hint", MUIV_String_Format_Right, FALSE);
    longer = Field(long_hint, MUIV_String_Format_Left, FALSE);
    secret = Field("Password", MUIV_String_Format_Left, TRUE);

    app = ApplicationObject,
        MUIA_Application_Title, (IPTR) "stringplaceholder",
        MUIA_Application_Base, (IPTR) "STRINGPLACEHOLDER",
        SubWindow, (IPTR) (win = WindowObject,
            MUIA_Window_Title, (IPTR) "MUIA_String_Placeholder",
            MUIA_Window_ID, MAKE_ID('S', 'P', 'L', 'H'),
            MUIA_Window_Width, 320,
            WindowContents, (IPTR) (ColGroup(2),
                Child, (IPTR) Label2("Left"),
                Child, (IPTR) with,
                Child, (IPTR) Label2("No hint"),
                Child, (IPTR) without,
                Child, (IPTR) Label2("Centred"),
                Child, (IPTR) centred,
                Child, (IPTR) Label2("Right"),
                Child, (IPTR) right,
                Child, (IPTR) Label2("Too long"),
                Child, (IPTR) longer,
                Child, (IPTR) Label2("Secret"),
                Child, (IPTR) secret,
                End),
            End),
        End;

    if (!app)
    {
        printf("Cannot create the application\n");
        return RETURN_FAIL;
    }

    DoMethod(win, MUIM_Notify, MUIA_Window_CloseRequest, TRUE,
        (IPTR) app, 2, MUIM_Application_ReturnID,
        MUIV_Application_ReturnID_Quit);

    set(win, MUIA_Window_Open, TRUE);
    if (!XGET(win, MUIA_Window_Open))
    {
        printf("Cannot open the window\n");
        MUI_DisposeObject(app);
        return RETURN_FAIL;
    }

    if (check)
    {
        set(win, MUIA_Window_ActiveObject, MUIV_Window_ActiveObject_None);
        RunChecks(win, with, without);
    }
    else
    {
        while ((LONG) DoMethod(app, MUIM_Application_NewInput, (IPTR) &sigs)
            != (LONG) MUIV_Application_ReturnID_Quit)
        {
            if (sigs)
            {
                sigs = Wait(sigs | SIGBREAKF_CTRL_C);
                if (sigs & SIGBREAKF_CTRL_C)
                    break;
            }
        }
    }

    MUI_DisposeObject(app);

    if (check)
    {
        if (failed)
        {
            printf("FAILED %ld of %ld\n", (long) failed, (long) checks);
            return RETURN_FAIL;
        }
        printf("PASS %ld of %ld\n", (long) checks, (long) checks);
    }
    return RETURN_OK;
}
