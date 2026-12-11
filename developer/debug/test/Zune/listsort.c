/*
    Copyright (C) 2026, The AROS Development Team. All rights reserved.

    Sorting a list by a column: MUIA_List_SortColumn, MUIA_List_TitleClick
    and the SORTABLE and ORDER keywords of MUIA_List_Format.

    The window shows two lists of the same files. The left one has no
    compare hook: a click on a column title sorts by the text of that
    column. The right one has a compare hook that reads
    MUIA_List_SortColumn and compares the sizes as numbers. The column
    "Size" starts in descending order. The line below the lists shows the
    last title click and the sort column.

    listsort CHECK runs the checks that need no user and prints
    "PASS n of n" or the failed checks; the return code is 0 or 20.
*/

#include <exec/types.h>
#include <dos/dos.h>
#include <utility/hooks.h>
#include <libraries/mui.h>

#include <proto/exec.h>
#include <proto/dos.h>
#include <proto/intuition.h>
#include <proto/utility.h>
#include <proto/muimaster.h>
#include <clib/alib_protos.h>

#include <stdio.h>
#include <string.h>

struct File
{
    CONST_STRPTR name;
    LONG size;
    CONST_STRPTR kind;
    char size_text[16];
};

/* The names carry a format code to show that it is not sorted by. */
static struct File files[] =
{
    { "\033bReadMe", 2048, "Text" },
    { "icon.info", 912, "Icon" },
    { "Archive.lha", 150000, "Archive" },
    { "notes.txt", 77, "Text" },
    { "Backup.lha", 9, "Archive" },
    { "picture.png", 30100, "Picture" },
    { "alpha.txt", 500, "Text" },
};

#define FILES ((LONG) (sizeof(files) / sizeof(files[0])))

static CONST_STRPTR format = "SORTABLE BAR,SORTABLE ORDER=DESC BAR,SORTABLE";

static LONG checks, failed;
static Object *status;
static char status_text[80];

static void Check(BOOL ok, CONST_STRPTR what)
{
    checks++;
    if (!ok)
    {
        failed++;
        printf("FAIL %s\n", what);
    }
}

AROS_UFH3S(IPTR, DisplayFunc,
    AROS_UFHA(struct Hook *, hook, A0),
    AROS_UFHA(STRPTR *, strings, A2),
    AROS_UFHA(struct File *, file, A1))
{
    AROS_USERFUNC_INIT

    if (file)
    {
        snprintf(file->size_text, sizeof(file->size_text), "%ld",
            (long) file->size);
        strings[0] = (STRPTR) file->name;
        strings[1] = file->size_text;
        strings[2] = (STRPTR) file->kind;
    }
    else
    {
        strings[0] = "Name";
        strings[1] = "Size";
        strings[2] = "Kind";
    }
    return 0;

    AROS_USERFUNC_EXIT
}

/* Compare by the sort column of the list, sizes as numbers. h_Data is the
 * list. The list reverses the result for a descending column itself. */
AROS_UFH3S(LONG, CompareFunc,
    AROS_UFHA(struct Hook *, hook, A0),
    AROS_UFHA(struct File *, f2, A2),
    AROS_UFHA(struct File *, f1, A1))
{
    AROS_USERFUNC_INIT

    switch ((LONG) XGET((Object *) hook->h_Data, MUIA_List_SortColumn))
    {
    case 1:
        return f1->size < f2->size ? -1 : f1->size > f2->size ? 1 : 0;
    case 2:
        return Stricmp(f1->kind, f2->kind);
    default:
        /* Skip the format code of the first name */
        return Stricmp(f1->name[0] == '\033' ? f1->name + 2 : f1->name,
            f2->name[0] == '\033' ? f2->name + 2 : f2->name);
    }

    AROS_USERFUNC_EXIT
}

AROS_UFH3S(void, StatusFunc,
    AROS_UFHA(struct Hook *, hook, A0),
    AROS_UFHA(Object *, list, A2),
    AROS_UFHA(IPTR *, args, A1))
{
    AROS_USERFUNC_INIT

    snprintf(status_text, sizeof(status_text),
        "%s list: title click %ld, sort column %ld",
        (CONST_STRPTR) args[0],
        (long) (LONG) XGET(list, MUIA_List_TitleClick),
        (long) (LONG) XGET(list, MUIA_List_SortColumn));
    set(status, MUIA_Text_Contents, (IPTR) status_text);

    AROS_USERFUNC_EXIT
}

