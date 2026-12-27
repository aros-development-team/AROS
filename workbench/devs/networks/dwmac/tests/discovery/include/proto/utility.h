#ifndef DWMAC_DISCOVERY_TEST_PROTO_UTILITY_H
#define DWMAC_DISCOVERY_TEST_PROTO_UTILITY_H

#include <exec/types.h>
struct TagItem;
IPTR GetTagData(ULONG tag, IPTR defaultValue, struct TagItem *items);

#endif
