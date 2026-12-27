/*
    Copyright (C) 2026, The AROS Development Team. All rights reserved.
*/

#ifndef DRM_COMPAT_DRM_PRINT_H
#define DRM_COMPAT_DRM_PRINT_H

#include <uapi/drm/drm.h>
#include <linux/printk.h>

#define DRM_UT_CORE     0x01
#define DRM_UT_DRIVER   0x02
#define DRM_UT_KMS      0x04
#define DRM_UT_ATOMIC   0x10

extern unsigned int drm_debug;

#define DRM_ERROR(fmt, ...) printk(KERN_ERR "[" DRM_NAME "(ERROR):%s] " fmt, __func__, ##__VA_ARGS__)
#define DRM_INFO(fmt, ...) printk(KERN_INFO "[" DRM_NAME "(INFO)] " fmt, ##__VA_ARGS__)
#define DRM_NOTE(fmt, ...) printk(KERN_NOTICE "[" DRM_NAME "(NOTE)] " fmt, ##__VA_ARGS__)
#define DRM_DEBUG_CAT(cat, fmt, ...) do { if (drm_debug & (cat)) printk(KERN_DEBUG "[" DRM_NAME "(DEBUG):%s] " fmt, __func__, ##__VA_ARGS__); } while (0)
#define DRM_DEBUG(fmt, ...)         DRM_DEBUG_CAT(DRM_UT_CORE, fmt, ##__VA_ARGS__)
#define DRM_DEBUG_KMS(fmt, ...)     DRM_DEBUG_CAT(DRM_UT_KMS, fmt, ##__VA_ARGS__)
#define DRM_DEBUG_ATOMIC(fmt, ...)  DRM_DEBUG_CAT(DRM_UT_ATOMIC, fmt, ##__VA_ARGS__)
#define DRM_DEBUG_DP(fmt, ...)      DRM_DEBUG_CAT(DRM_UT_KMS, fmt, ##__VA_ARGS__)

#endif
