/*
    Copyright (C) 2026, The AROS Development Team. All rights reserved.

    MUIA_Levelmeter_Label: three Needle style level meters, with a label,
    without one and with a label that is too long for its field, and a
    slider that moves them.

    levelmeterlabel CHECK runs the checks that need no user and prints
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

static Object *Meter(CONST_STRPTR label)
{
    return LevelmeterObject,
        MUIA_Numeric_Min, 0,
        MUIA_Numeric_Max, 100,
        MUIA_Numeric_Value, 40,
        label ? MUIA_Levelmeter_Label : TAG_IGNORE, (IPTR) label,
        End;
}

static BOOL Same(CONST_STRPTR a, CONST_STRPTR b)
{
    return a && b && !strcmp(a, b);
}

/* Number of pixels that differ between two objects of the same size;
 * -1 when the sizes differ. */
static LONG Differ(Object *a, Object *b)
{
    LONG w = _mwidth(a), h = _mheight(a), x, y, n = 0;

    if (w != _mwidth(b) || h != _mheight(b))
        return -1;
    for (y = 0; y < h; y++)
        for (x = 0; x < w; x++)
            if (ReadPixel(_rp(a), _mleft(a) + x, _mtop(a) + y)
                != ReadPixel(_rp(b), _mleft(b) + x, _mtop(b) + y))
                n++;
    return n;
}

static void RunChecks(Object *with, Object *without, Object *longer)
{
    char text[8];

    Check(Same((CONST_STRPTR) XGET(with, MUIA_Levelmeter_Label), "Left"),
        "MUIA_Levelmeter_Label reads back");
    Check(XGET(without, MUIA_Levelmeter_Label) == 0,
        "no label by default");
    Check(Same((CONST_STRPTR) XGET(longer, MUIA_Levelmeter_Label),
        "A much longer l"), "a long label is kept up to 15 characters");

    Check(XGET(with, MUIA_Width) == XGET(without, MUIA_Width),
        "a label does not change the width");
    Check(XGET(longer, MUIA_Width) == XGET(without, MUIA_Width),
        "a long label does not change the width");

    Check(Differ(with, without) != 0, "the label is drawn");

    /* The object keeps its own copy. */
    strcpy(text, "Right");
    set(without, MUIA_Levelmeter_Label, (IPTR) text);
    strcpy(text, "xxxxx");
    Check(Same((CONST_STRPTR) XGET(without, MUIA_Levelmeter_Label),
        "Right"), "the label is copied");
    Check(Differ(with, without) != 0, "two labels are drawn differently");

    set(without, MUIA_Levelmeter_Label, (IPTR) "Left");
    Check(Differ(with, without) == 0,
        "the same label and value give the same drawing");

    set(with, MUIA_Levelmeter_Label, NULL);
    set(without, MUIA_Levelmeter_Label, (IPTR) "");
    Check(XGET(with, MUIA_Levelmeter_Label) == 0, "NULL removes the label");
    Check(XGET(without, MUIA_Levelmeter_Label) == 0,
        "an empty string removes the label");
    Check(Differ(with, without) == 0,
        "without labels the drawings are the same");
    Check(Differ(with, longer) != 0,
        "a meter with a label differs from one without");

    set(with, MUIA_Levelmeter_Label, (IPTR) "Left");
}

int main(int argc, char **argv)
{
    Object *app, *win, *slider, *with, *without, *longer;
    BOOL check = argc > 1 && !stricmp(argv[1], "CHECK");
    ULONG sigs = 0;

    with = Meter("Left");
    without = Meter(NULL);
    longer = Meter("A much longer label");

    app = ApplicationObject,
        MUIA_Application_Title, (IPTR) "levelmeterlabel",
        MUIA_Application_Base, (IPTR) "LEVELMETERLABEL",
        SubWindow, (IPTR) (win = WindowObject,
            MUIA_Window_Title, (IPTR) "MUIA_Levelmeter_Label",
            MUIA_Window_ID, MAKE_ID('L', 'M', 'L', 'B'),
            WindowContents, (IPTR) (VGroup,
                Child, (IPTR) (slider = SliderObject,
                    MUIA_CycleChain, TRUE,
                    MUIA_Numeric_Min, 0,
                    MUIA_Numeric_Max, 100,
                    MUIA_Numeric_Value, 40,
                    End),
                Child, (IPTR) (HGroup,
                    Child, (IPTR) HVSpace,
                    Child, (IPTR) with,
                    Child, (IPTR) without,
                    Child, (IPTR) longer,
                    Child, (IPTR) HVSpace,
                    End),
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
    DoMethod(slider, MUIM_Notify, MUIA_Numeric_Value, MUIV_EveryTime,
        (IPTR) with, 3, MUIM_NoNotifySet, MUIA_Numeric_Value,
        MUIV_TriggerValue);
    DoMethod(slider, MUIM_Notify, MUIA_Numeric_Value, MUIV_EveryTime,
        (IPTR) without, 3, MUIM_NoNotifySet, MUIA_Numeric_Value,
        MUIV_TriggerValue);
    DoMethod(slider, MUIM_Notify, MUIA_Numeric_Value, MUIV_EveryTime,
        (IPTR) longer, 3, MUIM_NoNotifySet, MUIA_Numeric_Value,
        MUIV_TriggerValue);

    set(win, MUIA_Window_Open, TRUE);
    if (!XGET(win, MUIA_Window_Open))
    {
        printf("Cannot open the window\n");
        MUI_DisposeObject(app);
        return RETURN_FAIL;
    }

    if (check)
    {
        RunChecks(with, without, longer);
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
