/*
    Copyright (C) 2026, The AROS Development Team. All rights reserved.

    Lamp.mcc in a frame: a flat lamp and an LED lamp of every size, each
    in a text frame. The flat lamp must stay inside its frame.

    lampflat CHECK compares the frames of the flat lamps with those of the
    LED lamps, which draw inside the object only, and prints "PASS n of n"
    or the failed checks; the return code is 0 or 20. The checks read the
    pixels of the window, which must not be covered while they run.
*/

#include <exec/types.h>
#include <dos/dos.h>
#include <libraries/mui.h>
#include <mui/Lamp_mcc.h>

#include <proto/exec.h>
#include <proto/dos.h>
#include <proto/graphics.h>
#include <proto/intuition.h>
#include <proto/muimaster.h>
#include <clib/alib_protos.h>

#include <stdio.h>
#include <string.h>

#define TYPES 5

static CONST_STRPTR type_names[TYPES] =
{
    "Tiny", "Small", "Medium", "Big", "Huge"
};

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

static Object *Lamp(LONG type, LONG style)
{
    return LampObject,
        TextFrame,
        MUIA_Lamp_Type, type,
        MUIA_Lamp_Style, style,
        MUIA_Lamp_Color, MUIV_Lamp_Color_FatalError,
        End;
}

/* Number of pixels of the frame, the part of the object outside its
 * inner area, that differ between two objects of the same size; -1 when
 * the sizes differ. */
static LONG FrameDiffers(Object *a, Object *b)
{
    LONG w = _width(a), h = _height(a), x, y, n = 0;

    if (w != _width(b) || h != _height(b)
        || _mwidth(a) != _mwidth(b) || _mheight(a) != _mheight(b))
        return -1;

    for (y = 0; y < h; y++)
    {
        for (x = 0; x < w; x++)
        {
            if (_left(a) + x >= _mleft(a) && _left(a) + x <= _mright(a)
                && _top(a) + y >= _mtop(a) && _top(a) + y <= _mbottom(a))
                continue;
            if (ReadPixel(_rp(a), _left(a) + x, _top(a) + y)
                != ReadPixel(_rp(b), _left(b) + x, _top(b) + y))
                n++;
        }
    }
    return n;
}

int main(int argc, char **argv)
{
    Object *app, *win, *flat[TYPES], *led[TYPES], *group;
    BOOL check = argc > 1 && !stricmp(argv[1], "CHECK");
    ULONG sigs = 0;
    char what[64];
    LONG i;

    group = ColGroup(3), End;
    if (!group)
    {
        printf("Cannot create the group\n");
        return RETURN_FAIL;
    }

    for (i = 0; i < TYPES; i++)
    {
        flat[i] = Lamp(i, MUIV_Lamp_Style_Flat);
        led[i] = Lamp(i, MUIV_Lamp_Style_LED);
        if (!flat[i] || !led[i])
        {
            printf("Cannot create the lamps\n");
            return RETURN_FAIL;
        }
        DoMethod(group, OM_ADDMEMBER, (IPTR) Label(type_names[i]));
        DoMethod(group, OM_ADDMEMBER, (IPTR) flat[i]);
        DoMethod(group, OM_ADDMEMBER, (IPTR) led[i]);
    }

    app = ApplicationObject,
        MUIA_Application_Title, (IPTR) "lampflat",
        MUIA_Application_Base, (IPTR) "LAMPFLAT",
        SubWindow, (IPTR) (win = WindowObject,
            MUIA_Window_Title, (IPTR) "Lamp.mcc in a frame",
            MUIA_Window_ID, MAKE_ID('L', 'M', 'P', 'F'),
            WindowContents, (IPTR) (HGroup,
                Child, (IPTR) group,
                Child, (IPTR) HSpace(0),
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
        for (i = 0; i < TYPES; i++)
        {
            snprintf(what, sizeof(what),
                "%s: the flat lamp leaves its frame as it is",
                type_names[i]);
            Check(FrameDiffers(flat[i], led[i]) == 0, what);
        }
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
