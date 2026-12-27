#ifndef HIDD_COMPUTE_H
#define HIDD_COMPUTE_H

/*
    Copyright (C) 2026, The AROS Development Team. All rights reserved.

    Desc: Compute devices: hardware that runs computations for applications
          without being shown on a display.
*/

#include <exec/types.h>
#include <hidd/hidd.h>
#include <oop/oop.h>
#include <utility/tagitem.h>

/*
 * CLID_HW_Compute is the subsystem: a singleton, made with
 * OOP_NewObject(NULL, CLID_HW_Compute, NULL) and never disposed. Its
 * drivers, enumerated with HW_EnumDrivers(), are the compute devices.
 *
 * A compute device is an object of a subclass of CLID_Hidd_Compute. The
 * driver of a device that can compute - a graphics card's driver, or the
 * driver of a device with no display at all - registers one with
 * HW_AddDriver() when its device is set up, so the device is there to be
 * found from then on, whether or not anything is displayed on it.
 *
 * moHidd_Compute_GetObjectClasses tells which classes of object the
 * device makes, by class ID ("hidd.vulkan"). It is answered from what the
 * driver knows of its device, without loading anything, so enumerating
 * the devices and finding those of interest costs nothing.
 *
 * moHidd_Compute_CreateObject makes an object of the device that implements
 * an API, the way moHidd_Display_CreateObject does for a display, and is
 * asked with the same classes: given the hidd.vulkan class it returns the
 * device's Vulkan driver object, or NULL when the device has none. What
 * the device needs for it (a driver module on disk, say) is loaded when it
 * is first asked, not when the device is registered or enumerated. The
 * object serves computing only: it presents to no display.
 */
#define CLID_Hidd_Compute   "hidd.compute"
#define CLID_HW_Compute     "hw.compute"

#include <interface/Hidd_Compute.h>

#endif /* HIDD_COMPUTE_H */
