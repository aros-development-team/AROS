/*
    Copyright (C) 2004-2026, The AROS Development Team. All rights reserved.

    Desc: Base PCI driver class

    I am not sure, whether this piece of code is already aware of endianess.
    Has to be checked soon ;)
*/

#include <aros/debug.h>
#include <exec/types.h>
#include <hidd/hidd.h>
#include <hidd/pci.h>
#include <oop/oop.h>
#include <utility/tagitem.h>
#include <proto/exec.h>
#include <proto/kernel.h>
#include <proto/utility.h>
#include <proto/oop.h>
#include <aros/symbolsets.h>

#include "pci.h"

OOP_Object *PCIDrv__Root__New(OOP_Class *cl, OOP_Object *o, struct pRoot_New *msg)
{
    struct pci_staticdata *psd = &BASE(cl->UserData)->psd;
    struct DrvInstData *instance;
    char path[] = "pci/ssss:bb";
    struct TagItem tags[] =
    {
        { aHidd_DevicePath  , (IPTR)path            },
        { TAG_MORE          , (IPTR)msg->attrList   }
    };
    struct pRoot_New new_msg =
    {
        .mID      = msg->mID,
        .attrList = tags
    };
    struct TagItem *segtag = FindTagItem(aHidd_PCIDriver_Segment, msg->attrList);
    ULONG segment, firstBus;
    int i;

    /*
     * Bus numbers only mean something inside a PCI segment. A driver which
     * shares its segment with others says which one it is in, and where in
     * it its own buses start. A driver which names no segment has a bus
     * numbering of its own, and is given a segment that is not in use.
     * The segment is the first part of the device path of everything found
     * on the buses, and with the first bus it is the identity of the
     * driver object.
     */
    firstBus = GetTagData(aHidd_PCIDriver_FirstBus, 0, msg->attrList) & 0xff;

    Forbid();
    if (segtag)
    {
        segment = segtag->ti_Data & 0xffff;
        if (segment >= psd->segments)
            psd->segments = segment + 1;
    }
    else
        segment = psd->segments++;
    Permit();

    for (i = 0; i < 4; i++)
        path[4 + i] = "0123456789abcdef"[(segment >> ((3 - i) * 4)) & 0xf];
    for (i = 0; i < 2; i++)
        path[9 + i] = "0123456789abcdef"[(firstBus >> ((1 - i) * 4)) & 0xf];

    /* A driver which knows better can name itself */
    if (FindTagItem(aHidd_DevicePath, msg->attrList))
        tags[0].ti_Tag = TAG_IGNORE;

    o = (OOP_Object *)OOP_DoSuperMethod(cl, o, &new_msg.mID);
    if (o)
    {
        instance = (struct DrvInstData *)OOP_INST_DATA(cl, o);

        instance->DirectBus = GetTagData(aHidd_PCIDriver_DirectBus, TRUE, msg->attrList);
        instance->IOBase = GetTagData(aHidd_PCIDriver_IOBase, 0, msg->attrList);
        instance->segment = segment;
        instance->firstBus = firstBus;
    }

    return o;
}

/*
    ULONG PCIDriver::ReadConfigLong(bus, dev, sub, reg)

    This method is not implemented here (aka it should be the abstract class),
    and should be well defined in all PCI drivers.
*/
ULONG PCIDrv__Hidd_PCIDriver__ReadConfigLong(OOP_Class *cl, OOP_Object *o,
    struct pHidd_PCIDriver_ReadConfigLong *msg)
{
    /* Wheeeee! Someone has forgotten to reimplement ReadConfigLong! */
    bug("[PCIDriver] Alert! PCIDriver::ReadConfigLong() unimplemented!\n");
    return 0xffffffff;
}

/*
    PCIDriver::WriteConfigLong(bus, dev, sub, reg, val)

    This method is not implemented here (aka it should be the abstract class),
    and should be well defined in all PCI drivers.
*/
void PCIDrv__Hidd_PCIDriver__WriteConfigLong(OOP_Class *cl, OOP_Object *o,
    struct pHidd_PCIDriver_WriteConfigLong *msg)
{
    /* Wheeeee! Someone has forgotten to reimplement WriteConfigLong! */
    bug("[PCIDriver] Alert! PCIDriver::WriteConfigLong() unimplemented!\n");
}

/*
    Please note, that the following methods

    UWORD PCIDriver::ReadConfigWord()
    UBYTE PCIDriver::ReadConfigByte()
    VOID  PCIDriver::WriteConfigWord()
    VOID  PCIDriver::WriteConfigByte()

    *MAY* be implemented in driver class, but *DON'T HAVE TO BE*. I wrote small
    wrappers here using ReadConfigLong and WriteConfigLong in order to simplify
    development of PCI drivers and reduce their size.
*/

