/*
    Copyright (C) 2004-2026, The AROS Development Team. All rights reserved.

    Desc: PCI direct bus driver, for i386/x86_64 native.
*/

#include <aros/debug.h>

#include <proto/exec.h>
#include <proto/kernel.h>
#include <proto/utility.h>
#include <proto/oop.h>
#include <proto/acpica.h>

#include <aros/symbolsets.h>
#include <hidd/hidd.h>
#include <hidd/pci.h>
#include <hardware/pci.h>
#include <oop/oop.h>
#include <utility/tagitem.h>

#include <acpica/acnames.h>
#include <acpica/accommon.h>

#include <asm/io.h>

#include <string.h>

#include "pcipc.h"

#define DMMIO(x)
#define DIRQ(x)

/* Guaranteed identity mapped by core_SetupMMU(), and its page granularity */
#define PCIPC_IDENTITYMAPPED    (128ULL << 30)
#define PCIPC_MAPPAGESIZE       (2 * 1024 * 1024)

#if defined(ACPI_CA_VERSION) && (ACPI_CA_VERSION >= 0x20250404)
#define ACPICARoutingSrc Source
#else
#define ACPICARoutingSrc u.Source
#endif

/*
 * N.B. Do not move/remove/refactor the following variable unless you fully
 * understand the implications. It must be an explicit global variable for the
 * following reasons:
 *  - Linking with the linklib: acpica.library is a stack-call library, which
 *    means that its functions are always called through a stub linklib.
 *    Linking with the linklib will fail if ACPICABase is not a global variable.
 *  - acpica.library is optional: this class must still be able to run if
 *    acpica.library is unavailable. If ACPICABase is not defined as a global
 *    variable, the autoinit system will create one. However, in that case the
 *    autoinit system will also take over the opening of the library, and not
 *    allow this class to be loaded if the library isn't found.
 */
struct Library *ACPICABase;

const char pcipcHWPCI[] = "IA32-native Direct Access PCI Bus Controller";
const char pcipcHWPCIE[] = "IA32-native PCI Express Controller";

struct acpiHostBridge
{
    struct MinNode      ahb_Node;
    ACPI_HANDLE         ahb_Handle;
    UWORD               ahb_Segment;
    UBYTE               ahb_Bus;                /* The first bus behind the bridge */
    struct MinList      ahb_irqRoutingTable;
};

/*
 * The address of a function's configuration space in the ECAM window the
 * MCFG table describes for its segment and bus, or 0 if there is none.
 */
IPTR PCIPC_ECAMAddress(struct pcipc_staticdata *psd, UWORD segment, UBYTE bus, UBYTE dev, UBYTE sub)
{
    ACPI_MCFG_ALLOCATION *alloc;
    ULONG offset;

    if (!psd->pcipc_acpiMcfgTbl)
        return 0;

    for (offset = sizeof(ACPI_TABLE_MCFG);
         offset + sizeof(ACPI_MCFG_ALLOCATION) <= psd->pcipc_acpiMcfgTbl->Header.Length;
         offset += sizeof(ACPI_MCFG_ALLOCATION))
    {
        alloc = ACPI_ADD_PTR(ACPI_MCFG_ALLOCATION, psd->pcipc_acpiMcfgTbl, offset);

        if ((alloc->PciSegment == segment) &&
            (bus >= alloc->StartBusNumber) && (bus <= alloc->EndBusNumber))
        {
            return ((IPTR)alloc->Address) | ((IPTR)(bus - alloc->StartBusNumber) << 20) |
                   ((dev & 31) << 15) | ((sub & 7) << 12);
        }
    }

    return 0;
}

/*
 * The configuration mechanisms only reach segment 0. The other segments are
 * accessible through their ECAM window alone.
 */
ULONG PCIPC_ReadConfigLong(struct pcipc_staticdata *psd, UWORD segment, UBYTE bus, UBYTE dev, UBYTE sub, UWORD reg)
{
    IPTR ecam;

    if (!segment)
        return psd->ReadConfigLong(bus, dev, sub, reg);

    ecam = PCIPC_ECAMAddress(psd, segment, bus, dev, sub);
    if (!ecam)
        return 0xffffffff;

    return *(ULONG volatile *)(ecam + (reg & 0xffc));
}

