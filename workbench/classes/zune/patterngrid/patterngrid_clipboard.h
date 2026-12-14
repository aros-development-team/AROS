#ifndef PATTERNGRID_CLIPBOARD_H
#define PATTERNGRID_CLIPBOARD_H

#include <exec/types.h>

BOOL Grid_WriteClipboard(const UBYTE *text, ULONG length);
UBYTE *Grid_ReadClipboard(ULONG limit, ULONG *length);

#endif
