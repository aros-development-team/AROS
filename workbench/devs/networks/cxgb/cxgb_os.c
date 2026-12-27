/*
    Copyright (C) 2026, The AROS Development Team. All rights reserved.

    Desc: Chelsio T3 10GbE SANA-II driver: what the hardware layer asks of
          the system, and finding the adapter on the PCI bus.
*/

#include <aros/debug.h>

#include <exec/types.h>
#include <exec/memory.h>
#include <devices/timer.h>
#include <hidd/pci.h>
#include <aros/asmcall.h>
#include <utility/tagitem.h>
#include <proto/exec.h>
#include <proto/oop.h>
#include <proto/timer.h>

#include <stdarg.h>

#include "cxgb.h"

#undef HiddPCIDeviceAttrBase
#define HiddPCIDeviceAttrBase   (cxgb_base->cxm_PCIDeviceAttrBase)
#undef OOPBase
#define OOPBase                 (cxgb_base->cxm_OOPBase)

/* One adapter per device; the hardware layer's callbacks carry no context for delays and messages */
static struct CXGBBase *cxgb_base;
struct Device *TimerBase;

/* PCI ids of the T3 family and their row in the hardware layer's board table, as in the reference driver */
static const struct { UWORD device; UBYTE board; } cxgb_ids[] =
{
    { 0x0020, 0 }, { 0x0021, 1 }, { 0x0022, 2 }, { 0x0023, 3 }, { 0x0024, 1 }, { 0x0025, 3 }, { 0x0026, 2 },
    { 0x0030, 2 }, { 0x0031, 3 }, { 0x0032, 1 }, { 0x0033, 4 }, { 0x0035, 6 }, { 0x0036, 3 }, { 0x0037, 7 },
    { 0, 0 }
};

void cxgb_os_log(const char *fmt, ...)
{
    va_list ap;

    va_start(ap, fmt);
    bug("[cxgb] ");
    vkprintf(fmt, ap);
    va_end(ap);
}

/* Microsecond delays of the hardware layer: a spin. TimerBase is set before the adapter is looked for */
void cxgb_os_udelay(unsigned long usec)
{
    struct EClockVal start, now;
    UQUAD freq, ticks, t0;

    freq = ReadEClock(&start);
    t0 = ((UQUAD)start.ev_hi << 32) | start.ev_lo;
    ticks = (freq * usec + 999999) / 1000000 + 1;
    do
    {
        ReadEClock(&now);
    } while ((((UQUAD)now.ev_hi << 32) | now.ev_lo) - t0 < ticks);
}

/* Millisecond delays wait on timer.device; only tasks ask for them */
void cxgb_os_msleep(unsigned long msec)
{
    struct timerequest tr;
    struct MsgPort port;

    memset(&port, 0, sizeof(port));
    port.mp_Node.ln_Type = NT_MSGPORT;
    port.mp_Flags = PA_SIGNAL;
    port.mp_SigBit = SIGB_SINGLE;
    port.mp_SigTask = FindTask(NULL);
    NEWLIST(&port.mp_MsgList);

    tr = *cxgb_base->cxm_TimerReq;
    tr.tr_node.io_Message.mn_Node.ln_Type = NT_REPLYMSG;
    tr.tr_node.io_Message.mn_ReplyPort = &port;
    tr.tr_node.io_Command = TR_ADDREQUEST;
    tr.tr_time.tv_secs = msec / 1000;
    tr.tr_time.tv_micro = (msec % 1000) * 1000;

    SetSignal(0, SIGF_SINGLE);
    DoIO((struct IORequest *)&tr);
}

void cxgb_os_mdio_lock(struct adapter *a)    { ObtainSemaphore(&((struct CXGBBase *)a->os)->cxm_MDIOSem); }
void cxgb_os_mdio_unlock(struct adapter *a)  { ReleaseSemaphore(&((struct CXGBBase *)a->os)->cxm_MDIOSem); }
void cxgb_os_elmer_lock(struct adapter *a)   { ObtainSemaphore(&((struct CXGBBase *)a->os)->cxm_ElmerSem); }
void cxgb_os_elmer_unlock(struct adapter *a) { ReleaseSemaphore(&((struct CXGBBase *)a->os)->cxm_ElmerSem); }