/*
    We overload the New method in order to introduce the HardwareName attributes.
*/
OOP_Object *PCIPC__Root__New(OOP_Class *cl, OOP_Object *o, struct pRoot_New *msg)
{
    struct MinList *routingtable = (struct MinList *)GetTagData(aHidd_PCIDriver_IRQRoutingTable, 0, msg->attrList);
    struct pRoot_New ncMsg;
    struct TagItem ncTags[] =
    {
        { aHidd_Name,           (IPTR)"pcipc.hidd"                              },
        { TAG_DONE,             0                                               }
    };
    UWORD segment = (UWORD)GetTagData(aHidd_PCIDriver_Segment, 0, msg->attrList);
    UBYTE firstBus = (UBYTE)GetTagData(aHidd_PCIDriver_FirstBus, 0, msg->attrList);
    OOP_Object *controllerObj;

    D(bug("[PCIPC:Driver] %s: IRQ Routing Table @ 0x%p\n", __func__, routingtable);)

    ncMsg.mID      = msg->mID;
    ncMsg.attrList = ncTags;

    if (msg->attrList)
    {
        ncTags[1].ti_Tag  = TAG_MORE;
        ncTags[1].ti_Data = (IPTR)msg->attrList;
    }

    controllerObj = (OOP_Object *)OOP_DoSuperMethod(cl, o, &ncMsg.mID);
    if (controllerObj)
    {
        struct PCIPCBusData *data = OOP_INST_DATA(cl, controllerObj);
        struct Node *tmp1, *tmp2;

        D(bug("[PCIPC:Driver] %s: controller Object created @ 0x%p\n", __func__, controllerObj);)

        NEWLIST(&data->irqRoutingTable);
        if (routingtable)
        {
            D(bug("[PCIPC:Driver] %s: transferring IRQ routing information..\n", __func__);)
            ForeachNodeSafe(routingtable, tmp1, tmp2)
            {
                Remove(tmp1);
                ADDTAIL(&data->irqRoutingTable, tmp1);
            }
        }

        data->segment = segment;

        /*
         * ECAM use is detected when the device at 0000:00:00.0 is found,
         * which only happens on the instance for that bus. The instances
         * for the other buses of the segment look at the same register.
         * A segment other than 0 is only accessible through ECAM.
         */
        if (segment)
            data->ecam = (APTR)PCIPC_ECAMAddress(PSD(cl), segment, firstBus, 0, 0);
        else if (firstBus)
            data->ecam = (APTR)(IPTR)PSD(cl)->ReadConfigLong(0, 0, 0, PCIEXBAR);

        /* The buses we operate start at the host bridge the firmware describes */
        PCIPC_DeclareFirmwareNodes(cl, controllerObj, segment, firstBus, PCIPC_ACPINODE_HOST, 0);
    }
    D(bug("[PCIPC:Driver] %s: returning 0x%p\n", __func__, controllerObj);)

    return controllerObj;
}

void PCIPC__Root__Get(OOP_Class *cl, OOP_Object *o, struct pRoot_Get *msg)
{
    struct PCIPCBusData *data = OOP_INST_DATA(cl, o);
    struct pcipc_staticdata *psd = PSD(cl);
    ULONG idx;
    BOOL handled = FALSE;

    if (IS_HIDD_ATTR(msg->attrID, idx))
    {
        switch (idx)
        {
            case aoHidd_HardwareName:
                handled = TRUE;
                if (!data->ecam)
                    *msg->storage = (IPTR)pcipcHWPCI;
                else
                    *msg->storage = (IPTR)pcipcHWPCIE;
                break;
        }
    }
    else if (IS_PCIDRV_ATTR(msg->attrID, idx))
    {
        switch (idx)
        {
            case aoHidd_PCIDriver_DeviceClass:
                handled = TRUE;
                *msg->storage = (IPTR)psd->pcipcDeviceClass;
                break;

            case aoHidd_PCIDriver_IRQRoutingTable:
                handled = TRUE;
                if (IsListEmpty(&data->irqRoutingTable))
                    *msg->storage = (IPTR)NULL;
                else
                    *msg->storage = (IPTR)&data->irqRoutingTable;
                break;
        }
    }
    if (!handled)
    {
        OOP_DoSuperMethod(cl, o, (OOP_Msg)msg);
    }
}

