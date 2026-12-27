/* Host declarations for the kernel allocator regression test. */
#ifndef TEST_PROTO_EXEC_H
#define TEST_PROTO_EXEC_H
#include <exec/types.h>
struct SignalSemaphore;
APTR AllocMem(IPTR size, ULONG flags);
void FreeMem(APTR ptr, IPTR size);
void ObtainSemaphore(struct SignalSemaphore *semaphore);
void ReleaseSemaphore(struct SignalSemaphore *semaphore);
void CopyMemQuick(const APTR src, APTR dst, IPTR size);
APTR OpenResource(CONST_STRPTR name);
APTR FindTask(CONST_STRPTR name);
#endif
