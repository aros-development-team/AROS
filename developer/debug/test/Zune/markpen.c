/*
    Copyright (C) 2026, The AROS Development Team. All rights reserved.

    The mark pen of a window. Zune gives every object the pens of its window
    in _pens(obj). MPEN_MARK is by default the system pen HIGHLIGHTTEXTPEN.

    The test opens a screen of its own on which each system pen used by Zune
    has a different number, opens a window there twice and compares the pens
    of an object in it with the pens of the screen. It prints "PASS n of n"
    or the failed checks; the return code is 0 or 20.
*/

#include <exec/types.h>
#include <dos/dos.h>
#include <intuition/screens.h>
#include <libraries/mui.h>

#include <proto/exec.h>
#include <proto/intuition.h>
#include <proto/muimaster.h>
#include <clib/alib_protos.h>

#include <stdio.h>

static const struct
{
    const char *name;
    LONG mui, system;
} pens[] =
{
    { "MPEN_SHINE",      MPEN_SHINE,      SHINEPEN },
    { "MPEN_SHADOW",     MPEN_SHADOW,     SHADOWPEN },
    { "MPEN_BACKGROUND", MPEN_BACKGROUND, BACKGROUNDPEN },
    { "MPEN_TEXT",       MPEN_TEXT,       TEXTPEN },
    { "MPEN_FILL",       MPEN_FILL,       FILLPEN },
    { "MPEN_MARK",       MPEN_MARK,       HIGHLIGHTTEXTPEN },
};

#define PENS (sizeof(pens) / sizeof(pens[0]))

int main(void)
{
    /* DETAIL, BLOCK, TEXT, SHINE, SHADOW, FILL, FILLTEXT, BACKGROUND,
     * HIGHLIGHTTEXT */
    UWORD system_pens[] = { 0, 1, 1, 2, 3, 4, 5, 0, 6, (UWORD) ~0 };
    struct Screen *screen;
    struct DrawInfo *info = NULL;
    Object *app = NULL, *win, *text;
    LONG checks = 0, failed = 0, round;
    ULONG i;

    screen = OpenScreenTags(NULL,
        SA_LikeWorkbench, TRUE,
        SA_Title, (IPTR) "Zune mark pen test",
        SA_Pens, (IPTR) system_pens,
        TAG_DONE);
    if (screen)
        info = GetScreenDrawInfo(screen);
    if (info)
        app = ApplicationObject,
            MUIA_Application_Title, (IPTR) "markpen",
            MUIA_Application_Base, (IPTR) "MARKPEN",
            SubWindow, (IPTR) (win = WindowObject,
                MUIA_Window_Title, (IPTR) "Mark pen",
                MUIA_Window_Screen, (IPTR) screen,
                WindowContents, (IPTR) (VGroup,
                    Child, (IPTR) (text = TextObject,
                        MUIA_Text_Contents, (IPTR) "Mark pen",
                        End),
                    End),
                End),
            End;

    if (!app)
    {
        printf("Cannot create the screen or the application\n");
        failed++;
    }
    else for (round = 1; round <= 2; round++)
    {
        set(win, MUIA_Window_Open, TRUE);
        if (!XGET(win, MUIA_Window_Open))
        {
            printf("Cannot open the window, round %d\n", (int) round);
            failed++;
            break;
        }
        for (i = 0; i < PENS; i++)
        {
            LONG is = MUIPEN(_pens(text)[pens[i].mui]);
            LONG should = info->dri_Pens[pens[i].system];

            checks++;
            if (is != should)
            {
                failed++;
                printf("FAIL round %d: %s is pen %d, expected %d\n",
                    (int) round, pens[i].name, (int) is, (int) should);
            }
        }
        set(win, MUIA_Window_Open, FALSE);
    }

    if (app)
        MUI_DisposeObject(app);
    if (info)
        FreeScreenDrawInfo(screen, info);
    if (screen)
        CloseScreen(screen);

    if (!failed)
        printf("PASS %d of %d\n", (int) checks, (int) checks);
    return failed ? RETURN_FAIL : RETURN_OK;
}