ULONG PCIPC__Hidd_PCIDriver__ReadConfigLong(OOP_Class *cl, OOP_Object *o,
                                            struct pHidd_PCIDriver_ReadConfigLong *msg)
{
    struct PCIPCBusData *data = OOP_INST_DATA(cl, o);
    struct PCIPCDeviceData *devdata = OOP_INST_DATA(PSD(cl)->pcipcDeviceClass, msg->device);

    if ((data->ecam && devdata->mmconfig) ||
        (devdata->mmconfig && (msg->reg < 0x100)))
    {
        /* use MMIO long read access for ECAM */
        ULONG configLong = *(ULONG volatile *) (devdata->mmconfig + (msg->reg & 0xffc));

        DMMIO(bug("[PCIPC:Driver] %s: MMIO Read @ %p = %08x\n", __func__, (devdata->mmconfig + (msg->reg & 0xffc)), configLong));

        return configLong;
    }
    else
    {
        /*
            Use legacy access if MMIO isnt possible.
        */
        return PCIPC_ReadConfigLong(PSD(cl), data->segment, msg->bus, msg->dev, msg->sub, msg->reg);
    }
}

UWORD PCIPC__Hidd_PCIDriver__ReadConfigWord(OOP_Class *cl, OOP_Object *o,
                                            struct pHidd_PCIDriver_ReadConfigWord *msg)
{
    struct PCIPCBusData *data = OOP_INST_DATA(cl, o);

    if (msg->reg & 1)
    {
        bug("[PCIPC:Driver] %s: missaligned word access! (reg = %u)\n", __func__, msg->reg);
    }

    return ReadSegConfigWord(PSD(cl), data->segment, msg->bus, msg->dev, msg->sub, msg->reg);
}

UBYTE PCIPC__Hidd_PCIDriver__ReadConfigByte(OOP_Class *cl, OOP_Object *o,
                                            struct pHidd_PCIDriver_ReadConfigByte *msg)
{
    struct PCIPCBusData *data = OOP_INST_DATA(cl, o);

    return ReadSegConfigByte(PSD(cl), data->segment, msg->bus, msg->dev, msg->sub, msg->reg);
}

void PCIPC__Hidd_PCIDriver__WriteConfigLong(OOP_Class *cl, OOP_Object *o,
                                            struct pHidd_PCIDriver_WriteConfigLong *msg)
{
    struct PCIPCBusData *data = OOP_INST_DATA(cl, o);
    struct PCIPCDeviceData *devdata = OOP_INST_DATA(PSD(cl)->pcipcDeviceClass, msg->device);

    if ((data->ecam && devdata->mmconfig) ||
        (devdata->mmconfig && (msg->reg < 0x100)))
    {
       /* use MMIO long read access for ECAM */
        ULONG volatile *longreg;
        longreg = (ULONG volatile *) (devdata->mmconfig + (msg->reg & 0xffc));
        DMMIO(bug("[PCIPC:Driver] %s: MMIO Write %08x @ %p\n", __func__, msg->val, longreg));
        *longreg = msg->val;
    }
    else
    {
        /*
            Use legacy access if MMIO isnt possible.
        */
        if (!data->segment)
            PSD(cl)->WriteConfigLong(msg->bus, msg->dev, msg->sub, msg->reg, msg->val);
    }
}

/*
    A word write has to reach the hardware as a word. The base class
    emulates this method with a read-modify-write of the containing long,
    which puts the neighbouring register back as well. For PCICS_COMMAND
    that neighbour is PCICS_STATUS, and handing its error bits back is a
    write-1-to-clear of every one that was latched.
*/
void PCIPC__Hidd_PCIDriver__WriteConfigWord(OOP_Class *cl, OOP_Object *o,
                                            struct pHidd_PCIDriver_WriteConfigWord *msg)
{
    struct PCIPCBusData *data = OOP_INST_DATA(cl, o);
    struct PCIPCDeviceData *devdata = OOP_INST_DATA(PSD(cl)->pcipcDeviceClass, msg->device);

