#ifndef ZUNE_RULER_H
#define ZUNE_RULER_H
#include <libraries/mui.h>
#include <utility/hooks.h>

#define MUIC_Ruler "Ruler.mcc"
#define MUIB_Ruler (MUIB_AROS | 0x00001000UL)

#define MUIA_Ruler_Horiz        (MUIB_Ruler | 0x01) /* I.G BOOL */
#define MUIA_Ruler_Changed      (MUIB_Ruler | 0x02) /* ..G ULONG */

#define MUIM_Ruler_SetView      (MUIB_Ruler | 0x03)
#define MUIM_Ruler_GetView      (MUIB_Ruler | 0x04)
#define MUIM_Ruler_SetMarkers   (MUIB_Ruler | 0x05)
#define MUIM_Ruler_PixelToValue (MUIB_Ruler | 0x06)
#define MUIM_Ruler_ValueToPixel (MUIB_Ruler | 0x07)
#define MUIM_Ruler_GetPosition  (MUIB_Ruler | 0x08)

#define MUIV_Ruler_One 65536UL
#define MUIV_Ruler_LabelSize 64
#define MUIV_Ruler_MaxMarkers 4096UL

/* All coordinates and intervals use signed 48.16 fixed point. */
struct RulerView
{
    QUAD Origin;
    ULONG Scale; /* Positive 16.16 units per pixel. */
    QUAD Major;
    QUAD Minor;
    QUAD Cursor;
    BOOL CursorVisible;
    BOOL Reverse;
    struct Hook *LabelHook;
};

struct RulerLabel
{
    QUAD Value;
    char Text[MUIV_Ruler_LabelSize];
};

struct MUIP_Ruler_SetView
{
    STACKED ULONG MethodID;
    STACKED const struct RulerView *View;
};
struct MUIP_Ruler_GetView
{
    STACKED ULONG MethodID;
    STACKED struct RulerView *View;
};
struct MUIP_Ruler_SetMarkers
{
    STACKED ULONG MethodID;
    STACKED const QUAD *Markers;
    STACKED ULONG Count;
};
struct MUIP_Ruler_PixelToValue
{
    STACKED ULONG MethodID;
    STACKED LONG Pixel;
    STACKED QUAD *Value;
};
struct MUIP_Ruler_ValueToPixel
{
    STACKED ULONG MethodID;
    STACKED const QUAD *Value;
    STACKED LONG *Pixel;
};
struct MUIP_Ruler_GetPosition
{
    STACKED ULONG MethodID;
    STACKED QUAD *Value;
};
#define RulerObject MUIOBJMACRO_START(MUIC_Ruler)
#endif