UBYTE PCIDrv__Hidd_PCIDriver__ReadConfigByte(OOP_Class *cl, OOP_Object *o,
    struct pHidd_PCIDriver_ReadConfigByte *msg)
{
    /*
     * First, read whole ConfigWord from PCI config space, using defined
     * method
     */
    ULONG temp = HIDD_PCIDriver_ReadConfigLong(o, msg->device, msg->bus, msg->dev, msg->sub, msg->reg & ~3);

    // Then, return only this part of the Long which is requested
    return (temp >> ((msg->reg & 3) * 8)) & 0xff;
}

UWORD PCIDrv__Hidd_PCIDriver__ReadConfigWord(OOP_Class *cl, OOP_Object *o,
    struct pHidd_PCIDriver_ReadConfigWord *msg)
{
    ULONG temp = HIDD_PCIDriver_ReadConfigLong(o, msg->device, msg->bus, msg->dev, msg->sub, msg->reg & ~3);

    return (temp >> ((msg->reg & 2) * 8)) & 0xffff;
}

void PCIDrv__Hidd_PCIDriver__WriteConfigByte(OOP_Class *cl, OOP_Object *o,
    struct pHidd_PCIDriver_WriteConfigByte *msg)
{
    ULONG temp;
    const int shift = (msg->reg & 3) * 8;

    // Read whole Long from PCI config space.
    temp = HIDD_PCIDriver_ReadConfigLong(o, msg->device, msg->bus, msg->dev, msg->sub, msg->reg & ~3);

    // Modify proper part of it according to request.
    temp = (temp & ~(0xff << shift)) | ((ULONG)msg->val << shift);

    // And put whole Long again into PCI config space.
    HIDD_PCIDriver_WriteConfigLong(o, msg->device, msg->bus, msg->dev, msg->sub, msg->reg & ~3, temp);
}

void PCIDrv__Hidd_PCIDriver__WriteConfigWord(OOP_Class *cl, OOP_Object *o,
    struct pHidd_PCIDriver_WriteConfigWord *msg)
{
    ULONG temp;
    const int shift = (msg->reg & 2) * 8;

    // Read whole Long from PCI config space.
    temp = HIDD_PCIDriver_ReadConfigLong(o, msg->device, msg->bus, msg->dev, msg->sub, msg->reg & ~3);

    // Modify proper part of it according to request.
    temp = (temp & ~(0xffff << shift)) | ((ULONG)msg->val << shift);

    // And put whole Long again into PCI config space.
    HIDD_PCIDriver_WriteConfigLong(o, msg->device, msg->bus, msg->dev, msg->sub, msg->reg & ~3, temp);
}

/*
    PCIDriver::CPUtoPCI() converts the address as seen by CPU into the
    address seen by the PCI bus. Do not reimplement this function, if
    CPU and PCI address spaces are equal on the machine you're writing a
    driver for
*/
APTR PCIDrv__Hidd_PCIDriver__CPUtoPCI(OOP_Class *cl, OOP_Object *o,
    struct pHidd_PCIDriver_CPUtoPCI *msg)
{
    struct DrvInstData *instance = (struct DrvInstData *)OOP_INST_DATA(cl, o);

    if (instance->DirectBus)
        return (APTR)msg->address;
    else
        return (APTR)-1;
}

/*
    PCIDriver::PCItoCPU() is opposite to above.
*/
APTR PCIDrv__Hidd_PCIDriver__PCItoCPU(OOP_Class *cl, OOP_Object *o,
    struct pHidd_PCIDriver_PCItoCPU *msg)
{
    struct DrvInstData *instance = (struct DrvInstData *)OOP_INST_DATA(cl, o);

    if (instance->DirectBus)
        return (APTR)msg->address;
    else
        return (APTR)-1;
}

/*
    PCIDriver::MapPCI(Address, Length) maps the Length bytes of PCI address
    space at Address to the CPU address space.
*/
APTR PCIDrv__Hidd_PCIDriver__MapPCI(OOP_Class *cl, OOP_Object *o,
    struct pHidd_PCIDriver_MapPCI *msg)
{
    /*
     * Generic driver in case of DirectAccess PCI bus.
     * Our memory space is already mapped, but we may still need
     * to perform physical to virtual translation (in case our
     * system uses virtual addressing).
     */
    struct DrvInstData *instance = (struct DrvInstData *)OOP_INST_DATA(cl, o);

    if (instance->DirectBus)
        return HIDD_PCIDriver_PCItoCPU(o, msg->PCIAddress);
    else
        return (APTR)-1;
}

