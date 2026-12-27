#ifndef _GRAPH_PREFS_H_
#define _GRAPH_PREFS_H_

/*
    Copyright (C) 2026, The AROS Development Team. All rights reserved.
*/

/*
 * Configuration items shared by Graph.mcc and Graph.mcp. The items are kept
 * in the application's configuration dataspace and read by the class with
 * MUIM_GetConfigItem.
 */

#include "graph.h"

/* STRPTR "name/size", as produced by a Popasl font requester. A missing or
 * empty item selects the font of the graph object. */
#define MUICFG_Graph_LabelFont          (MUIB_Graph | 0x00000040)
/* struct MUI_PenSpec; the pen the information text is drawn with. */
#define MUICFG_Graph_LabelPen           (MUIB_Graph | 0x00000041)
/* STRPTR; the plot palette as pen specifications separated by
 * GRAPH_PLOTPEN_SEPARATOR. The number of entries is not fixed. A source that
 * was given no pen is drawn with the entry selected by its index, modulo the
 * number of entries. */
#define MUICFG_Graph_PlotPens           (MUIB_Graph | 0x00000042)
#define GRAPH_PLOTPEN_SEPARATOR         '|'

/* Values used while an item is not stored. The graph is drawn on a fixed
 * light background, so the defaults are fixed colours and not theme pens. */
#define GRAPH_DEFAULT_LABELPEN          "r00000000,00000000,00000000"
#define GRAPH_DEFAULT_PLOTPENS \
    "r9B9B9B9B,DEDEDEDE,C0C0C0C0|" \
    "r9E9E9E9E,9B9B9B9B,DEDEDEDE|" \
    "rDEDEDEDE,9B9B9B9B,BABABABA|" \
    "rDEDEDEDE,B5B5B5B5,9B9B9B9B|" \
    "rDEDEDEDE,9B9B9B9B,9E9E9E9E|" \
    "rA6A6A6A6,DEDEDEDE,9B9B9B9B|" \
    "r9B9B9B9B,B2B2B2B2,DEDEDEDE|" \
    "rE4E4E4E4,EBEBEBEB,2A2A2A2A"

#endif /* _GRAPH_PREFS_H_ */
