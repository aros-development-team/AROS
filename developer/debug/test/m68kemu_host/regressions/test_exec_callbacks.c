/*
    Copyright (C) 2026, The AROS Development Team. All rights reserved.
*/

#include "callback_fixture.h"

static APTR NewCreateTaskA(struct TagItem *tags)
{
    CHECK(!FindTagItem(TASKTAG_PC, tags));
    CHECK(!FindTagItem(TASKTAG_FINALPC, tags));
    CHECK(!FindTagItem(TASKTAG_PRELAUNCHHOOK, tags));
    return arena + OBJECT;
}

static APTR NewAddTask(const void *task, const void *start, const void *end, struct TagItem *tags)
{
    CHECK(!start);
    CHECK(!end);
    CHECK(!FindTagItem(TASKTAG_PRELAUNCHHOOK, tags));
    return arena + OBJECT;
}

static IPTR NewStackSwap(const void *stack, const void *function, const void *args)
{
    CHECK(!function);
    return 12;
}

static APTR compare(const void *root, const void *key, const void *func)
{
    CHECK(!func);
    return arena + OBJECT;
}
#define AVL_FindPrevNodeByKey compare
#define AVL_FindNextNodeByKey compare

#include "callback_vectors.inc"

int main(void)
{
    item(LIST, TASKTAG_PC, CODE);
    item(LIST + 8, TASKTAG_FINALPC, CODE + 4);
    item(LIST + 16, TASKTAG_PRELAUNCHHOOK, CODE + 8);
    item(LIST + 24, TAG_DONE, 0);
    regs.a[0] = LIST;
    CHECK(!CALL(exec_918));
    regs.a[1] = OBJECT;
    regs.a[2] = CODE;
    regs.a[3] = CODE + 4;
    regs.a[4] = LIST + 16;
    CHECK(!CALL(exec_1056));

    regs.a[0] = OBJECT;
    regs.a[1] = CODE;
    CHECK(!CALL(exec_804));
    regs.a[1] = OBJECT + 4;
    CHECK(!CALL(exec_882));
    CHECK(!CALL(exec_894));

    CHECK(!strcmp(AVL_852, "thunk_exec_AVL_AddNode"));
    CHECK(!strcmp(AVL_858, "thunk_exec_AVL_RemNodeByAddress"));
    CHECK(!strcmp(AVL_864, "thunk_exec_AVL_RemNodeByKey"));
    CHECK(!strcmp(AVL_870, "thunk_exec_AVL_FindNode"));
    CHECK(!strcmp(AVL_876, "thunk_exec_AVL_FindPrevNodeByAddress"));
    CHECK(!strcmp(AVL_882, "thunk_exec_AVL_FindPrevNodeByKey"));
    CHECK(!strcmp(AVL_888, "thunk_exec_AVL_FindNextNodeByAddress"));
    CHECK(!strcmp(AVL_894, "thunk_exec_AVL_FindNextNodeByKey"));
    CHECK(!strcmp(AVL_900, "thunk_exec_AVL_FindFirstNode"));
    CHECK(!strcmp(AVL_906, "thunk_exec_AVL_FindLastNode"));
    return failures != 0;
}