static struct Hook display_hook, compare_hook, status_hook;

static Object *FileList(BOOL with_compare)
{
    Object *list = ListObject,
        InputListFrame,
        MUIA_List_Format, (IPTR) format,
        MUIA_List_Title, TRUE,
        MUIA_List_DisplayHook, (IPTR) &display_hook,
        with_compare ? MUIA_List_CompareHook : TAG_IGNORE,
            (IPTR) &compare_hook,
        End;
    LONG i;

    if (list)
    {
        if (with_compare)
            compare_hook.h_Data = list;
        for (i = 0; i < FILES; i++)
            DoMethod(list, MUIM_List_InsertSingle, (IPTR) &files[i],
                MUIV_List_Insert_Bottom);
    }
    return list;
}

/* The files of a list in order, as their indices in files[], e.g.
 * "2401536". */
static CONST_STRPTR Order(Object *list)
{
    static char order[FILES + 1];
    struct File *file;
    LONG i;

    for (i = 0; i < FILES; i++)
    {
        file = NULL;
        DoMethod(list, MUIM_List_GetEntry, i, (IPTR) &file);
        order[i] = file ? '0' + (char) (file - files) : '?';
    }
    order[FILES] = '\0';
    return order;
}

static void CheckOrder(Object *list, CONST_STRPTR expected, CONST_STRPTR what)
{
    CONST_STRPTR order = Order(list);

    checks++;
    if (strcmp(order, expected))
    {
        failed++;
        printf("FAIL %s: order %s, expected %s\n", what, order, expected);
    }
}

static void RunChecks(Object *text_list, Object *hook_list)
{
    struct File *file = NULL;

    Check((LONG) XGET(text_list, MUIA_List_SortColumn) == -1,
        "MUIA_List_SortColumn is -1 by default");
    Check((LONG) XGET(text_list, MUIA_List_TitleClick) == -1,
        "MUIA_List_TitleClick is -1 before a click");
    CheckOrder(text_list, "0123456", "as inserted");

    /* No compare hook: by the text of the sort column. */
    set(text_list, MUIA_List_SortColumn, 0);
    Check((LONG) XGET(text_list, MUIA_List_SortColumn) == 0,
        "MUIA_List_SortColumn reads back");
    CheckOrder(text_list, "0123456", "setting the sort column does not sort");
    DoMethod(text_list, MUIM_List_Sort);
    /* alpha.txt Archive.lha Backup.lha icon.info notes.txt picture.png
     * ReadMe: without regard to case or the format code */
    CheckOrder(text_list, "6241350", "by name, ascending");

    set(text_list, MUIA_List_SortColumn, 2);
    DoMethod(text_list, MUIM_List_Sort);
    /* Archive, Archive, Icon, Picture, Text, Text, Text: equal kinds keep
     * the order by name */
    CheckOrder(text_list, "2415630", "by kind, stable");

    set(text_list, MUIA_List_SortColumn, 1);
    DoMethod(text_list, MUIM_List_Sort);
    /* ORDER=DESC, as text: 912 9 77 500 30100 2048 150000 */
    CheckOrder(text_list, "1436502", "by size as text, descending");

    /* The active entry follows its file. */
    set(text_list, MUIA_List_Active, 0);
    set(text_list, MUIA_List_SortColumn, 0);
    DoMethod(text_list, MUIM_List_Sort);
    DoMethod(text_list, MUIM_List_GetEntry, MUIV_List_GetEntry_Active,
        (IPTR) &file);
    Check(file == &files[1], "the active entry follows its entry");
    Check((LONG) XGET(text_list, MUIA_List_Active) == 3,
        "the active index is the new position");

    set(text_list, MUIA_List_SortColumn, 7);
    Check((LONG) XGET(text_list, MUIA_List_SortColumn) == -1,
        "a column outside the format counts as -1");

    /* A compare hook is used as it is; a descending column reverses it. */
    set(hook_list, MUIA_List_SortColumn, 1);
    DoMethod(hook_list, MUIM_List_Sort);
    CheckOrder(hook_list, "2501634", "hook: by size as numbers, descending");

    set(hook_list, MUIA_List_SortColumn, 0);
    DoMethod(hook_list, MUIM_List_Sort);
    CheckOrder(hook_list, "6241350", "hook: by name, ascending");

    /* Without a sort column the hook decides alone (it compares names). */
    set(hook_list, MUIA_List_SortColumn, -1);
    DoMethod(hook_list, MUIM_List_Exchange, 0, 6);
    DoMethod(hook_list, MUIM_List_Sort);
    CheckOrder(hook_list, "6241350", "hook: no sort column");

    /* A sorted insert goes through the same sort. */
    set(hook_list, MUIA_List_SortColumn, 1);
    DoMethod(hook_list, MUIM_List_Remove, MUIV_List_Remove_First);
    DoMethod(hook_list, MUIM_List_InsertSingle, (IPTR) &files[6],
        MUIV_List_Insert_Sorted);
    CheckOrder(hook_list, "2501634", "hook: sorted insert, descending");

    /* A new format without the keywords: nothing is reversed. */
    set(hook_list, MUIA_List_Format, (IPTR) ",,");
    DoMethod(hook_list, MUIM_List_Sort);
    CheckOrder(hook_list, "4361052", "hook: by size, format without ORDER");
    set(hook_list, MUIA_List_Format, (IPTR) format);
}

