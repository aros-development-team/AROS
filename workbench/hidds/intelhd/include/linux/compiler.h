/*
    Copyright 2026, The AROS Development Team. All rights reserved.
*/

#ifndef _LINUX_COMPILER_H_
#define _LINUX_COMPILER_H_

#include <aros/system.h>
#include <linux/compiler_types.h>
#include <linux/compiler_attributes.h>

#ifndef likely
#define likely(x)               __builtin_expect(!!(x), 1)
#endif
#ifndef unlikely
#define unlikely(x)             __builtin_expect(!!(x), 0)
#endif
#ifndef barrier
#define barrier()               __asm__ __volatile__("" : : : "memory")
#endif
#ifndef __always_inline
#define __always_inline         inline __attribute__((__always_inline__))
#endif
#ifndef __maybe_unused
#define __maybe_unused          __attribute__((__unused__))
#endif
#ifndef __always_unused
#define __always_unused         __attribute__((__unused__))
#endif
#ifndef __used
#define __used                  __attribute__((__used__))
#endif
#ifndef __unused
#define __unused                __attribute__((__unused__))
#endif
#ifndef __cold
#define __cold                  __attribute__((__cold__))
#endif
#ifndef __weak
#define __weak                  __attribute__((__weak__))
#endif
#ifndef __noreturn
#define __noreturn              __attribute__((__noreturn__))
#endif
#ifndef __packed
#define __packed                __attribute__((__packed__))
#endif

#endif /* _LINUX_COMPILER_H_ */
