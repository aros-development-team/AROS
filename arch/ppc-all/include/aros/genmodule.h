#ifndef AROS_PPC_GENMODULE_H
#define AROS_PPC_GENMODULE_H
/*
    Copyright (C) 2012-2026, The AROS Development Team. All rights reserved.

    NOTE: This file must compile *without* any other header !

    Desc: genmodule.h include file for powerpc arch
    Lang: english
*/

#include <exec/execbase.h>

/* Macros for generating library stub functions and aliases for stack libcalls. */

/* Macro: AROS_LIBFUNCSTUB(functionname, libbasename, lvo)
   This macro will generate code for a stub function for
   the function 'functionname' of library with libbase
   'libbasename' and 'lvo' number of the function in the
   vector table. lvo has to be a constant value (not a variable)

   Internals: a dummy function is used that will generate some
   unused junk code but otherwise we can't pass input arguments
   to the asm statement
*/
#define __AROS_GM_LIBFUNCSTUB(fname, libbasename, lvo) \
    void __ ## fname ## _ ## libbasename ## _wrapper(void) \
    { \
    asm volatile( \
        ".weak " #fname "\n" \
        "\t" #fname ":\n" \
        "\tlis   %%r12," #libbasename "@ha\n"       /* load libbase     */\
        "\tlwz   %%r12," #libbasename "@l(%%r12)\n" \
        "\tlwz   %%r11,%c0(%%r12)\n"                /* get lvo into r11 */\
        "\tmtctr %%r11\n" /* and jump via */   \
        "\tbctr\n"        /* counter register*/\
        : : "i" ((-lvo*LIB_VECTSIZE)) \
        ); \
    }
#define AROS_GM_LIBFUNCSTUB(fname, libbasename, lvo) \
    __AROS_GM_LIBFUNCSTUB(fname, libbasename, lvo)

/* Macro: AROS_GM_RELLIBFUNCSTUB(functionname, libbasename, lvo)
   Same as AROS_GM_LIBFUNCSTUB but finds libbase at an offset in
   the current libbase, see also compiler/startup/relbases.c
*/
#define __AROS_GM_RELLIBFUNCSTUB(fname, libbasename, lvo) \
    void __ ## fname ## _ ## libbasename ## _relwrapper(void) \
    { \
    asm volatile( \
        ".weak " #fname "\n"\
        "\t" #fname ":\n"   \
        "\tstwu  %%r1,-48(%%r1)\n" /* new stack frame       */\
        "\tmflr  %%r12\n"          /* save link register in */\
        "\tstw   %%r12,52(%%r1)\n" /* callers stack frame   */\
        "\tstw   %%r3,8(%%r1)\n"   /* and arg 1-8 in regs   */\
        "\tstw   %%r4,12(%%r1)\n"  /* r3 - r10 to our frame */\
        "\tstw   %%r5,16(%%r1)\n"  \
        "\tstw   %%r6,20(%%r1)\n"  \
        "\tstw   %%r7,24(%%r1)\n"  \
        "\tstw   %%r8,28(%%r1)\n"  \
        "\tstw   %%r9,32(%%r1)\n"  \
        "\tstw   %%r10,36(%%r1)\n" \
        "\tbl    __aros_getoffsettable\n" /* call gets current libbase into r3 */\
        "\tlis   %%r12,__aros_rellib_offset_" #libbasename "@ha\n"       /* get libbase offset in current */\
        "\tlwz   %%r12,__aros_rellib_offset_" #libbasename "@l(%%r12)\n" /* libbase into r12              */\
        "\tlwzx  %%r12,%%r12,%%r3\n"    /* get libbase and  */\
        "\taddis %%r11,%%r12,%c0@ha\n"  /* get lvo from     */\
        "\tlwz   %%r11,%c0@l(%%r11)\n"  /* libbase into r11 */\
        "\tlwz   %%r3,52(%%r1)\n" /* restore link register  */\
        "\tmtlr  %%r3\n"          /* via r3                 */\
        "\tlwz   %%r3,8(%%r1)\n"  /* restore arg 1-8        */\
        "\tlwz   %%r4,12(%%r1)\n" /* from our stack frame   */\
        "\tlwz   %%r5,16(%%r1)\n" \
        "\tlwz   %%r6,20(%%r1)\n" \
        "\tlwz   %%r7,24(%%r1)\n" \
        "\tlwz   %%r8,28(%%r1)\n" \
        "\tlwz   %%r9,32(%%r1)\n" \
        "\tlwz   %%r10,36(%%r1)\n"\
        "\taddi  %%r1,%%r1,48\n" /* destroy stack frame   */\
        "\tmtctr %%r11\n"        /* r12 = base, r11 = lvo */\
        "\tbctr\n"\
        : : "i" (-(lvo*LIB_VECTSIZE))\
        ); \
    }
