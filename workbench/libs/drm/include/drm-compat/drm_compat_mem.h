/*
    Copyright 2009-2027, The AROS Development Team. All rights reserved.
*/

#ifndef _DRM_COMPAT_MEM_
#define _DRM_COMPAT_MEM_

#include <linux/slab.h>
#include <linux/mm.h>

/* the pool every allocation in the driver comes from */
APTR drm_aros_alloc(ULONG size);
VOID drm_aros_free(APTR memory);
IPTR drm_aros_alloc_size(CONST_APTR memory);

#endif /* _DRM_COMPAT_MEM_ */