    if (msg->reg & 1)
    {
        bug("[PCIPC:Driver] %s: missaligned word access! (reg = %u)\n", __func__, msg->reg);
    }

    if ((data->ecam && devdata->mmconfig) ||
        (devdata->mmconfig && (msg->reg < 0x100)))
    {
        /* use MMIO word write access for ECAM */
        UWORD volatile *wordreg;
        wordreg = (UWORD volatile *) (devdata->mmconfig + (msg->reg & 0xffe));
        DMMIO(bug("[PCIPC:Driver] %s: MMIO Write %04x @ %p\n", __func__, msg->val, wordreg));
        mmio_outw(msg->val, wordreg);
    }
    else
    {
        /*
            Use legacy access if MMIO isnt possible.
        */
        if (!data->segment)
            PSD(cl)->WriteConfigWord(msg->bus, msg->dev, msg->sub, msg->reg, msg->val);
    }
}

/*
    PCIDriver::MapPCI(Address, Length) - core_SetupMMU() identity maps at
    least the first 128GB, but firmware with Above-4G decoding can put a BAR
    anywhere in the 64bit space. Map anything beyond the window, or the
    caller faults on the first access.
*/
APTR PCIPC__Hidd_PCIDriver__MapPCI(OOP_Class *cl, OOP_Object *o,
                                   struct pHidd_PCIDriver_MapPCI *msg)
{
    APTR cpuaddr = (APTR)OOP_DoSuperMethod(cl, o, (OOP_Msg)msg);

#if (__WORDSIZE == 64)
    if ((cpuaddr) && (cpuaddr != (APTR)-1) &&
        (((UQUAD)(IPTR)cpuaddr + msg->Length) > PCIPC_IDENTITYMAPPED))
    {
        IPTR start = (IPTR)cpuaddr & ~(IPTR)(PCIPC_MAPPAGESIZE - 1);
        IPTR end = ((IPTR)cpuaddr + msg->Length + PCIPC_MAPPAGESIZE - 1) &
                    ~(IPTR)(PCIPC_MAPPAGESIZE - 1);

        DMMIO(bug("[PCIPC:Driver] %s: mapping 0x%p (%u bytes)\n", __func__,
                  cpuaddr, msg->Length);)

        if (!KrnMapGlobal((APTR)start, (APTR)start, end - start,
                          MAP_Readable | MAP_Writable | MAP_CacheInhibit))
        {
            bug("[PCIPC:Driver] %s: failed to map BAR @ 0x%p\n", __func__, cpuaddr);
            return NULL;
        }
    }
#endif

    return cpuaddr;
}

#undef _psd

/**************************************************************************
 * Class initialization and destruction
 **************************************************************************/

/* Parse an individual routing entry */
static void EnumPCIIRQ(struct pcipc_staticdata *psd, struct acpiHostBridge *ahb,
    ACPI_PCI_ROUTING_TABLE *item, UWORD bus_num)
{
    struct PCI_IRQRoutingEntry *n =
        AllocVec(sizeof(struct PCI_IRQRoutingEntry), MEMF_CLEAR | MEMF_ANY);

    if (n)
    {
        n->re_PCIBusNum = bus_num;
        n->re_PCIDevNum = (item->Address >> 16) & 0xFFFF;

        DIRQ(bug("[PCIPC:Driver] %s:  %02x:%02x.x", __func__, n->re_PCIBusNum,
            n->re_PCIDevNum);)

        n->re_IRQPin = item->Pin + 1;
        DIRQ(bug(" INT%c", 'A' + n->re_IRQPin - 1));

        /* NB: no strlen() here - it would pull in the stdc.library stub,
           and kickstart modules cannot auto-open stdc.library */
        if (item->ACPICARoutingSrc[0] != '\0')
        {
            DIRQ(bug(" '%s'\n", item->ACPICARoutingSrc));
            FreeVec(n);
        }
        else
        {
            DIRQ(bug(" using GSI %u\n", item->SourceIndex));
            n->re_IRQ = item->SourceIndex;
            ADDTAIL(&ahb->ahb_irqRoutingTable, n);
        }
    }
}

