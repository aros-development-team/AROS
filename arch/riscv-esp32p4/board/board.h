#ifndef ESP32P4_BOARD_H
#define ESP32P4_BOARD_H

/* A SoC image must have exactly one board profile at compile time. */
#if defined(P4_BOARD_JC1060P470C) && P4_BOARD_JC1060P470C == 1
#include "jc1060p470c.h"
#else
_Static_assert(0, "No supported ESP32-P4 board profile was selected");
#endif

#endif
