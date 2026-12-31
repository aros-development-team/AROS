/*
    Copyright (C) 2026, The AROS Development Team. All rights reserved.

    MUIM_TextEditor_InsertText reports whether the text was inserted. An
    import hook that returns no line rejects it: the text and the cursor
    stay as they were and the undo buffer gets no step.
*/

#include <exec/types.h>
#include <dos/dos.h>
#include <utility/hooks.h>
#include <libraries/mui.h>
#include <mui/TextEditor_mcc.h>
#include <proto/exec.h>
#include <proto/intuition.h>
#include <proto/muimaster.h>
#include <clib/alib_protos.h>

#include <stdio.h>
#include <string.h>

#define TEXT "one\ntwo\nthree"

static ULONG calls, failures;

static IPTR Reject(struct Hook *hook, APTR object, APTR message)
{
    calls++;
    return 0;
}

static void Check(BOOL ok, CONST_STRPTR what)
{
    printf("%s: %s\n", ok ? "PASS" : "FAIL", what);
    if (!ok)
        failures++;
}

static BOOL Contains(Object *editor, CONST_STRPTR expected)
{
    STRPTR text = (STRPTR)DoMethod(editor, MUIM_TextEditor_ExportText);
    BOOL same = text && strcmp(text, expected) == 0;

    if (!same)
        printf("text is \"%s\"\n", text ? text : (STRPTR)"(null)");
    FreeVec(text);
    return same;
}

static BOOL CursorAt(Object *editor, ULONG x, ULONG y)
{
    ULONG cx = XGET(editor, MUIA_TextEditor_CursorX);
    ULONG cy = XGET(editor, MUIA_TextEditor_CursorY);

    if (cx != x || cy != y)
        printf("cursor is at %lu,%lu\n", (unsigned long)cx, (unsigned long)cy);
    return cx == x && cy == y;
}

int main(void)
{
    struct Hook reject = { { NULL, NULL }, HookEntry, (HOOKFUNC)Reject, NULL };
    static const LONG positions[] = { MUIV_TextEditor_InsertText_Top,
        MUIV_TextEditor_InsertText_Cursor, MUIV_TextEditor_InsertText_Bottom };
    Object *app, *win, *editor;
    ULONG i;

    app = ApplicationObject,
        MUIA_Application_Title, (IPTR)"texteditorinsert",
        MUIA_Application_Base, (IPTR)"TEXTEDITORINSERT",
        SubWindow, (IPTR)(win = (Object *)(WindowObject,
            MUIA_Window_Title, (IPTR)"texteditorinsert",
            WindowContents, (IPTR)(VGroup,
                Child, (IPTR)(editor = MUI_NewObject(MUIC_TextEditor,
                    MUIA_TextEditor_Contents, (IPTR)TEXT,
                    TAG_DONE)),
            End),
        End)),
    End;
    if (!app)
    {
        printf("FAIL: no application object\n");
        return RETURN_FAIL;
    }
    set(win, MUIA_Window_Open, TRUE);
    Check(XGET(win, MUIA_Window_Open), "the window is open");
    Check(Contains(editor, TEXT), "the initial text");

    set(editor, MUIA_TextEditor_ImportHook, (IPTR)&reject);
    for (i = 0; i < sizeof(positions) / sizeof(positions[0]); i++)
    {
        /* neither the top nor the bottom */
        SetAttrs(editor, MUIA_TextEditor_CursorY, 1,
            MUIA_TextEditor_CursorX, 2, TAG_DONE);
        Check(CursorAt(editor, 2, 1), "the cursor is in the second line");
        calls = 0;
        Check(DoMethod(editor, MUIM_TextEditor_InsertText, (IPTR)"rejected",
            positions[i]) == FALSE, "a rejected text is reported");
        Check(calls == 1, "the hook is called once");
        Check(Contains(editor, TEXT), "the text is unchanged");
        Check(CursorAt(editor, 2, 1), "the cursor is where it was");
        Check(!XGET(editor, MUIA_TextEditor_UndoAvailable), "nothing to undo");
    }

    set(editor, MUIA_TextEditor_ImportHook, MUIV_TextEditor_ImportHook_Plain);
    Check(DoMethod(editor, MUIM_TextEditor_InsertText, (IPTR)"-",
        MUIV_TextEditor_InsertText_Cursor) == TRUE, "an inserted text is reported");
    Check(Contains(editor, "one\ntw-o\nthree"), "the text is inserted at the cursor");
    Check(CursorAt(editor, 3, 1), "the cursor is behind it");
    Check(XGET(editor, MUIA_TextEditor_UndoAvailable), "it can be undone");

    set(win, MUIA_Window_Open, FALSE);
    MUI_DisposeObject(app);

    printf("%lu failures\n", (unsigned long)failures);
    return failures ? RETURN_FAIL : RETURN_OK;
}
