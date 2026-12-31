#ifndef ZUNE_CURVE_H
#define ZUNE_CURVE_H

/* 
    Copyright (C) 2026, The AROS Development Team. All rights reserved.
*/

#include <libraries/mui.h>

#define MUIC_Curve "Curve.mcc"
/* Class-local base; subject to the upstream MUI identifier allocation. */
#define MUIB_Curve (MUIB_AROS | 0x00001100)

/* Public tags: min/max in native signed LONG units; min must be < max. */
#define MUIA_Curve_MinX          (MUIB_Curve | 0x01) /* ISG LONG */
#define MUIA_Curve_MaxX          (MUIB_Curve | 0x02) /* ISG LONG */
#define MUIA_Curve_MinY          (MUIB_Curve | 0x03) /* ISG LONG */
#define MUIA_Curve_MaxY          (MUIB_Curve | 0x04) /* ISG LONG */
#define MUIA_Curve_Interpolation (MUIB_Curve | 0x05) /* ISG ULONG */
#define MUIA_Curve_SnapX         (MUIB_Curve | 0x06) /* ISG ULONG; 0 disables */
#define MUIA_Curve_Revision      (MUIB_Curve | 0x07) /* ..G ULONG */
#define MUIA_Curve_Selected      (MUIB_Curve | 0x08) /* ..G ULONG */
#define MUIA_Curve_Count         (MUIB_Curve | 0x09) /* ..G ULONG */

#define MUIV_Curve_Interpolation_Hold   0UL
#define MUIV_Curve_Interpolation_Linear 1UL
#define MUIV_Curve_Interpolation_Smooth 2UL
#define MUIV_Curve_NoPoint              0xffffffffUL

/* Point coordinates belong to the caller's coordinate system, not pixels. */
struct Curve_Point
{
    LONG X;
    LONG Y;
};

#define MUIM_Curve_SetPoints    (MUIB_Curve | 0x20)
#define MUIM_Curve_InsertPoint  (MUIB_Curve | 0x21)
#define MUIM_Curve_RemovePoint  (MUIB_Curve | 0x22)
#define MUIM_Curve_MovePoint    (MUIB_Curve | 0x23)
#define MUIM_Curve_GetPoint     (MUIB_Curve | 0x24)
#define MUIM_Curve_Evaluate     (MUIB_Curve | 0x25)
#define MUIM_Curve_GetCursor    (MUIB_Curve | 0x26)

struct MUIP_Curve_SetPoints
{
    STACKED ULONG MethodID;
    STACKED const struct Curve_Point *Points;
    STACKED ULONG Count;
};
struct MUIP_Curve_InsertPoint
{
    STACKED ULONG MethodID;
    STACKED LONG X;
    STACKED LONG Y;
    STACKED ULONG *Index; /* optional output */
};
struct MUIP_Curve_RemovePoint
{
    STACKED ULONG MethodID;
    STACKED ULONG Index;
};
struct MUIP_Curve_MovePoint
{
    STACKED ULONG MethodID;
    STACKED ULONG Index;
    STACKED LONG X;
    STACKED LONG Y;
};
struct MUIP_Curve_GetPoint
{
    STACKED ULONG MethodID;
    STACKED ULONG Index;
    STACKED struct Curve_Point *Point;
};
struct MUIP_Curve_Evaluate
{
    STACKED ULONG MethodID;
    STACKED LONG X;
    STACKED LONG *Y;
};
struct MUIP_Curve_GetCursor
{
    STACKED ULONG MethodID;
    STACKED struct Curve_Point *Point;
};

#define CurveObject MUIOBJMACRO_START(MUIC_Curve)

#endif /* ZUNE_CURVE_H */