static void FindIRQRouting(struct pcipc_staticdata *psd, struct acpiHostBridge *ahb, ACPI_HANDLE parent,
    UBYTE bus_num)
{
    ACPI_HANDLE child = NULL;
    ACPI_BUFFER buffer;
    ACPI_STATUS status;

    DIRQ(bug("[PCIPC:Driver] %s: Scanning bus %d\n", __func__, bus_num);)

    /* Get routing table for current bus */
    buffer.Length = ACPI_ALLOCATE_BUFFER;
    status = AcpiGetIrqRoutingTable(parent, &buffer);
    if ((ACPI_SUCCESS(status)) && (buffer.Pointer))
    {
        ACPI_PCI_ROUTING_TABLE *entry;

        DIRQ(bug("[PCIPC:Driver] %s: Found _PRT\n", __func__);)

        /* Translate routing table entries into nodes for our own list */
        for (entry = buffer.Pointer; entry->Length != 0;
            entry = (APTR)entry + entry->Length)
        {
            EnumPCIIRQ(psd, ahb, entry, bus_num);
        }

        FreeVec(buffer.Pointer);
    }

    /* Walk current bus's devices, and process the buses on the other side of
     * any bridges found recursively */
    while (AcpiGetNextObject(ACPI_TYPE_DEVICE, parent, child, &child) == AE_OK)
    {
        ACPI_DEVICE_INFO *dev_info;

        DIRQ(bug("[PCIPC:Driver] %s: %02x device @ 0x%p\n",
                                __func__, bus_num, child);)

        /* Get device:function part of PCI address */
        status = AcpiGetObjectInfo(child, &dev_info);
        if (ACPI_SUCCESS(status))
        {
            if ((dev_info->Valid & ACPI_VALID_ADR) != 0)
            {
                ULONG address = (ULONG)dev_info->Address;
                UBYTE dev_num, func_num, child_bus_num;
                BOOL is_bridge;

                dev_num = address >> 16 & 0xff;
                func_num = address & 0xff;

                /* Check if this is a PCI-PCI bridge */
                is_bridge = ReadSegConfigWord(psd, ahb->ahb_Segment, bus_num, dev_num, func_num,
                    PCIBR_SUBCLASS) == 0x0604;

                /* Look for more routing tables */
                if (is_bridge)
                {
                    DIRQ(bug("[PCIPC:Driver] %s: Found a bridge at %02x:%02x.%x\n",
                        __func__, bus_num, dev_num, func_num);)

                    /* Get this bridge's bus number */
                    child_bus_num = ReadSegConfigByte(psd, ahb->ahb_Segment, bus_num, dev_num, func_num,
                        PCIBR_SECBUS);
                    FindIRQRouting(psd, ahb, child, child_bus_num);
                }
            }
            FreeVec(dev_info);
        }
    }

    return;
}

/* Evaluates an object of the namespace that has to be an integer */
static BOOL ACPIEvalInteger(ACPI_HANDLE handle, char *name, ULONG *value)
{
    ACPI_BUFFER buffer = { ACPI_ALLOCATE_BUFFER, NULL };
    BOOL found = FALSE;

    if (ACPI_SUCCESS(AcpiEvaluateObject(handle, name, NULL, &buffer)) && buffer.Pointer)
    {
        ACPI_OBJECT *obj = buffer.Pointer;

        if (obj->Type == ACPI_TYPE_INTEGER)
        {
            *value = (ULONG)obj->Integer.Value;
            found = TRUE;
        }
        FreeVec(buffer.Pointer);
    }

    return found;
}

/* Takes the start of the first bus number range among the resources */
static ACPI_STATUS ACPIHostBridgeBusNoCallback(ACPI_RESOURCE *resource, void *data)
{
    LONG *bus = (LONG *)data;
    ACPI_RESOURCE_ADDRESS64 addr;

    if ((*bus == -1) && ACPI_SUCCESS(AcpiResourceToAddress64(resource, &addr)) &&
        (addr.ResourceType == ACPI_BUS_NUMBER_RANGE) &&
        (addr.Address.Minimum <= addr.Address.Maximum) && (addr.Address.Minimum <= 255))
    {
        D(bug("[PCIPC:Driver] %s: Bus Range = %u->%u\n", __func__,
            (ULONG)addr.Address.Minimum, (ULONG)addr.Address.Maximum);)
        *bus = (LONG)addr.Address.Minimum;
    }

    return AE_OK;
}

