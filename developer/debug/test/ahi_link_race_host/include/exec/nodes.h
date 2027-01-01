/*
    Copyright (C) 2026, The AROS Development Team. All rights reserved.
*/

#ifndef EXEC_NODES_H
#define EXEC_NODES_H

#include <exec/types.h>

struct Node {
    struct Node *ln_Succ;
    struct Node *ln_Pred;
    UBYTE ln_Type;
    BYTE ln_Pri;
};

struct MinNode {
    struct MinNode *mln_Succ;
    struct MinNode *mln_Pred;
};

#define NT_MESSAGE  5
#define NT_REPLYMSG 7

#endif /* EXEC_NODES_H */
