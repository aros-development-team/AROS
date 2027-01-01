#ifndef AMDD_VULKAN_H
#define AMDD_VULKAN_H
/*
    Copyright 2026, The AROS Development Team. All rights reserved.

    radv.amdd internals.
*/

#include <exec/types.h>
#include <oop/oop.h>
#include <amdd/amdd.h>

struct amdgpu_drm_entry;

/* the driver's services and DRM entry table (from struct amdd_host) */
extern struct amdd_host amdd_host;
extern const struct amdgpu_drm_entry *amdd_drm;

/* amdd_drm.c: list only the card of this bus ID in drmGetDevices2(), NULL for all */
void amdd_drm_select(const char *busid);

#define amdd_log(...) do { if (amdd_host.log) amdd_host.log(__VA_ARGS__); } while (0)

/* radv_display.c: Hidd_Vulkan::DisplayResource */
struct RastPort;
void radv_aros_display_init(void);
BOOL radv_aros_display(APTR image, ULONG srcx, ULONG srcy, struct RastPort *rp,
                       ULONG dstx, ULONG dsty, ULONG width, ULONG height);
void radv_aros_device_gone(void *device);

#endif /* AMDD_VULKAN_H */