/*
 * Where the buses behind a host bridge are: the segment is _SEG, or 0
 * without it. The first bus is the start of the bus number range in _CRS,
 * otherwise _BBN. A bridge that says neither is the only one of its
 * segment, and its buses start at 0. Returns whether the bus was given.
 */
static BOOL ACPIHostBridgeLocation(ACPI_HANDLE handle, UWORD *segment, UBYTE *bus)
{
    ULONG value;
    LONG busNo = -1;

    *segment = ACPIEvalInteger(handle, METHOD_NAME__SEG, &value) ? (UWORD)value : 0;

    AcpiWalkResources(handle, METHOD_NAME__CRS, ACPIHostBridgeBusNoCallback, &busNo);
    if ((busNo == -1) && ACPIEvalInteger(handle, METHOD_NAME__BBN, &value) && (value <= 255))
        busNo = (LONG)value;

    *bus = (busNo == -1) ? 0 : (UBYTE)busNo;

    D(bug("[PCIPC:Driver] %s: segment %04x, first bus %02x%s\n", __func__,
        *segment, *bus, (busNo == -1) ? " (assumed)" : "");)

    return (busNo != -1);
}

/*
 * The driver and device objects tell where in the ACPI namespace they are
 * described (see PCIPC_DeclareFirmwareNodes()). Collect the host bridges
 * and the nodes with a PCI address below them.
 */
static void ACPIRecordNode(struct pcipc_staticdata *psd, ACPI_HANDLE handle, UWORD segment, UBYTE bus, UBYTE dev, UBYTE sub)
{
    struct PCIPCACPINode *an = AllocVec(sizeof(struct PCIPCACPINode), MEMF_ANY);

    if (an)
    {
        an->handle = handle;
        an->segment = segment;
        an->bus = bus;
        an->dev = dev;
        an->sub = sub;
        ADDTAIL(&psd->pcipc_acpiNodes, &an->node);
    }
}

static void ACPIScanBus(struct pcipc_staticdata *psd, ACPI_HANDLE parent, UWORD segment, UBYTE bus)
{
    ACPI_HANDLE child = NULL;

    while (AcpiGetNextObject(ACPI_TYPE_DEVICE, parent, child, &child) == AE_OK)
    {
        ACPI_DEVICE_INFO *info;

        if (ACPI_SUCCESS(AcpiGetObjectInfo(child, &info)))
        {
            if (info->Valid & ACPI_VALID_ADR)
            {
                UBYTE dev = (info->Address >> 16) & 0xff;
                UWORD sub = info->Address & 0xffff;     /* 0xffff: every function */

                ACPIRecordNode(psd, child, segment, bus, dev, (sub == 0xffff) ? 0xff : sub);

                if (sub == 0xffff)
                    sub = 0;
                /* Carry on behind PCI-PCI bridges */
                if (ReadSegConfigWord(psd, segment, bus, dev, sub, PCIBR_SUBCLASS) == 0x0604)
                {
                    UBYTE secbus = ReadSegConfigByte(psd, segment, bus, dev, sub, PCIBR_SECBUS);

                    if (secbus > bus)
                        ACPIScanBus(psd, child, segment, secbus);
                }
            }
            FreeVec(info);
        }
    }
}

/*
 * Collect the host bridges, with the interrupt routing for the buses behind
 * each of them. The list is kept in the order of segment and first bus.
 */
