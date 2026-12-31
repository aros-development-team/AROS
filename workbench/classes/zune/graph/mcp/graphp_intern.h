#ifndef _GRAPHP_INTERN_H_
#define _GRAPHP_INTERN_H_

/*
    Copyright (C) 2026, The AROS Development Team. All rights reserved.
*/

#include <exec/types.h>
#include <utility/hooks.h>
#include <intuition/classusr.h>

#include "../graph_prefs.h"

/*** Private methods ********************************************************/
#define MUIM_GraphP_PlotActive          (MUIB_Graph | 0x00000050)
#define MUIM_GraphP_PlotChanged         (MUIB_Graph | 0x00000051)
#define MUIM_GraphP_PlotAdd             (MUIB_Graph | 0x00000052)
#define MUIM_GraphP_PlotRemove          (MUIB_Graph | 0x00000053)

/*** Instance data **********************************************************/
struct GraphP_DATA
{
    Object *gp_LabelFont;       /* String gadget of the font Popasl */
    Object *gp_LabelPen;        /* Poppen */
    Object *gp_PlotList;        /* List of the palette's pen specifications */
    Object *gp_PlotPen;         /* Poppen editing the active list entry */
    Object *gp_PlotRemove;      /* Button */
    struct Hook gp_DisplayHook;
    TEXT gp_Number[12];         /* display hook: entry number column */
    TEXT gp_Colour[48];         /* display hook: colour column */
};

#endif /* _GRAPHP_INTERN_H_ */
