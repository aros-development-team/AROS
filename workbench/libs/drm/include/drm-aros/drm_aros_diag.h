/*
    Copyright (C) 2026-2027, The AROS Development Team. All rights reserved.
*/

#ifndef _DRM_AROS_DIAG_
#define _DRM_AROS_DIAG_

/*
    Switches, counters and the log of drm.library's Linux layer. This header
    needs none of the Linux headers, so that the parts of a driver that are
    not Linux code can include it.
*/

/*
 * Switches and counters of the compat layer a driver may read or set:
 *   drm_compat_atomic           sleeps are busy-waits (shutdown with task switching off)
 *   drm_compat_freezedump_secs  period of the task state dump, 0 = off
 */
#ifdef __DRM_LIBRARY__
extern int drm_compat_atomic;
#else
int *__drm_data_drm_compat_atomic(void);
#define drm_compat_atomic (*__drm_data_drm_compat_atomic())
#endif
#ifdef __DRM_LIBRARY__
extern int drm_compat_freezedump_secs;
#else
int *__drm_data_drm_compat_freezedump_secs(void);
#define drm_compat_freezedump_secs (*__drm_data_drm_compat_freezedump_secs())
#endif
/* the DRM debug categories that are logged (drm/drm_print.h) */
#if !defined(__DRM_LIBRARY__) && !defined(__drm_debug)
unsigned long *__drm_data___drm_debug(void);
#define __drm_debug (*__drm_data___drm_debug())
#endif

void drm_compat_log(const char *fmt, ...);
void drm_compat_freezedump_start(void);
unsigned long drm_compat_irq_count(void);
unsigned long drm_compat_usecs(void);

#endif /* _DRM_AROS_DIAG_ */
