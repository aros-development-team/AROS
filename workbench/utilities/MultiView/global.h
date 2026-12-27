/*
    Copyright (C) 1995-2020, The AROS Development Team. All rights reserved.
*/

#ifndef GLOBAL_H
#define GLOBAL_H

/*********************************************************************************************/

#include <dos/dos.h>
#include <exec/memory.h>
#include <intuition/intuition.h>
#include <intuition/screens.h>
#include <intuition/imageclass.h>
#include <intuition/gadgetclass.h>
#include <intuition/classusr.h>
#include <intuition/classes.h>
#include <intuition/icclass.h>
#include <graphics/gfx.h>
#include <graphics/gfxbase.h>
#include <graphics/clip.h>
#include <graphics/layers.h>
#include <devices/keymap.h>
#include <devices/inputevent.h>

#ifdef __AROS__
#include <devices/rawkeycodes.h>
#endif

#include <libraries/gadtools.h>
#include <libraries/asl.h>
#include <utility/utility.h>
#include <utility/tagitem.h>
#include <libraries/locale.h>
#include <datatypes/datatypes.h>
#include <datatypes/datatypesclass.h>
#include <datatypes/pictureclass.h>
#include <datatypes/animationclass.h>
#include <datatypes/textclass.h>
#include <workbench/startup.h>
#include <workbench/workbench.h>

/*********************************************************************************************/

#include <proto/exec.h>
#include <proto/dos.h>
#include <proto/intuition.h>
#include <proto/graphics.h>
#include <proto/utility.h>
#include <proto/keymap.h>
#include <proto/locale.h>
#include <proto/layers.h>
#include <proto/datatypes.h>
#include <proto/alib.h>
#include <proto/gadtools.h>
#include <proto/asl.h>
#include <proto/diskfont.h>
#include <proto/wb.h>

/*********************************************************************************************/

typedef void (*CLASS_TEMPLATEFUNC)(char *buff);
typedef void (*CLASS_ABOUTFUNC)(Object *obj, char *details[]);
typedef void (*CLASS_ABOUTDISPOSE)(char *details[]);

struct DTClassInfo
{
    ULONG               classID;
    CLASS_TEMPLATEFUNC aboutTemplate;
    CLASS_ABOUTFUNC     aboutFunc;
    CLASS_ABOUTDISPOSE aboutDispose;
    IPTR                templen;                /* how many UBYTE our EasyRequest template needs        */
    IPTR                entries;                /* how many elements we need to store for our template  */
};

struct DTClassInfo *FindClassInfo(ULONG classid);

/*********************************************************************************************/

#include "vars.h"

#undef CATCOMP_STRINGS
#undef CATCOMP_NUMBERS

#define CATCOMP_NUMBERS

#include "strings.h"

/*********************************************************************************************/

/* main.c */

struct Window;
struct ViewWindow;

void OutputMessage(CONST_STRPTR msg);
void Cleanup(CONST_STRPTR msg);

/* misc.c */

void InitMenus(void);
void MakeMenus(struct ViewWindow *vw);
void KillMenus(struct ViewWindow *vw);
void SetMenuFlags(struct ViewWindow *vw);

STRPTR GetFileName(ULONG msgtextid, CONST_STRPTR initialname, struct Window *win);
void About(struct ViewWindow *vw);

/*********************************************************************************************/

/* locale.c */

void InitLocale(STRPTR catname, ULONG version);
void CleanupLocale(void);
CONST_STRPTR MSG(ULONG id);

/*********************************************************************************************/
/*********************************************************************************************/

#endif /* GLOBAL_H */
