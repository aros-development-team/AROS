/*
    Copyright (C) 2026, The AROS Development Team. All rights reserved.
    Author: Michele Dipace (@kaffeine1)
*/

#ifndef EXEC_LISTS_H
#define EXEC_LISTS_H

#include <exec/nodes.h>

/* The shared header layout supplies the Exec head and tail sentinels. */
struct List {
    struct Node *lh_Head;
    struct Node *lh_Tail;
    struct Node *lh_TailPred;
};

struct MinList {
    struct MinNode *mlh_Head;
    struct MinNode *mlh_Tail;
    struct MinNode *mlh_TailPred;
};

#endif /* EXEC_LISTS_H */