/*
    PCIDriver::UnmapPCI(Address, Length) unmaps the mapped PCI area previously
    allocated with MapPCI method.
*/
VOID PCIDrv__Hidd_PCIDriver__UnmapPCI(OOP_Class *cl, OOP_Object *o,
    struct pHidd_PCIDriver_UnmapPCI *msg)
{
    /* Generic driver has nothing to do here */
}

/*
    PCIDriver::AllocPCIMem(Size) allocates memory region available for
    PCI BusMaster devices.
*/
APTR PCIDrv__Hidd_PCIDriver__AllocPCIMem(OOP_Class *cl, OOP_Object *o,
    struct pHidd_PCIDriver_AllocPCIMem *msg)
{
    APTR memory = AllocVec(msg->Size + 4096 + AROS_ALIGN(sizeof(APTR)), MEMF_31BIT|MEMF_CLEAR);
    IPTR diff;

    /*
     * Without this the arithmetic below turns a failed allocation into
     * a store through a small constant address. MEMF_31BIT cannot be
     * satisfied at all on a machine whose RAM starts at or above 2GB,
     * so drivers there fail here rather than in AllocVec().
     */
    if (!memory)
        return NULL;

    diff = (IPTR)memory - (AROS_ROUNDUP2((IPTR)memory + sizeof(APTR), 4096));
    *((APTR*)((IPTR)memory - diff - sizeof(APTR))) = memory;

    return (APTR)((IPTR)memory - diff);
}

/*
    PCIDriver::FreePCIMemory(Address) frees previously allocated memory for PCI
    devices
*/
VOID PCIDrv__Hidd_PCIDriver__FreePCIMem(OOP_Class *cl, OOP_Object *o,
    struct pHidd_PCIDriver_FreePCIMem *msg)
{
    APTR memory = *(APTR*)((IPTR)msg->Address - sizeof(APTR));
    FreeVec(memory);
}

static void krnIRQwrapper(void *data1, void *data2)
{
    struct Interrupt *irq = (struct Interrupt *)data1;

    AROS_INTC1(irq->is_Code, irq->is_Data);
}

/*****************************************************************************************

    NAME
        moHidd_PCIDriver_AddInterrupt

    SYNOPSIS
        OOP_Object *OOP_DoMethod(OOP_Object *obj, struct pHidd_PCIDriver_AddInterrupt *Msg);

        OOP_Object *HIDD_PCIDriver_AddInterrupt(OOP_Object *obj, OOP_Object *device,
                                                struct Interrupt *interrupt);

    LOCATION
        CLID_Hidd_PCIDriver

    FUNCTION
        Add interrupt handler for the specified device.

        If the device has obtained message vectors, the handler is
        installed for its first vector, otherwise for its interrupt pin.

        This method is present in order to provide abstraction for
        different PCI implementations. Default implementation of
        this method assumes 1:1 mapping between system interrupts
        and PCI interrupts. However, on some machines this is not
        true (an example is Amiga(tm) bridgeboards). In this case
        you will have to provide alternate implementation of this
        method.

    INPUTS
        obj       - Pointer to your driver object.
        device    - A pointer to the device object.
        interrupt - Interrupt structure to add.

    RESULT
        TRUE it succesful or FALSE on failure.

    NOTES

    EXAMPLE

    BUGS

    SEE ALSO
        moHidd_PCIDriver_RemoveInterrupt

    INTERNALS

*****************************************************************************************/

BOOL PCIDrv__Hidd_PCIDriver__AddInterrupt(OOP_Class *cl, OOP_Object *o,
     struct pHidd_PCIDriver_AddInterrupt *msg)
{
    struct TagItem vecAttribs[] =
    {
        { tHidd_PCIVector_Int, (IPTR)-1 },
        { TAG_DONE,            0        }
    };
    IPTR irq;

    HIDD_PCIDevice_GetVectorAttribs(msg->device, 0, vecAttribs);
    if (vecAttribs[0].ti_Data != (IPTR)-1)
        irq = vecAttribs[0].ti_Data;
    else
        OOP_GetAttr(msg->device, aHidd_PCIDevice_INTLine, &irq);
    msg->interrupt->is_Node.ln_Succ =
        KrnAddIRQHandler(irq, krnIRQwrapper, msg->interrupt, NULL);
    return msg->interrupt->is_Node.ln_Succ ? TRUE : FALSE;
}

