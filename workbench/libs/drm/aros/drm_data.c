/*
    Copyright (C) 2026-2027, The AROS Development Team. All rights reserved.
*/

#include <linux/kernel.h>
#include <linux/hex.h>
#include <linux/workqueue.h>
#include <linux/dma-fence.h>
#include <linux/dma-resv.h>
#include <linux/i2c.h>
#include <linux/i2c-algo-bit.h>

#include <drm/drm_print.h>
#include <drm/display/drm_dp_mst_helper.h>
#include <drm/ttm/ttm_device.h>

#include <drm-compat/drm_compat_funcs.h>

/*
 * A library exports functions only. The data of the Linux side that code
 * outside the library names is reached through these: the headers that
 * declare each object map its name to the call (*__drm_data_<name>()).
 */
#define DRM_DATA(type, name) \
    type *__drm_data_##name(void); \
    type *__drm_data_##name(void) { return (type *)&name; }

#define DRM_DATA_ARRAY(type, name) \
    type *__drm_data_##name(void); \
    type *__drm_data_##name(void) { return name; }

DRM_DATA(unsigned long, __drm_debug)
DRM_DATA(int, panic_timeout)
DRM_DATA_ARRAY(const char, hex_asc)
DRM_DATA_ARRAY(const char, hex_asc_upper)

DRM_DATA(struct workqueue_struct *, system_wq)
DRM_DATA(struct workqueue_struct *, system_highpri_wq)
DRM_DATA(struct workqueue_struct *, system_long_wq)
DRM_DATA(struct workqueue_struct *, system_unbound_wq)
DRM_DATA(struct workqueue_struct *, system_freezable_wq)
DRM_DATA(struct workqueue_struct *, system_power_efficient_wq)

DRM_DATA(const struct dma_fence_ops, dma_fence_array_ops)
DRM_DATA(const struct dma_fence_ops, dma_fence_chain_ops)
DRM_DATA(struct ww_class, reservation_ww_class)
DRM_DATA(const struct i2c_algorithm, i2c_bit_algo)
DRM_DATA(const struct drm_private_state_funcs, drm_dp_mst_topology_state_funcs)
DRM_DATA(struct ttm_global, ttm_glob)

DRM_DATA(int, drm_compat_atomic)
DRM_DATA(int, drm_compat_freezedump_secs)
