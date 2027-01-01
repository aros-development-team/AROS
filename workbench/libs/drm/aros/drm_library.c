/*
    Copyright (C) 2026-2027, The AROS Development Team. All rights reserved.
*/

#include <aros/debug.h>
#include <aros/symbolsets.h>
#include <proto/exec.h>
#include <proto/oop.h>

#include <drm-aros/drm_aros_i2c.h>

#include "drm_intern.h"

#include LC_LIBDEFS_FILE

/* the spinlocks (linux/spinlock.h) lock through kernel.resource */
APTR KernelBase;

OOP_AttrBase HiddI2CDRMAttrBase;

void drm_aros_pci_setup(void);
void drm_aros_libdrm_setup(void);

/* initcalls of the Linux code in the library (module_init() in linux/init.h) */
int __aros_module_init_gpu_buddy_module_init(void);

/*
 * The library is one instance of the Linux side for every driver that
 * opens it: one set of work queues and timers, one list of claimed cards.
 * Its processes are started on first use (workqueue_init()), not here.
 */
static int DRM_Init(LIBBASETYPEPTR LIBBASE)
{
    KernelBase = OpenResource("kernel.resource");

    HiddI2CDRMAttrBase = OOP_ObtainAttrBase((STRPTR)IID_Hidd_I2C_DRM);
    if (!HiddI2CDRMAttrBase)
        return FALSE;

    drm_aros_pci_setup();
    drm_aros_libdrm_setup();

    if (__aros_module_init_gpu_buddy_module_init() != 0)
        return FALSE;

    return TRUE;
}

ADD2INITLIB(DRM_Init, 0);
