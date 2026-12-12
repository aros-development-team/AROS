#ifndef DWMAC_DISCOVERY_TEST_PROTO_KERNEL_H
#define DWMAC_DISCOVERY_TEST_PROTO_KERNEL_H

#include <exec/types.h>
APTR KrnGetBootInfo(void);
BOOL KrnMapGlobal(APTR physical, APTR virtualAddress, ULONG size, ULONG flags);

#endif
