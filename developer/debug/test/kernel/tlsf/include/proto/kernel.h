/* Host declarations for the kernel allocator regression test. */
#ifndef TEST_PROTO_KERNEL_H
#define TEST_PROTO_KERNEL_H
#include <exec/types.h>
ULONG KrnBacktraceFromFrame(APTR frame, APTR *pcs, ULONG count);
#endif
