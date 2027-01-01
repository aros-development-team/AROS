/*
    Copyright (C) 2026, The AROS Development Team. All rights reserved.
*/

#define MUIMASTER_YES_INLINE_STDARG

#include <exec/types.h>
#include <libraries/asl.h>
#include <libraries/mui.h>

#include <proto/alib.h>
#include <proto/exec.h>
#include <proto/intuition.h>
#include <proto/muimaster.h>
#include <proto/utility.h>

#include <stdio.h>
#include <string.h>

#include "../graph_prefs.h"
#include "graphp_intern.h"

/* Show a palette entry as its number and a sample of its colour. */
static IPTR GraphP__PlotDisplayFunc(struct Hook *hook, char **array,
    char *entry)
{
    struct GraphP_DATA *data = hook->h_Data;

    snprintf(data->gp_Number, sizeof(data->gp_Number), "%ld",
        (long) (SIPTR) array[-1] + 1);
    snprintf(data->gp_Colour, sizeof(data->gp_Colour), "\033I[2:%s]",
        entry);

    *array++ = data->gp_Number;
    *array = data->gp_Colour;

    return 0;
}

/* Replace the list's entries with those of a palette setting. */
static void GraphP__SetPalette(struct GraphP_DATA *data, CONST_STRPTR setting)
{
    TEXT spec[sizeof(((struct MUI_PenSpec *) NULL)->buf)];
    CONST_STRPTR entry, end;
    ULONG len;

    set(data->gp_PlotList, MUIA_List_Quiet, TRUE);
    DoMethod(data->gp_PlotList, MUIM_List_Clear);
    for (entry = setting; *entry; entry = *end ? end + 1 : end)
    {
        end = (CONST_STRPTR) strchr((char *) entry, GRAPH_PLOTPEN_SEPARATOR);
        if (!end)
            end = entry + strlen((char *) entry);
        if (end == entry)
            continue;
        len = end - entry;
        if (len > sizeof(spec) - 1)
            len = sizeof(spec) - 1;
        CopyMem((APTR) entry, spec, len);
        spec[len] = '\0';
        DoMethod(data->gp_PlotList, MUIM_List_InsertSingle, (IPTR) spec,
            MUIV_List_Insert_Bottom);
    }
    set(data->gp_PlotList, MUIA_List_Quiet, FALSE);
}

/* The list's entries as a palette setting; the caller frees it. */
static STRPTR GraphP__GetPalette(struct GraphP_DATA *data)
{
    STRPTR setting, entry;
    LONG entries = 0, i;
    ULONG pos = 0, len;

    GET(data->gp_PlotList, MUIA_List_Entries, &entries);
    setting = AllocVec(entries * sizeof(struct MUI_PenSpec) + 1, MEMF_ANY);
    if (!setting)
        return NULL;

    for (i = 0; i < entries; i++)
    {
        entry = NULL;
        DoMethod(data->gp_PlotList, MUIM_List_GetEntry, i, (IPTR) &entry);
        if (!entry)
            continue;
        if (pos)
            setting[pos++] = GRAPH_PLOTPEN_SEPARATOR;
        len = strlen(entry);
        CopyMem(entry, setting + pos, len);
        pos += len;
    }
    setting[pos] = '\0';

    return setting;
}

