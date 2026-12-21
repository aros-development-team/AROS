/*
    Copyright (C) 2026, The AROS Development Team. All rights reserved.
*/
#ifndef TEST_PROCESS_STACK_ABI_H
#define TEST_PROCESS_STACK_ABI_H

/* Guest ABI and child entry layout, available to fixtures built against
   source revisions before the bridge gave these constants names. */
#define M68K_TASK_NAME                  10
#define M68K_TC_SPREG                   54
#define M68K_TC_SPLOWER                 58
#define M68K_TC_SPUPPER                 62
#define M68K_PR_STACKSIZE               132
#define M68K_PR_STACKBASE               144
#define M68KEMU_CHILD_STACK_RESERVE     16

#endif
