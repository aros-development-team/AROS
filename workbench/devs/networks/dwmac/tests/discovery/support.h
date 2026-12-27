#ifndef DWMAC_DISCOVERY_TEST_SUPPORT_H
#define DWMAC_DISCOVERY_TEST_SUPPORT_H

#include <exec/types.h>
#include <utility/tagitem.h>

#ifndef DWMAC_H
#define DWMAC_H
#endif

struct Library;
struct DWMACBase {
    APTR dwm_KernelBase;
    APTR dwm_UtilityBase;
};

struct dwmac_hw {
    BOOL gmac3;
    IPTR phys;
    IPTR size;
    IPTR base;
    ULONG irq;
    ULONG phyAddr;
    ULONG csrClock;
    ULONG maxSpeed;
    ULONG rxFifo;
    ULONG txFifo;
    BOOL haveMacAddr;
    UBYTE macAddr[6];
};

BOOL DWMAC_Discover(struct DWMACBase *base, struct dwmac_hw *hw);

#endif
