/*
    Copyright 2026-2027, The AROS Development Team. All rights reserved.
*/

#ifndef _LIBDRM_MACROS_H_
#define _LIBDRM_MACROS_H_

#define drm_private
#define drm_public
#ifndef drm_mmap
#define drm_mmap(addr, length, prot, flags, fd, offset)  ((void *)-1)
#endif
#ifndef drm_munmap
#define drm_munmap(addr, length)                         (0)
#endif
#ifndef MAP_FAILED
#define MAP_FAILED                                       ((void *)-1)
#endif
#ifndef PROT_READ
#define PROT_READ   1
#endif
#ifndef PROT_WRITE
#define PROT_WRITE  2
#endif
#ifndef MAP_SHARED
#define MAP_SHARED  1
#endif


static inline int getpagesize(void)
{
    return 4096;
}

#endif