#define AROS_GM_RELLIBFUNCSTUB(fname, libbasename, lvo) \
    __AROS_GM_RELLIBFUNCSTUB(fname, libbasename, lvo)

/* Macro: AROS_GM_LIBFUNCALIAS(functionname, alias)
   This macro will generate an alias 'alias' for function
   'functionname'
*/
#define __AROS_GM_LIBFUNCALIAS(fname, alias) \
    asm(".weak " #alias "\n" \
        "\t.set " #alias "," #fname \
    );
#define AROS_GM_LIBFUNCALIAS(fname, alias) \
    __AROS_GM_LIBFUNCALIAS(fname, alias)

/******************* Library Side Thunks ******************/

/* This macro relies upon the fact that the
 * caller to a stack function will have passed in
 * the base in %r12, since the caller
 * will have used the AROS_GM_LIBFUNCSTUB() macro.
 */
#define __GM_STRINGIZE(x) #x
#define __AROS_GM_STACKCALL(fname, libbasename, libfuncname) \
    void libfuncname(void); \
    void __ ## fname ## _stackcall(void) \
    { \
    asm volatile( \
        "\t" __GM_STRINGIZE(libfuncname) " :\n" \
        "\tstwu %%r1,-48(%%r1)\n" /* new stack frame       */\
        "\tmflr %%r11\n"          /* save link register in */\
        "\tstw  %%r11,52(%%r1)\n" /* callers stack frame   */\
        "\tstw  %%r3,8(%%r1)\n"   /* and arg 1-8 in regs   */\
        "\tstw  %%r4,12(%%r1)\n"  /* r3 - r10 to our frame */\
        "\tstw  %%r5,16(%%r1)\n"  \
        "\tstw  %%r6,20(%%r1)\n"  \
        "\tstw  %%r7,24(%%r1)\n"  \
        "\tstw  %%r8,28(%%r1)\n"  \
        "\tstw  %%r9,32(%%r1)\n"  \
        "\tstw  %%r10,36(%%r1)\n" \
        "\tstw  %%r12,40(%%r1)\n" \
        "\tmr   %%r3,%%r12\n"     /* base to arg1 for      */\
        "\tbl   __aros_setoffsettable\n" /* function call  */\
        "\tlwz  %%r3,52(%%r1)\n" /* restore link register  */\
        "\tmtlr %%r3\n"          /* via r3                 */\
        "\tlwz  %%r3,8(%%r1)\n"  /* restore arg 1-8        */\
        "\tlwz  %%r4,12(%%r1)\n" /* from our stack frame   */\
        "\tlwz  %%r5,16(%%r1)\n" \
        "\tlwz  %%r6,20(%%r1)\n" \
        "\tlwz  %%r7,24(%%r1)\n" \
        "\tlwz  %%r8,28(%%r1)\n" \
        "\tlwz  %%r9,32(%%r1)\n" \
        "\tlwz  %%r10,36(%%r1)\n"\
        "\tlwz  %%r12,40(%%r1)\n"\
        "\taddi %%r1,%%r1,48\n"  /* destroy stack frame */\
        "\tb " #fname "\n"       /* and jump */\
            :: \
        ); \
    }

#define AROS_GM_STACKCALL(fname, libbasename, lvo) \
     __AROS_GM_STACKCALL(fname, libbasename, AROS_SLIB_ENTRY(fname, libbasename, lvo))

/* Macro: AROS_GM_STACKALIAS(functionname, libbasename, lvo)
   This macro will generate an alias 'alias' for function
   'functionname'
*/
#define __AROS_GM_STACKALIAS(fname, alias) \
    void alias(void); \
    asm(".weak " __GM_STRINGIZE(alias) "\n" \
        "\t.set " __GM_STRINGIZE(alias) "," #fname \
    );
#define AROS_GM_STACKALIAS(fname, libbasename, lvo) \
    __AROS_GM_STACKALIAS(fname, AROS_SLIB_ENTRY(fname, libbasename, lvo))

#endif /* AROS_PPC_GENMODULE_H */
