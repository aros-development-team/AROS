/*
    Copyright (C) 2026, The AROS Development Team. All rights reserved.
    Author: Michele Dipace (@kaffeine1)
*/

#ifndef EXEC_IO_H
#define EXEC_IO_H

#include <exec/ports.h>

struct Unit {
    struct MsgPort unit_MsgPort;
};

struct IOStdReq {
    struct Message io_Message;
    struct Unit *io_Unit;
    UWORD io_Command;
    UBYTE io_Flags;
    BYTE io_Error;
    ULONG io_Actual;
    ULONG io_Length;
};

#define CMD_RESET 1
#define CMD_READ  2
#define CMD_WRITE 3
#define CMD_START 7
#define IOF_QUICK (1U << 0)

#endif /* EXEC_IO_H */