/*** Methods ****************************************************************/
/* Build the settings page: the label font and pen, and the plot palette. */
IPTR GraphP__OM_NEW(Class *cl, Object *obj, struct opSet *msg)
{
    struct GraphP_DATA *data;
    Object *labelFont, *labelPen, *plotList, *plotPen, *plotAdd, *plotRemove;

    obj = (Object *) DoSuperNewTags
    (
        cl, obj, NULL,

        Child, (IPTR) ColGroup(2),
            GroupFrameT("Label"),
            Child, (IPTR) Label2("Font:"),
            Child, (IPTR) PopaslObject,
                MUIA_Popstring_String, (IPTR) (labelFont = StringObject,
                    StringFrame,
                    MUIA_CycleChain, 1,
                End),
                MUIA_Popstring_Button, (IPTR) PopButton(MUII_PopUp),
                MUIA_Popasl_Type, ASL_FontRequest,
                ASLFO_MaxHeight, 100,
            End,
            Child, (IPTR) Label1("Colour:"),
            Child, (IPTR) (labelPen = PoppenObject,
                MUIA_Window_Title, (IPTR) "Label colour",
                MUIA_CycleChain, 1,
            End),
        End,
        Child, (IPTR) HGroup,
            GroupFrameT("Graph colours"),
            Child, (IPTR) ListviewObject,
                MUIA_CycleChain, 1,
                MUIA_Listview_List, (IPTR) (plotList = ListObject,
                    InputListFrame,
                    MUIA_List_Format, (IPTR) "P=\033r,",
                    MUIA_List_ConstructHook, MUIV_List_ConstructHook_String,
                    MUIA_List_DestructHook, MUIV_List_DestructHook_String,
                End),
            End,
            Child, (IPTR) VGroup,
                MUIA_Weight, 50,
                Child, (IPTR) (plotPen = PoppenObject,
                    MUIA_Window_Title, (IPTR) "Graph colour",
                    MUIA_CycleChain, 1,
                End),
                Child, (IPTR) (plotAdd = SimpleButton("Add")),
                Child, (IPTR) (plotRemove = SimpleButton("Remove")),
                Child, (IPTR) VSpace(0),
            End,
        End,

        TAG_MORE, (IPTR) msg->ops_AttrList
    );

    if (obj)
    {
        data = INST_DATA(cl, obj);
        data->gp_LabelFont = labelFont;
        data->gp_LabelPen = labelPen;
        data->gp_PlotList = plotList;
        data->gp_PlotPen = plotPen;
        data->gp_PlotRemove = plotRemove;

        data->gp_DisplayHook.h_Entry = HookEntry;
        data->gp_DisplayHook.h_SubEntry = (HOOKFUNC) GraphP__PlotDisplayFunc;
        data->gp_DisplayHook.h_Data = data;
        set(plotList, MUIA_List_DisplayHook, (IPTR) &data->gp_DisplayHook);

        set(plotAdd, MUIA_CycleChain, 1);
        set(plotRemove, MUIA_CycleChain, 1);

        DoMethod(plotList, MUIM_Notify, MUIA_List_Active, MUIV_EveryTime,
            (IPTR) obj, 1, MUIM_GraphP_PlotActive);
        DoMethod(plotPen, MUIM_Notify, MUIA_Pendisplay_Spec, MUIV_EveryTime,
            (IPTR) obj, 1, MUIM_GraphP_PlotChanged);
        DoMethod(plotAdd, MUIM_Notify, MUIA_Pressed, FALSE,
            (IPTR) obj, 1, MUIM_GraphP_PlotAdd);
        DoMethod(plotRemove, MUIM_Notify, MUIA_Pressed, FALSE,
            (IPTR) obj, 1, MUIM_GraphP_PlotRemove);

        GraphP__SetPalette(data, GRAPH_DEFAULT_PLOTPENS);
        set(plotList, MUIA_List_Active, MUIV_List_Active_Top);
    }

    return (IPTR) obj;
}

/* Show the active palette entry in the pen gadget. The palette keeps at
 * least one entry, so the last one cannot be removed. */
IPTR GraphP__MUIM_GraphP_PlotActive(Class *cl, Object *obj, Msg msg)
{
    struct GraphP_DATA *data = INST_DATA(cl, obj);
    STRPTR entry = NULL;
    LONG entries = 0;

    DoMethod(data->gp_PlotList, MUIM_List_GetEntry, MUIV_List_GetEntry_Active,
        (IPTR) &entry);
    GET(data->gp_PlotList, MUIA_List_Entries, &entries);

    if (entry)
        nnset(data->gp_PlotPen, MUIA_Pendisplay_Spec, (IPTR) entry);
    set(data->gp_PlotPen, MUIA_Disabled, entry == NULL);
    set(data->gp_PlotRemove, MUIA_Disabled, entry == NULL || entries < 2);

    return 0;
}

/* Store the pen gadget's colour in the active palette entry. */
IPTR GraphP__MUIM_GraphP_PlotChanged(Class *cl, Object *obj, Msg msg)
{
    struct GraphP_DATA *data = INST_DATA(cl, obj);
    STRPTR spec = NULL, entry = NULL;
    LONG active = MUIV_List_Active_Off;

    GET(data->gp_PlotPen, MUIA_Pendisplay_Spec, &spec);
    GET(data->gp_PlotList, MUIA_List_Active, &active);
    if (!spec || active < 0)
        return 0;

    DoMethod(data->gp_PlotList, MUIM_List_GetEntry, active, (IPTR) &entry);
    if (!entry || strcmp(entry, spec) == 0)
        return 0;

    /* The list copies the string, so the entry is replaced, not edited. */
    set(data->gp_PlotList, MUIA_List_Quiet, TRUE);
    DoMethod(data->gp_PlotList, MUIM_List_InsertSingle, (IPTR) spec, active);
    DoMethod(data->gp_PlotList, MUIM_List_Remove, active + 1);
    nnset(data->gp_PlotList, MUIA_List_Active, active);
    set(data->gp_PlotList, MUIA_List_Quiet, FALSE);

    return 0;
}

