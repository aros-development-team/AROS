/*
    Copyright (C) 2026, The AROS Development Team. All rights reserved.

    m68kjit engine: the code generator of a processor without one
    (m68kjit_backend.h). It generates nothing, so the engine reports that
    it cannot run here (M68KENG_ERR_NOHOST) and m68kemu.library keeps its
    interpreter. A processor with a code generator has its own
    m68kjit_backend.c in arch/<cpu>-all/m68kjit, which the build takes in
    place of this one.
*/

#include "m68kjit_backend.h"

const char hjb_engine_name[] = "m68kjit 1.0 (no translator for this processor)";

int hjb_runs(void)
{
    return 0;
}

size_t hjb_trans_bytes(void)
{
    return 1;
}

size_t hjb_glue(void *trans, uint8_t *buf, size_t cap, uintptr_t origin, struct HJGlue *g)
{
    (void)trans; (void)buf; (void)cap; (void)origin; (void)g;
    return 0;
}

size_t hjb_block(void *trans, const struct HJGlue *g, const struct HJInsn *in, unsigned n,
                 uint32_t start, uint8_t *buf, size_t cap, uintptr_t origin)
{
    (void)trans; (void)g; (void)in; (void)n; (void)start; (void)buf; (void)cap; (void)origin;
    return 0;
}

void hjb_sync(void)
{
}

#ifdef M68KJIT_TEST_SEAMS
int hjb_encoder_self_test(char *message, unsigned long size)
{
    (void)message; (void)size;
    return 0;
}
#endif