static ACPI_STATUS ACPIHostBridgeCallbackA(ACPI_HANDLE handle, ULONG nesting_level,
    void *context, void **return_value)
{
    struct pcipc_staticdata *psd = (struct pcipc_staticdata *)context;
    struct List *bridges = (struct List *)return_value;
    struct acpiHostBridge *hbNode, *tmp;
    struct Node *pred = NULL;
    BOOL busGiven;

    D(bug("[PCIPC:Driver] %s: Host bridge handle @ 0x%p\n", __func__, handle);)

    /* A host bridge is reported once for every ID it matches */
    ForeachNode(bridges, tmp)
    {
        if (tmp->ahb_Handle == handle)
            return AE_OK;
    }

    hbNode = AllocVec(sizeof(struct acpiHostBridge), MEMF_CLEAR);
    if (!hbNode)
        return AE_OK;

    hbNode->ahb_Handle = handle;
    NEWLIST(&hbNode->ahb_irqRoutingTable);
    busGiven = ACPIHostBridgeLocation(handle, &hbNode->ahb_Segment, &hbNode->ahb_Bus);

    /* Every function is operated by one driver instance: one bridge per first bus */
    ForeachNode(bridges, tmp)
    {
        if ((tmp->ahb_Segment == hbNode->ahb_Segment) && (tmp->ahb_Bus == hbNode->ahb_Bus))
        {
            bug("[PCIPC:Driver] %s: host bridge for %04x:%02x%s is already known, ignoring this one\n",
                __func__, hbNode->ahb_Segment, hbNode->ahb_Bus, busGiven ? "" : " (no bus number given)");
            FreeVec(hbNode);
            return AE_OK;
        }
        if ((tmp->ahb_Segment < hbNode->ahb_Segment) ||
            ((tmp->ahb_Segment == hbNode->ahb_Segment) && (tmp->ahb_Bus < hbNode->ahb_Bus)))
            pred = (struct Node *)&tmp->ahb_Node;
    }

    if (hbNode->ahb_Segment &&
        !PCIPC_ECAMAddress(psd, hbNode->ahb_Segment, hbNode->ahb_Bus, 0, 0))
    {
        bug("[PCIPC:Driver] %s: no ECAM window for %04x:%02x, the buses of this host bridge are not accessible\n",
            __func__, hbNode->ahb_Segment, hbNode->ahb_Bus);
        FreeVec(hbNode);
        return AE_OK;
    }

    ACPIRecordNode(psd, handle, hbNode->ahb_Segment, hbNode->ahb_Bus, PCIPC_ACPINODE_HOST, 0);
    ACPIScanBus(psd, handle, hbNode->ahb_Segment, hbNode->ahb_Bus);

    D(bug("[PCIPC:Driver] %s: Checking routing for bus %04x:%02x\n", __func__,
        hbNode->ahb_Segment, hbNode->ahb_Bus));
    FindIRQRouting(psd, hbNode, handle, hbNode->ahb_Bus);

    Insert(bridges, (struct Node *)&hbNode->ahb_Node, pred);

    return AE_OK;
}

#undef OOPBase
#undef HiddPCIDriverAttrBase
#define HiddPCIDriverAttrBase (_psd->hiddPCIDriverAB)