/* Append a palette entry holding the pen gadget's colour and select it. */
IPTR GraphP__MUIM_GraphP_PlotAdd(Class *cl, Object *obj, Msg msg)
{
    struct GraphP_DATA *data = INST_DATA(cl, obj);
    STRPTR spec = NULL;

    GET(data->gp_PlotPen, MUIA_Pendisplay_Spec, &spec);
    DoMethod(data->gp_PlotList, MUIM_List_InsertSingle,
        (IPTR) (spec ? spec : (STRPTR) GRAPH_DEFAULT_LABELPEN),
        MUIV_List_Insert_Bottom);
    set(data->gp_PlotList, MUIA_List_Active, MUIV_List_Active_Bottom);

    return 0;
}

/* Remove the active palette entry, unless it is the only one. */
IPTR GraphP__MUIM_GraphP_PlotRemove(Class *cl, Object *obj, Msg msg)
{
    struct GraphP_DATA *data = INST_DATA(cl, obj);
    LONG entries = 0;

    GET(data->gp_PlotList, MUIA_List_Entries, &entries);
    if (entries > 1)
    {
        DoMethod(data->gp_PlotList, MUIM_List_Remove,
            MUIV_List_Remove_Active);
        DoMethod(obj, MUIM_GraphP_PlotActive);
    }

    return 0;
}

/* Show the stored items, or the defaults for those that are not stored. */
IPTR GraphP__MUIM_Settingsgroup_ConfigToGadgets(Class *cl, Object *obj,
    struct MUIP_Settingsgroup_ConfigToGadgets *msg)
{
    struct GraphP_DATA *data = INST_DATA(cl, obj);
    LONG entries = 0;
    IPTR item;

    item = DoMethod(msg->configdata, MUIM_Dataspace_Find,
        MUICFG_Graph_LabelFont);
    nnset(data->gp_LabelFont, MUIA_String_Contents, item ? item : (IPTR) "");

    item = DoMethod(msg->configdata, MUIM_Dataspace_Find,
        MUICFG_Graph_LabelPen);
    nnset(data->gp_LabelPen, MUIA_Pendisplay_Spec,
        item ? item : (IPTR) GRAPH_DEFAULT_LABELPEN);

    item = DoMethod(msg->configdata, MUIM_Dataspace_Find,
        MUICFG_Graph_PlotPens);
    GraphP__SetPalette(data,
        item ? (CONST_STRPTR) item : (CONST_STRPTR) GRAPH_DEFAULT_PLOTPENS);
    GET(data->gp_PlotList, MUIA_List_Entries, &entries);
    if (!entries)
        GraphP__SetPalette(data, GRAPH_DEFAULT_PLOTPENS);
    set(data->gp_PlotList, MUIA_List_Active, MUIV_List_Active_Top);
    DoMethod(obj, MUIM_GraphP_PlotActive);

    return TRUE;
}

/* Store a pen, or drop the item when the pen is the default. */
static void GraphP__StorePen(Object *configdata, Object *poppen, ULONG id,
    CONST_STRPTR defspec)
{
    STRPTR spec = NULL;

    GET(poppen, MUIA_Pendisplay_Spec, &spec);
    if (spec && strcmp(spec, defspec) != 0)
        DoMethod(configdata, MUIM_Dataspace_Add, (IPTR) spec,
            strlen(spec) + 1, id);
    else
        DoMethod(configdata, MUIM_Dataspace_Remove, id);
}

/* Store the gadget contents; items left at their default are removed. */
IPTR GraphP__MUIM_Settingsgroup_GadgetsToConfig(Class *cl, Object *obj,
    struct MUIP_Settingsgroup_GadgetsToConfig *msg)
{
    struct GraphP_DATA *data = INST_DATA(cl, obj);
    STRPTR font = NULL, palette;

    GET(data->gp_LabelFont, MUIA_String_Contents, &font);
    if (font && *font)
        DoMethod(msg->configdata, MUIM_Dataspace_Add, (IPTR) font,
            strlen(font) + 1, MUICFG_Graph_LabelFont);
    else
        DoMethod(msg->configdata, MUIM_Dataspace_Remove,
            MUICFG_Graph_LabelFont);

    GraphP__StorePen(msg->configdata, data->gp_LabelPen,
        MUICFG_Graph_LabelPen, GRAPH_DEFAULT_LABELPEN);

    palette = GraphP__GetPalette(data);
    if (palette && *palette && strcmp(palette, GRAPH_DEFAULT_PLOTPENS) != 0)
        DoMethod(msg->configdata, MUIM_Dataspace_Add, (IPTR) palette,
            strlen(palette) + 1, MUICFG_Graph_PlotPens);
    else
        DoMethod(msg->configdata, MUIM_Dataspace_Remove,
            MUICFG_Graph_PlotPens);
    FreeVec(palette);

    return TRUE;
}