uint32_t cxgb_os_pci_read(struct adapter *a, int reg, int width)
{
    OOP_Object *dev = cxgb_base->cxm_PCIDevice;

    if (width == 4) return HIDD_PCIDevice_ReadConfigLong(dev, reg);
    if (width == 2) return HIDD_PCIDevice_ReadConfigWord(dev, reg);
    return HIDD_PCIDevice_ReadConfigByte(dev, reg);
}

void cxgb_os_pci_write(struct adapter *a, int reg, uint32_t val, int width)
{
    OOP_Object *dev = cxgb_base->cxm_PCIDevice;

    if (width == 4) HIDD_PCIDevice_WriteConfigLong(dev, reg, val);
    else if (width == 2) HIDD_PCIDevice_WriteConfigWord(dev, reg, val);
    else HIDD_PCIDevice_WriteConfigByte(dev, reg, val);
}

int t3_os_find_pci_capability(adapter_t *a, int cap)
{
    int ptr, guard = 48;

    if (!(cxgb_os_pci_read(a, 0x06, 2) & 0x10))
        return 0;
    ptr = cxgb_os_pci_read(a, 0x34, 1) & 0xfc;
    while (ptr && guard--)
    {
        if ((int)cxgb_os_pci_read(a, ptr, 1) == cap)
            return ptr;
        ptr = cxgb_os_pci_read(a, ptr + 1, 1) & 0xfc;
    }
    return 0;
}

static uint32_t cxgb_saved_cfg[16];

int t3_os_pci_save_state(struct adapter *a)
{
    int i;

    for (i = 0; i < 16; i++)
        cxgb_saved_cfg[i] = cxgb_os_pci_read(a, i * 4, 4);
    return 0;
}

int t3_os_pci_restore_state(struct adapter *a)
{
    int i;

    for (i = 15; i >= 0; i--)
        cxgb_os_pci_write(a, i * 4, cxgb_saved_cfg[i], 4);
    return 0;
}

void *cxgb_os_dma_alloc(struct adapter *a, unsigned long size, uint64_t *bus)
{
    OOP_Object *drv = cxgb_base->cxm_PCIDriver;
    void *mem = HIDD_PCIDriver_AllocPCIMem(drv, size);

    if (mem)
    {
        memset(mem, 0, size);
        *bus = (uint64_t)(IPTR)HIDD_PCIDriver_CPUtoPCI(drv, mem);
    }
    return mem;
}

void cxgb_os_dma_free(struct adapter *a, void *mem, unsigned long size)
{
    HIDD_PCIDriver_FreePCIMem(cxgb_base->cxm_PCIDriver, mem);
}

void *cxgb_os_alloc(unsigned long size) { return AllocMem(size, MEMF_PUBLIC | MEMF_CLEAR); }
void cxgb_os_free(void *mem, unsigned long size) { FreeMem(mem, size); }

/* The memory and bus master bits do not survive a chip reset; the pin is allowed unless MSI is in use */
void cxgb_os_pci_enable(struct adapter *a)
{
    uint32_t cmd = cxgb_os_pci_read(a, 4, 2) | 0x6;

    if (cxgb_base->cxm_MSI)
        cmd |= 0x400;
    else
        cmd &= ~0x400;
    cxgb_os_pci_write(a, 4, cmd, 2);
}

static IPTR cxgb_attr(OOP_Object *o, ULONG id)
{
    IPTR v = 0;

    OOP_GetAttr(o, id, &v);
    return v;
}

AROS_UFH3(static void, cxgb_enumerate,
    AROS_UFHA(struct Hook *, hook, A0),
    AROS_UFHA(OOP_Object *, device, A2),
    AROS_UFHA(APTR, message, A1))
{
    AROS_USERFUNC_INIT

    struct CXGBBase *base = hook->h_Data;
    UWORD product;
    int i;

    if (base->cxm_PCIDevice || cxgb_attr(device, aHidd_PCIDevice_VendorID) != 0x1425)
        return;
    product = cxgb_attr(device, aHidd_PCIDevice_ProductID);
    for (i = 0; cxgb_ids[i].device; i++)
    {
        if (cxgb_ids[i].device == product)
        {
            base->cxm_PCIDevice = device;
            base->cxm_Info = t3_get_adapter_info(cxgb_ids[i].board);
            D(bug("[cxgb] found 1425:%04x\n", product);)
            break;
        }
    }

    AROS_USERFUNC_EXIT
}