static int PCIPC_InitClass(LIBBASETYPEPTR LIBBASE)
{
    struct Library *OOPBase = LIBBASE->psd.OOPBase;
    struct pcipc_staticdata *_psd = &LIBBASE->psd;
    struct pHidd_PCI_AddHardwareDriver msg, *pmsg = &msg;
    struct List acpiHBridges;
    ACPI_STATUS status;
    OOP_Object *pci;

    D(bug("[PCIPC:Driver] %s()\n", __func__));

    D(bug("[PCIPC:Driver] %s: ACPI Host Bridge list @ 0x%p\n", __func__, &acpiHBridges);)

    _psd->hiddAB = OOP_ObtainAttrBase(IID_Hidd);
    _psd->hiddPCIDriverAB = OOP_ObtainAttrBase(IID_Hidd_PCIDriver);
    _psd->hidd_PCIDeviceAB = OOP_ObtainAttrBase(IID_Hidd_PCIDevice);

    if (_psd->hiddPCIDriverAB == 0 || _psd->hiddAB == 0 || _psd->hidd_PCIDeviceAB == 0)
    {
        bug("[PCIPC:Driver] %s: ObtainAttrBases failed\n", __func__);
        return FALSE;
    }

    /* Open ACPI and cache the pointer to the MCFG table */
    ACPICABase = OpenLibrary("acpica.library", 0);
    if (ACPICABase)
    {
        status = AcpiGetTable(ACPI_SIG_MCFG, 1, (ACPI_TABLE_HEADER **)&_psd->pcipc_acpiMcfgTbl);
        if (ACPI_FAILURE(status)) {
            bug("[PCIPC:Driver] %s: No ACPI MCFG table\n", __func__);
            /* not a critical failure .. */
        }
    }

    /* Default to using config mechanism 1 */
    _psd->ReadConfigLong  = ReadConfig1Long;
    _psd->WriteConfigWord = WriteConfig1Word;
    _psd->WriteConfigLong = WriteConfig1Long;
    PCIPC_ProbeConfMech(&LIBBASE->psd);

    NEWLIST(&_psd->pcipc_acpiNodes);

    /* Find ACPI PCI Host Bridges and their routing tables */
    if (ACPICABase)
    {
        NEWLIST(&acpiHBridges);
        status = AcpiGetDevices("PNP0A03", ACPIHostBridgeCallbackA, _psd, (void **)&acpiHBridges);
        if (ACPI_FAILURE(status)) {
            D(bug("[PCIPC:Driver] %s: No PNP0A03 host bridge information available\n", __func__);)
            /* not a critical failure .. */
        }

        status = AcpiGetDevices("PNP0A08", ACPIHostBridgeCallbackA, _psd, (void **)&acpiHBridges);
        if (ACPI_FAILURE(status)) {
            D(bug("[PCIPC:Driver] %s: No PNP0A08 host bridge information available\n", __func__);)
            /* not a critical failure .. */
        }
    }

    if ((pci = OOP_NewObject(NULL, CLID_Hidd_PCI, NULL)) != NULL)
    {
        D(bug("[PCIPC:Driver] %s: PCI base class @ 0x%p\n", __func__, pci));
        msg.driverClass = _psd->pcipcDriverClass;
        msg.mID = OOP_GetMethodID(IID_Hidd_PCI, moHidd_PCI_AddHardwareDriver);
        msg.instanceTags = NULL;
        if (!ACPICABase || IsListEmpty(&acpiHBridges))
        {
            D(bug("[PCIPC:Driver] %s: Registering legacy Driver Instance with PCI base class...\n", __func__));
            OOP_DoMethod(pci, (OOP_Msg)pmsg);
        }
        else
        {
            struct acpiHostBridge *hbNode, *tmpNode;
            struct TagItem ptags[] =
            {
                { aHidd_PCIDriver_IRQRoutingTable,      0 },
                { aHidd_PCIDriver_Segment,              0 },
                { aHidd_PCIDriver_FirstBus,             0 },
                { TAG_DONE,                             0 }
            };
            msg.instanceTags = ptags;
            ForeachNodeSafe(&acpiHBridges, hbNode, tmpNode)
            {
                Remove((struct Node *)&hbNode->ahb_Node);
                ptags[0].ti_Data = (IPTR)&hbNode->ahb_irqRoutingTable;
                ptags[1].ti_Data = hbNode->ahb_Segment;
                ptags[2].ti_Data = hbNode->ahb_Bus;
                D(bug("[PCIPC:Driver] %s: Registering ACPI Driver Instance(s) with PCI base class...\n", __func__);)
                OOP_DoMethod(pci, (OOP_Msg)pmsg);
                FreeVec(hbNode);
            }
            D(bug("[PCIPC:Driver] %s: ACPI Instance(s) Registered\n", __func__);)
        }
        OOP_DisposeObject(pci);
        D(bug("[PCIPC:Driver] %s: Driver initialization finished\n", __func__);)
        return TRUE;
    }

    D(bug("[PCIPC:Driver] %s: PCI unavailable!\n", __func__));

    return FALSE;
}

static int PCIPC_ExpungeClass(LIBBASETYPEPTR LIBBASE)
{
    struct Library *OOPBase = LIBBASE->psd.OOPBase;

    D(bug("[PCIPC:Driver] %s()\n", __func__));

    OOP_ReleaseAttrBase(IID_Hidd_PCIDevice);
    OOP_ReleaseAttrBase(IID_Hidd_PCIDriver);
    OOP_ReleaseAttrBase(IID_Hidd);

    if (ACPICABase)
        CloseLibrary(ACPICABase);

    return TRUE;
}

ADD2INITLIB(PCIPC_InitClass, 10)
ADD2EXPUNGELIB(PCIPC_ExpungeClass, 0)

