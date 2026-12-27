#pragma once
#include <dos/bptr.h>
#include <exec/libraries.h>
struct DosLibrary { struct Library lib; };
#include <utility/tagitem.h>
#define DOS_FIB 0
#define ERROR_NO_FREE_STORE 103
#define ERROR_BAD_HUNK 235

/* The core host tests have no native DOS seglists or process IoErr. */
static inline LONG GetSegListInfo(BPTR, const struct TagItem *) { return 0; }
static inline BOOL UnLoadSeg(BPTR) { return FALSE; }
static inline LONG IoErr(void) { return 0; }
static inline SIPTR SetIoErr(SIPTR) { return 0; }

#define MatchEnd(ap) ((void)0)
#define FreeDosObject(type, ptr) ((void)0)