int main(int argc, char **argv)
{
    Object *app, *win, *text_list, *hook_list;
    BOOL check = argc > 1 && !stricmp(argv[1], "CHECK");
    ULONG sigs = 0;

    display_hook.h_Entry = (HOOKFUNC) DisplayFunc;
    compare_hook.h_Entry = (HOOKFUNC) CompareFunc;
    status_hook.h_Entry = (HOOKFUNC) StatusFunc;

    text_list = FileList(FALSE);
    hook_list = FileList(TRUE);

    app = ApplicationObject,
        MUIA_Application_Title, (IPTR) "listsort",
        MUIA_Application_Base, (IPTR) "LISTSORT",
        SubWindow, (IPTR) (win = WindowObject,
            MUIA_Window_Title, (IPTR) "Sorting a list by a column",
            MUIA_Window_ID, MAKE_ID('L', 'S', 'R', 'T'),
            MUIA_Window_Width, 520,
            WindowContents, (IPTR) (VGroup,
                Child, (IPTR) (HGroup,
                    Child, (IPTR) (VGroup,
                        GroupFrameT("By displayed text"),
                        Child, (IPTR) (ListviewObject,
                            MUIA_Listview_List, (IPTR) text_list,
                            MUIA_CycleChain, 1,
                            End),
                        End),
                    Child, (IPTR) (VGroup,
                        GroupFrameT("By a compare hook"),
                        Child, (IPTR) (ListviewObject,
                            MUIA_Listview_List, (IPTR) hook_list,
                            MUIA_CycleChain, 1,
                            End),
                        End),
                    End),
                Child, (IPTR) (status = TextObject,
                    TextFrame,
                    MUIA_Background, MUII_TextBack,
                    MUIA_Text_Contents, (IPTR) "Click a column title",
                    End),
                End),
            End),
        End;

    if (!app || !text_list || !hook_list)
    {
        printf("Cannot create the application\n");
        if (app)
            MUI_DisposeObject(app);
        return RETURN_FAIL;
    }

    DoMethod(win, MUIM_Notify, MUIA_Window_CloseRequest, TRUE,
        (IPTR) app, 2, MUIM_Application_ReturnID,
        MUIV_Application_ReturnID_Quit);

    DoMethod(text_list, MUIM_Notify, MUIA_List_TitleClick, MUIV_EveryTime,
        (IPTR) text_list, 3, MUIM_CallHook, (IPTR) &status_hook,
        (IPTR) "Left");
    DoMethod(text_list, MUIM_Notify, MUIA_List_SortColumn, MUIV_EveryTime,
        (IPTR) text_list, 3, MUIM_CallHook, (IPTR) &status_hook,
        (IPTR) "Left");
    DoMethod(hook_list, MUIM_Notify, MUIA_List_TitleClick, MUIV_EveryTime,
        (IPTR) hook_list, 3, MUIM_CallHook, (IPTR) &status_hook,
        (IPTR) "Right");
    DoMethod(hook_list, MUIM_Notify, MUIA_List_SortColumn, MUIV_EveryTime,
        (IPTR) hook_list, 3, MUIM_CallHook, (IPTR) &status_hook,
        (IPTR) "Right");

    if (check)
        RunChecks(text_list, hook_list);

    set(win, MUIA_Window_Open, TRUE);
    if (!XGET(win, MUIA_Window_Open))
    {
        printf("Cannot open the window\n");
        MUI_DisposeObject(app);
        return RETURN_FAIL;
    }

    if (!check)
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
