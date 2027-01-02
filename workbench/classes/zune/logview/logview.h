/* Copyright (C) 2027, The AROS Development Team. All rights reserved. */
#ifndef ZUNE_LOGVIEW_H
#define ZUNE_LOGVIEW_H
#include <libraries/mui.h>
#include <dos/dos.h>
#include <utility/hooks.h>

#define MUIC_LogView "LogView.mcc"
#define MUIB_LogView (MUIB_AROS | 0x00001600UL)
#define MUIA_LogView_Mode           (MUIB_LogView | 1)  /* ISG ULONG */
#define MUIA_LogView_MaxEntries     (MUIB_LogView | 2)  /* ISG ULONG */
#define MUIA_LogView_MaxBytes       (MUIB_LogView | 3)  /* ISG ULONG */
#define MUIA_LogView_Entries        (MUIB_LogView | 4)  /* ..G ULONG */
#define MUIA_LogView_VisibleEntries (MUIB_LogView | 5)  /* ..G ULONG */
#define MUIA_LogView_DroppedEntries (MUIB_LogView | 6)  /* ..G ULONG */
#define MUIA_LogView_FollowTail     (MUIB_LogView | 7)  /* ISG BOOL */
#define MUIA_LogView_Paused         (MUIB_LogView | 8)  /* ISG BOOL */
#define MUIA_LogView_WordWrap       (MUIB_LogView | 9)  /* ISG BOOL */
#define MUIA_LogView_Format         (MUIB_LogView | 10) /* ISG ULONG */
#define MUIA_LogView_FilterHook     (MUIB_LogView | 11) /* ISG Hook * */
#define MUIA_LogView_SearchText     (MUIB_LogView | 12) /* ISG CONST_STRPTR */
#define MUIA_LogView_ViewValid      (MUIB_LogView | 13) /* ..G BOOL */
#define MUIA_LogView_Changed        (MUIB_LogView | 14) /* ..GN ULONG */

#define MUIM_LogView_Append         (MUIB_LogView | 0x20)
#define MUIM_LogView_AppendBatch    (MUIB_LogView | 0x21)
#define MUIM_LogView_Clear          (MUIB_LogView | 0x22)
#define MUIM_LogView_GetEntry       (MUIB_LogView | 0x23)
#define MUIM_LogView_Find           (MUIB_LogView | 0x24)
#define MUIM_LogView_Copy           (MUIB_LogView | 0x25)
#define MUIM_LogView_Jump           (MUIB_LogView | 0x26)

#define MUIV_LogView_Mode_Structured 0
#define MUIV_LogView_Mode_Stream     1
#define MUIV_LogView_Format_Time     1
#define MUIV_LogView_Format_Level    2
#define MUIV_LogView_Format_Origin   4
#define MUIV_LogView_Format_All      7
#define MUIV_LogView_None            0xffffffffUL
#define MUIV_LogView_Copy_Selected   0
#define MUIV_LogView_Copy_All        1

struct LogViewEntry
{
    struct DateStamp lve_Time;
    LONG lve_Level;
    CONST_STRPTR lve_Origin;
    CONST_STRPTR lve_Message;
    CONST_STRPTR lve_LevelText; /* Optional label, otherwise numeric. */
    BOOL lve_HasTime;
};

struct MUIP_LogView_Append { STACKED ULONG MethodID; STACKED const struct LogViewEntry *Entry; };
struct MUIP_LogView_AppendBatch { STACKED ULONG MethodID; STACKED const struct LogViewEntry *Entries; STACKED ULONG Count; };
struct MUIP_LogView_Clear { STACKED ULONG MethodID; };
struct MUIP_LogView_GetEntry { STACKED ULONG MethodID; STACKED ULONG Index; STACKED struct LogViewEntry *Entry; };
struct MUIP_LogView_Find { STACKED ULONG MethodID; STACKED ULONG Start; STACKED CONST_STRPTR Text; };
struct MUIP_LogView_Copy { STACKED ULONG MethodID; STACKED ULONG Mode; };
struct MUIP_LogView_Jump { STACKED ULONG MethodID; STACKED ULONG Index; };
#define LogViewObject MUIOBJMACRO_START(MUIC_LogView)
#endif
