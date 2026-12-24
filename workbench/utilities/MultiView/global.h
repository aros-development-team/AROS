/*
    Copyright (C) 1995-2020, The AROS Development Team. All rights reserved.
*/

#ifndef GLOBAL_H
#define GLOBAL_H

/*********************************************************************************************/

#ifndef DOS_DOS_H
#include <dos/dos.h>
#endif

#ifndef EXEC_MEMORY_H
#include <exec/memory.h>
#endif

#ifndef INTUITION_INTUITION_H
#include <intuition/intuition.h>
#endif

#ifndef INTUITION_SCREENS_H
#include <intuition/screens.h>
#endif

#ifndef INTUITION_IMAGECLASS_H
#include <intuition/imageclass.h>
#endif

#ifndef INTUITION_GADGETCLASS_H
#include <intuition/gadgetclass.h>
#endif

#ifndef INTUITION_CLASSUSR_H
#include <intuition/classusr.h>
#endif

#ifndef INTUITION_CLASSES_H
#include <intuition/classes.h>
#endif

#ifndef INTUITION_ICCLASS_H
#include <intuition/icclass.h>
#endif

#ifndef GRAPHICS_GFX_H
#include <graphics/gfx.h>
#endif

#ifndef GRAPHICS_GFXBASE_H
#include <graphics/gfxbase.h>
#endif

#ifndef GRAPHICS_CLIP_H
#include <graphics/clip.h>
#endif

#ifndef GRAPHICS_LAYERS_H
#include <graphics/layers.h>
#endif

#ifndef DEVICES_KEYMAP_H
#include <devices/keymap.h>
#endif

#ifndef DEVICES_INPUTEVENT_H
#include <devices/inputevent.h>
#endif

#ifdef __AROS__
#ifndef DEVICES_RAWKEYCODES_H
#include <devices/rawkeycodes.h>
#endif
#endif

#ifndef LIBRARIES_GADTOOLS_H
#include <libraries/gadtools.h>
#endif

#ifndef LIBRARIES_ASL_H
#include <libraries/asl.h>
#endif

#ifndef UTILITY_UTILITY_H
#include <utility/utility.h>
#endif

#ifndef UTILITY_TAGITEM_H
#include <utility/tagitem.h>
#endif

#ifndef LIBRARIES_LOCALE_H
#include <libraries/locale.h>
#endif

#ifndef DATATYPES_DATATYPES_H
#include <datatypes/datatypes.h>
#endif

#ifndef DATATYPES_DATATYPESCLASS_H
#include <datatypes/datatypesclass.h>
#endif

#ifndef DATATYPES_PICTURECLASS_H
#include <datatypes/pictureclass.h>
#endif

#ifndef DATATYPES_ANIMATIONCLASS_H
#include <datatypes/animationclass.h>
#endif

#ifndef DATATYPES_TEXTCLASS_H
#include <datatypes/textclass.h>
#endif

#ifndef WORKBENCH_STARTUP_H
#include <workbench/startup.h>
#endif

#ifndef WORKBENCH_WORKBENCH_H
#include <workbench/workbench.h>
#endif

/*********************************************************************************************/

#ifndef PROTO_EXEC_H
#include <proto/exec.h>
#endif

#ifndef PROTO_DOS_H
#include <proto/dos.h>
#endif

#ifndef PROTO_INTUITION_H
#include <proto/intuition.h>
#endif

#ifndef PROTO_GRAPHICS_H
#include <proto/graphics.h>
#endif

#ifndef PROTO_UTILITY_H
#include <proto/utility.h>
#endif

#ifndef PROTO_KEYMAP_H
#include <proto/keymap.h>
#endif

#ifndef PROTO_LOCALE_H
#include <proto/locale.h>
#endif

#ifndef PROTO_LAYERS_H
#include <proto/layers.h>
#endif

#ifndef PROTO_DATATYPES_H
#include <proto/datatypes.h>
#endif

#ifdef __SASC
typedef const unsigned char *CONST_STRPTR;
#else
#ifndef PROTO_ALIB_H
#include <proto/alib.h>
#endif
#endif

#ifndef PROTO_GADTOOLS_H
#include <proto/gadtools.h>
#endif

#ifndef PROTO_ASL_H
#include <proto/asl.h>
#endif

#ifndef PROTO_DISKFONT_H
#include <proto/diskfont.h>
#endif

#ifndef PROTO_WB_H
#include <proto/wb.h>
#endif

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
