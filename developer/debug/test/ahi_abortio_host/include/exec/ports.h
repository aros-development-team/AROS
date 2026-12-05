/*
    Copyright (C) 2026, The AROS Development Team. All rights reserved.
    Author: Michele Dipace (@kaffeine1)
*/

#ifndef EXEC_PORTS_H
#define EXEC_PORTS_H

#include <exec/lists.h>

#ifdef __AROSEXEC_SMP__
/* The test checks the lock's identity and models its state in the stubs. */
typedef struct {
    UBYTE unused;
} spinlock_t;

#define SPINLOCK_MODE_WRITE 1
#endif

struct MsgPort {
    struct List mp_MsgList;
#ifdef __AROSEXEC_SMP__
    spinlock_t mp_SpinLock;
#endif
};

struct Message {
    struct Node mn_Node;
    struct MsgPort *mn_ReplyPort;
};

#endif /* EXEC_PORTS_H */
