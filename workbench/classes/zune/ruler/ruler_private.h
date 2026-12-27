#ifndef RULER_PRIVATE_H
#define RULER_PRIVATE_H
#include "ruler.h"

struct Ruler_DATA
{
    struct RulerView view;
    QUAD *markers;
    ULONG count;
    QUAD position;
    ULONG changed;
    BOOL selected;
    BOOL horiz;
    BOOL explicitThickness;
    BOOL shown;
    BOOL dragging;
    BOOL handlerAdded;
    struct MUI_EventHandlerNode ehn;
};
#endif