BOOL CXGB_FindAdapter(struct CXGBBase *base)
{
    struct Hook hook = { .h_Entry = (IPTR (*)())cxgb_enumerate, .h_Data = base };
    struct TagItem none[] = {{ TAG_DONE, 0 }};
    struct pHidd_PCI_EnumDevices msg;
    struct adapter *adap = &base->cxm_Adapter;
    IPTR regs;
    int i;

    cxgb_base = base;
    TimerBase = base->cxm_TimerBase;

    base->cxm_PCIDeviceAttrBase = OOP_ObtainAttrBase((CONST_STRPTR)IID_Hidd_PCIDevice);
    if (!base->cxm_PCIDeviceAttrBase)
        return FALSE;
    base->cxm_PCI = OOP_NewObject(NULL, (CONST_STRPTR)CLID_Hidd_PCI, NULL);
    if (!base->cxm_PCI)
        return FALSE;
    msg.mID = OOP_GetMethodID((CONST_STRPTR)IID_Hidd_PCI, moHidd_PCI_EnumDevices);
    msg.callback = &hook;
    msg.requirements = none;
    OOP_DoMethod(base->cxm_PCI, (OOP_Msg)&msg);
    if (!base->cxm_PCIDevice || !base->cxm_Info)
        return FALSE;

    base->cxm_PCIDriver = (OOP_Object *)cxgb_attr(base->cxm_PCIDevice, aHidd_PCIDevice_Driver);
    regs = cxgb_attr(base->cxm_PCIDevice, aHidd_PCIDevice_Base0);
    base->cxm_RegSize = cxgb_attr(base->cxm_PCIDevice, aHidd_PCIDevice_Size0);

    adap->os = base;
    adap->regs = HIDD_PCIDriver_MapPCI(base->cxm_PCIDriver, (APTR)regs, base->cxm_RegSize);
    if (!adap->regs)
        return FALSE;
    cxgb_os_pci_enable(adap);
    for (i = 0; i < MAX_NPORTS; i++)
    {
        adap->port[i].adapter = adap;
        adap->port[i].ifp = &adap->port[i];
        adap->port[i].port_id = i;
    }
    if (t3_read_reg(adap, A_PL_REV) == 0xffffffff)
    {
        D(bug("[cxgb] register block reads all ones\n");)
        return FALSE;
    }
    if (t3_prep_adapter(adap, base->cxm_Info, 1) < 0)
    {
        D(bug("[cxgb] adapter preparation failed\n");)
        return FALSE;
    }
    cxgb_os_pci_enable(adap);
    if (adap->params.nports > CXGB_MAX_UNITS)
        adap->params.nports = CXGB_MAX_UNITS;
    for (i = 0; i < (int)adap->params.nports; i++)
    {
        struct port_info *pi = &adap->port[i];

        pi->tx_chan = i >= base->cxm_Info->nports0;
        pi->txpkt_intf = pi->tx_chan ? 2 * (i - base->cxm_Info->nports0) + 1 : 2 * i;
        pi->first_qset = i;
        pi->nqsets = 1;
        base->cxm_RXMap[pi->txpkt_intf] = i;
    }
    {
        u32 vers = 0;

        t3_get_fw_version(adap, &vers);
        D(bug("[cxgb] %s rev %u, %u ports, firmware %u.%u.%u\n", base->cxm_Info->desc, adap->params.rev,
              adap->params.nports, G_FW_VERSION_MAJOR(vers), G_FW_VERSION_MINOR(vers), G_FW_VERSION_MICRO(vers));)
    }
    return TRUE;
}

void CXGB_ReleaseAdapter(struct CXGBBase *base)
{
    if (base->cxm_Adapter.regs)
    {
        HIDD_PCIDriver_UnmapPCI(base->cxm_PCIDriver, (APTR)base->cxm_Adapter.regs, base->cxm_RegSize);
        base->cxm_Adapter.regs = NULL;
    }
    if (base->cxm_PCI)
    {
        OOP_DisposeObject(base->cxm_PCI);
        base->cxm_PCI = NULL;
    }
    if (base->cxm_PCIDeviceAttrBase)
    {
        OOP_ReleaseAttrBase((CONST_STRPTR)IID_Hidd_PCIDevice);
        base->cxm_PCIDeviceAttrBase = 0;
    }
}
