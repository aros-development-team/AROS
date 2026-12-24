/*
    Copyright (C) 2026, The AROS Development Team. All rights reserved.

    Desc: The window which displays the datatype object.
*/

#ifndef WINDOW_H
#define WINDOW_H

#ifndef GLOBAL_H
#include "global.h"
#endif

#ifndef OBJECT_H
#include "object.h"
#endif

/*********************************************************************************************/

enum
{
    GAD_UPARROW,
    GAD_DOWNARROW,
    GAD_LEFTARROW,
    GAD_RIGHTARROW,
    GAD_VERTSCROLL,
    GAD_HORIZSCROLL,
    NUM_GADGETS
};

enum
{
    IMG_UPARROW,
    IMG_DOWNARROW,
    IMG_LEFTARROW,
    IMG_RIGHTARROW,
    IMG_SIZE,
    NUM_IMAGES
};

/*********************************************************************************************/

struct ViewWindow
{
    struct ViewObject  *vo;                     /* the displayed object */

    struct Window      *win;
    struct Rectangle    wincoords;              /* MaxX and MaxY contain width and height */
    struct IBox         normalbox;              /* geometry before minimize/maximize */
    BOOL                sizechanged;            /* normalbox is valid */

    STRPTR              pubscreen;
    BOOL                backdrop;               /* open a backdrop window */
    BOOL                separate_screen;        /* open the window on an own screen */
    BOOL                switchscreen;           /* user wants to toggle separate_screen */
    struct Screen      *ownscr;                 /* own screen or NULL, if on a public screen */
    struct Screen      *scr;                    /* the screen of the window */
    struct DrawInfo    *dri;
    APTR                vi;

    Object             *gad[NUM_GADGETS];
    Object             *img[NUM_IMAGES];

    /* arrow gadget being held down */
    struct Gadget      *activearrowgad;
    WORD                activearrowkind;
    WORD                arrowticker;

    /* basic menus and menus dependent on the object's group ID */
    struct Menu        *menus;
    struct Menu        *pictmenus;
    struct Menu        *textmenus;

    /* AppWindow handling */
    struct MsgPort     *msgport;
    struct AppWindow   *appwindow;

    ULONG               winmask;
    ULONG               msgmask;

#ifdef __AROS__
    struct Library     *iconifywbbase;
    struct Library     *iconifyiconbase;
    struct DiskObject  *iconifydiskobject;
    struct AppIcon     *appicon;
    BOOL                iconified;
#endif
};

/*********************************************************************************************/

void InitWin(struct ViewWindow *vw);
void WinCleanup(struct ViewWindow *vw);
void SwitchScreen(struct ViewWindow *vw);

#ifdef __AROS__
void InitIconify(struct ViewWindow *vw);
void CloseIconify(struct ViewWindow *vw);
#endif

void HandleAppMessages(struct ViewWindow *vw);
BOOL HandleWindowMessages(struct ViewWindow *vw);

/*********************************************************************************************/

#endif /* WINDOW_H */
