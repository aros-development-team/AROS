/*
    Copyright (C) 2026, The AROS Development Team. All rights reserved.

    Desc: The displayed datatype object and everything that belongs to it.
*/

#ifndef OBJECT_H
#define OBJECT_H

#ifndef GLOBAL_H
#include "global.h"
#endif

/*********************************************************************************************/

struct ViewObject
{
    Object             *dto;                    /* the datatype object being displayed, NULL if the window is empty */

    /* data source */
    STRPTR              filename;
    UBYTE               filenamebuffer[300];
    UBYTE               objnamebuffer[300];     /* used as window title */
    BOOL                clipboard;              /* read object from clipboard */
    APTR                clipunit;

    /* font used by text datatypes */
    struct TextAttr     textattr;
    struct TextFont    *font;
    UBYTE               fontname[256];

    /* connection between datatype object and scrollbars */
    Object             *model_obj;
    Object             *dto_to_vert_ic_obj;
    Object             *dto_to_horiz_ic_obj;
    Object             *vert_to_dto_ic_obj;
    Object             *horiz_to_dto_ic_obj;
    Object             *model_to_dto_ic_obj;
    BOOL                model_has_members;

    /* group ID of current object */
    ULONG               subclass_gid;

    /* methods supported by current object */
    UBYTE               supports_write;
    UBYTE               supports_write_iff;
    UBYTE               supports_print;
    UBYTE               supports_copy;
    UBYTE               supports_selectall;
    UBYTE               supports_clearselected;

    /* triggers supported by current object */
    UBYTE               supports_activate_field;
    UBYTE               supports_next_field;
    UBYTE               supports_prev_field;
    UBYTE               supports_retrace;
    UBYTE               supports_browse_prev;
    UBYTE               supports_browse_next;
    UBYTE               supports_search;
    UBYTE               supports_search_prev;
    UBYTE               supports_search_next;

    /* nominal size */
    UWORD               origwidth;
    UWORD               origheight;

    /* settings for picture datatypes */
    WORD                zoom;
    BOOL                fit_win;
    BOOL                keep_aspect;
    WORD                fitwidth;               /* window size of the last fitting */
    WORD                fitheight;
    BOOL                force_map;
    BOOL                pict_dither;

    /* settings for text datatypes */
    BOOL                text_wordwrap;

    BOOL                immediate;              /* play sounds and animations after loading */
    BOOL                repeat;                 /* play them in a loop */

    STRPTR              exportcmd;              /* NULL disables the export menu item */
};

/*********************************************************************************************/

void InitDefaultFont(struct ViewObject *vo);
void SetFontName(struct ViewObject *vo, CONST_STRPTR name);
void LoadFont(struct ViewObject *vo);
void KillFont(struct ViewObject *vo);

void MakeICObjects(struct ViewObject *vo);
void KillICObjects(struct ViewObject *vo);
void ConnectScrollers(struct ViewObject *vo, Object *vert, Object *horiz);

/* 'win' is the window the object is attached to. It may be NULL in OpenDTO() and CloseDTO(). */
BOOL OpenDTO(struct ViewObject *vo, struct Window *win);
BOOL ReloadDTO(struct ViewObject *vo, struct Window *win);
void CloseDTO(struct ViewObject *vo, struct Window *win);
CONST_STRPTR GetObjectTitle(struct ViewObject *vo, CONST_STRPTR title);

ULONG DoTrigger(struct ViewObject *vo, struct Window *win, ULONG what);
ULONG DoGeneralMethod(struct ViewObject *vo, struct Window *win, ULONG methodid);
ULONG DoWriteMethod(struct ViewObject *vo, struct Window *win, STRPTR name, ULONG mode);
ULONG DoPrintMethod(struct ViewObject *vo, struct Window *win);
ULONG DoLayout(struct ViewObject *vo, struct Window *win, ULONG initial);
void PlayImmediately(struct ViewObject *vo);
void FitToWindow(struct ViewObject *vo, struct Window *win);
void RefitToWindow(struct ViewObject *vo, struct Window *win);
void DoZoom(struct ViewObject *vo, struct Window *win, WORD zoomer);

void MarkObject(struct ViewObject *vo);
void ExportObject(struct ViewObject *vo);
void EditObject(struct ViewObject *vo);

/*********************************************************************************************/

#endif /* OBJECT_H */
