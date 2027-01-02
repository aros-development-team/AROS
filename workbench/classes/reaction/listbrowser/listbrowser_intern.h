#ifndef LISTBROWSER_INTERN_H
#define LISTBROWSER_INTERN_H

/*
    Copyright (C) 2026-2027, The AROS Development Team. All rights reserved.
    
    Desc: Reaction listbrowser.gadget internal definitions
*/

#include <exec/types.h>
#include <exec/lists.h>
#include <exec/nodes.h>
#include <intuition/classes.h>
#include <intuition/gadgetclass.h>
#include <gadgets/listbrowser.h>

#ifdef __AROS__
#include <aros/debug.h>
#endif

#include LC_LIBDEFS_FILE

#include <exec/libraries.h>

/* Module library base with stored class pointer */
struct ListBrowserBase_intern
{
    struct Library lib;
    Class *rc_Class;
};

/* Per-column data in a ListBrowserNode */
struct LBColumnEntry
{
    STRPTR  lbce_Text;
    LONG    lbce_Integer;
    Object *lbce_Image;
    UBYTE   lbce_FGPen;
    UBYTE   lbce_BGPen;
    UBYTE   lbce_HorizJustify;
    UBYTE   lbce_Editable;
    UWORD   lbce_MaxChars;
    BOOL    lbce_CopyText;      /* TRUE if texts set from now on are copied */
    BOOL    lbce_OwnText;       /* TRUE if lbce_Text is a copy (needs freeing) */
    BOOL    lbce_HasInteger;    /* TRUE if lbce_Integer holds a value */
};

/* Extended list browser node */
struct ListBrowserNode
{
    struct Node         lbn_Node;
    UWORD               lbn_Columns;        /* Number of columns */
    ULONG               lbn_Flags;
    APTR                lbn_UserData;
    UWORD               lbn_Generation;     /* Hierarchy depth */
    BOOL                lbn_Selected;
    BOOL                lbn_Checked;
    BOOL                lbn_HasCheckBox;
    BOOL                lbn_Hidden;         /* Hidden by hierarchy */
    struct MinList      lbn_Children;       /* Child nodes for hierarchical */
    struct LBColumnEntry lbn_ColumnData[1]; /* Variable length column data */
};

/* Columns LISTBROWSER_AutoFit works for; further ones keep their ci_Width */
#define LB_FIT_COLUMNS 32

/* Gadget instance data */
struct ListBrowserData
{
    struct List        *lbd_Labels;
    struct ColumnInfo  *lbd_ColumnInfo;
    LONG                lbd_Selected;
    LONG                lbd_Position;       /* Top visible row */
    LONG                lbd_TotalNodes;
    LONG                lbd_VisibleRows;
    BOOL                lbd_MultiSelect;
    BOOL                lbd_Separators;
    BOOL                lbd_ShowSelected;
    BOOL                lbd_ColumnTitles;
    BOOL                lbd_Hierarchical;
    BOOL                lbd_Editable;
    BOOL                lbd_AutoFit;
    BOOL                lbd_Borderless;
    UWORD               lbd_RowHeight;
    UWORD               lbd_TitleHeight;
    struct TextFont    *lbd_Font;
    struct DrawInfo    *lbd_DrawInfo;
    LONG                lbd_RelEvent;
    struct ListBrowserNode *lbd_SelectedNode;
    LONG                lbd_SortColumn;     /* LISTBROWSER_SortColumn */
    LONG                lbd_Striping;       /* LISTBROWSER_Striping (LBS_*) */
    ULONG               lbd_LastSecs;       /* double click detection */
    ULONG               lbd_LastMicros;
    LONG                lbd_LastRow;
    BOOL                lbd_VProp;          /* LISTBROWSER_VerticalProp */
    BOOL                lbd_HProp;          /* LISTBROWSER_HorizontalProp */
    BOOL                lbd_TitleClickable; /* LISTBROWSER_TitleClickable */
    LONG                lbd_RelColumn;      /* LISTBROWSER_RelColumn */
    BOOL                lbd_FitValid;       /* lbd_FitWidth is up to date */
    WORD                lbd_FitAvail;       /* ... for a content area this wide */
    WORD                lbd_FitWidth[LB_FIT_COLUMNS]; /* widths found for LISTBROWSER_AutoFit */
};

#endif /* LISTBROWSER_INTERN_H */
