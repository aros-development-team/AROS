/*
 * Copyright (C) 2012-2023, The AROS Development Team.  All rights reserved.
 * Author: Jason S. McMullan <jason.mcmullan@gmail.com>
 *
 * Licensed under the AROS PUBLIC LICENSE (APL) Version 1.1
 */

#ifndef AROS_GENMODULE_H
#define AROS_GENMODULE_H

/*
    Include the sub-include file for a particular CPU.
*/
#if defined __aarch64__ 
#   include <aros/aarch64/genmodule.h>
#elif defined __arm__
#   if defined __thumb2__
#	    include <aros/arm/genmodule-thumb2.h>
#   else
#	    include <aros/arm/genmodule.h>
#   endif
#elif defined __i386__
#   include <aros/i386/genmodule.h>
#elif defined __mc68000__
#   include <aros/m68k/genmodule.h>
#elif defined __MORPHOS__
#   include <aros/morphos/genmodule.h>
#elif defined __powerpc__
#   include <aros/ppc/genmodule.h>
#elif defined(__riscv) && (__riscv_xlen == 64)
#   include <aros/riscv64/genmodule.h>
#elif defined __riscv
#   include <aros/riscv/genmodule.h>
#elif defined __x86_64__
#   include <aros/x86_64/genmodule.h>
#else
#   error unsupported CPU type
#endif

/*
    genmodule emits the _SRET variants of the stack-call stubs and thunks for
    functions that return a struct through memory, and _SRET8 for 8-byte
    struct returns (div_t, ldiv_t). A CPU whose hidden result pointer does
    not collide with the register that carries the library base needs no
    variant: the plain macros serve.
*/
#ifndef AROS_GM_LIBFUNCSTUB_SRET
#   define AROS_GM_LIBFUNCSTUB_SRET     AROS_GM_LIBFUNCSTUB
#endif
#ifndef AROS_GM_RELLIBFUNCSTUB_SRET
#   define AROS_GM_RELLIBFUNCSTUB_SRET  AROS_GM_RELLIBFUNCSTUB
#endif
#ifndef AROS_GM_STACKCALL_SRET
#   define AROS_GM_STACKCALL_SRET       AROS_GM_STACKCALL
#endif
#ifndef AROS_GM_LIBFUNCSTUB_SRET8
#   define AROS_GM_LIBFUNCSTUB_SRET8    AROS_GM_LIBFUNCSTUB_SRET
#endif
#ifndef AROS_GM_RELLIBFUNCSTUB_SRET8
#   define AROS_GM_RELLIBFUNCSTUB_SRET8 AROS_GM_RELLIBFUNCSTUB_SRET
#endif
#ifndef AROS_GM_STACKCALL_SRET8
#   define AROS_GM_STACKCALL_SRET8      AROS_GM_STACKCALL_SRET
#endif

#endif /* AROS_GENMODULE_H */