/*****************************************************************************************

    NAME
        moHidd_PCIDriver_RemoveInterrupt

    SYNOPSIS
        OOP_Object *OOP_DoMethod(OOP_Object *obj, struct pHidd_PCIDriver_RemoveInterrupt *Msg);

        OOP_Object *HIDD_PCIDriver_RemoveInterrupt(OOP_Object *obj, OOP_Object *device,
                                                   struct Interrupt *interrupt);

    LOCATION
        CLID_Hidd_PCIDriver

    FUNCTION
        Remove interrupt handler from the specified device.

        This method is present in order to provide abstraction for
        different PCI implementations. Default implementation of
        this method assumes 1:1 mapping between system interrupts
        and PCI interrupts. However, on some machines this is not
        true (an example is Amiga(tm) bridgeboards). In this case
        you will have to provide alternate implementation of this
        method.

    INPUTS
        obj       - Pointer to your driver object.
        device    - A pointer to the device object.
        interrupt - Interrupt structure to remove.

    RESULT
        None.

    NOTES

    EXAMPLE

    BUGS

    SEE ALSO
        moHidd_PCIDriver_AddInterrupt

    INTERNALS

*****************************************************************************************/

VOID PCIDrv__Hidd_PCIDriver__RemoveInterrupt(OOP_Class *cl, OOP_Object *o,
     struct pHidd_PCIDriver_RemoveInterrupt *msg)
{
    KrnRemIRQHandler(msg->interrupt->is_Node.ln_Succ);
}

/*****************************************************************************************

    NAME
        moHidd_PCIDriver_ResizeBAR

    SYNOPSIS
        BOOL OOP_DoMethod(OOP_Object *obj, struct pHidd_PCIDriver_ResizeBAR *Msg);

        BOOL HIDD_PCIDriver_ResizeBAR(OOP_Object *obj, OOP_Object *device,
                                      UBYTE bar, IPTR size);

    LOCATION
        CLID_Hidd_PCIDriver

    FUNCTION
        Give a base address register of a device with the Resizable BAR
        capability a new size, at an address the host bridge forwards.

        Changing the size moves the region, and only the driver of the
        host bridge knows its address windows, so this is the driver's
        job: switch the device's memory decoding off, write the new size
        to its Resizable BAR control register, assign a naturally aligned
        address that overlaps nothing else, widen the windows of the
        bridges above it, make the region reachable by the CPU, and switch
        decoding back on.

        It is called by moHidd_PCIDevice_ResizeBAR, which has already
        checked that the device supports the size. Drivers do not call it
        directly.

    INPUTS
        obj    - Pointer to the driver object.
        device - The device object.
        bar    - Index of the base address register (0-5).
        size   - The new size in bytes, a size the device supports.

    RESULT
        TRUE if the register now has the new size and is reachable at
        its new address. FALSE if it was left exactly as it was.

    NOTES
        The default implementation knows no address windows and always
        returns FALSE.

    EXAMPLE

    BUGS

    SEE ALSO
        moHidd_PCIDevice_ResizeBAR

    INTERNALS

*****************************************************************************************/

BOOL PCIDrv__Hidd_PCIDriver__ResizeBAR(OOP_Class *cl, OOP_Object *o,
     struct pHidd_PCIDriver_ResizeBAR *msg)
{
    return FALSE;
}

VOID PCIDrv__Root__Get(OOP_Class *cl, OOP_Object *o,
    struct pRoot_Get *msg)
{
    ULONG idx;
    struct DrvInstData *instance = (struct DrvInstData *)OOP_INST_DATA(cl, o);

    if (IS_PCIDRV_ATTR(msg->attrID, idx))
    {
        switch(idx)
        {
            case aoHidd_PCIDriver_DeviceClass:
                /* report the default class if drivers do not provide their own .. */
                D(bug("[PCI:Driver] %s: Using default device class @ 0x%p\n", __func__, PSD(cl)->pciDeviceClass);)
                *msg->storage = (IPTR)PSD(cl)->pciDeviceClass;
                break;

            case aoHidd_PCIDriver_DirectBus:
                *msg->storage = (IPTR)instance->DirectBus;
                break;

            case aoHidd_PCIDriver_IOBase:
                *msg->storage = (IPTR)instance->IOBase;
                break;

            case aoHidd_PCIDriver_IRQRoutingTable:
                *msg->storage = (IPTR)0;
                break;

            case aoHidd_PCIDriver_Segment:
                *msg->storage = (IPTR)instance->segment;
                break;

            case aoHidd_PCIDriver_FirstBus:
                *msg->storage = (IPTR)instance->firstBus;
                break;

            default:
                OOP_DoSuperMethod(cl, o, (OOP_Msg) msg);
                break;
        }
    }
    else
    {
        OOP_DoSuperMethod(cl, o, (OOP_Msg) msg);
    }
}
