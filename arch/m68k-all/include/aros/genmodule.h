#ifndef AROS_M68K_GENMODULE_H
#define AROS_M68K_GENMODULE_H

/*
    Copyright © 1995-2017, The AROS Development Team. All rights reserved.
    $Id$

    Desc:CPU-specific genmodule definitions for Motorola m68k processors
    Lang: english
*/

#include <exec/execbase.h>

/* Macros for generating library stub functions and aliases for stack libcalls. */

/******************* Linklib Side Thunks ******************/

/* Macro: AROS_LIBFUNCSTUB(functionname, libbasename, lvo)
   This macro will generate code for a stub function for
   the function 'functionname' of lirary with libbase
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
            #fname ":\n" \
            "\tmove.l   " #libbasename ",%%a0\n" \
            "\tjmp %%a0@(%c0)\n" \
            : : "i" ((-lvo*LIB_VECTSIZE)) \
        ); \
    }
#define AROS_GM_LIBFUNCSTUB(fname, libbasename, lvo) \
    __AROS_GM_LIBFUNCSTUB(fname, libbasename, lvo)

/* Macro: AROS_GM_RELLIBFUNCSTUB(functionname, libbasename, lvo)
   Same as AROS_GM_LIBFUNCSTUB but finds libbase at an offset in
   the current libbase

   For the m68k C ABI, all operands are on the stack, so
   'scratch' registers d0-d1/a0-a1 are free for use by this
   stub.
*/
#define __AROS_GM_RELLIBFUNCSTUB(fname, libbasename, lvo) \
    void __ ## fname ## _ ## libbasename ## _relwrapper(IPTR args) \
    { \
        asm volatile( \
            ".weak " #fname "\n" \
            #fname " :\n" \
            "\tjsr __aros_getoffsettable\n" \
            "\tmove.l __aros_rellib_offset_" #libbasename ", %%a0\n" \
            "\tmove.l %%a0@(%%d0), %%a0\n" \
            "\tjmp %%a0@(%c0)\n" \
            : : "i" ((-lvo*LIB_VECTSIZE)) \
            : \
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
 * the base in %a0, instead of %a6, since the caller
 * will have used the AROS_LIBFUNCSTUB() macro.
 */
#define __GM_STRINGIZE(x) #x
#define __AROS_GM_STACKCALL(fname, libbasename, libfuncname) \
    void libfuncname(void); \
    void __ ## fname ## _stackcall(void) \
    { \
        asm volatile( \
            "\t" __GM_STRINGIZE(libfuncname) " :\n" \
            "\tmove.l %a0,%sp@-\n" \
            "\tjsr __aros_setoffsettable\n" \
            "\taddq.l #4,%sp\n"     \
            "\tjmp  " #fname "\n"  \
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



/******************* Struct-returning stack calls ******************/

/* GCC m68k passes the hidden result pointer of a function that returns a
   struct through memory in %a0. The stubs above load the library base into
   %a0 and so overwrite it: cexp() wrote its 16-byte result over the start
   of the stdc base (GCC turns sin(x) and cos(x) of one x into cexp()).

   For those functions only, genmodule emits the _SRET variants below: the
   base travels in %a1 and the RELLIB stub and the library-side thunk keep
   %a0 across their C calls. Every other function keeps the %a0 convention,
   so programs linked with older stubs keep working.

   _SRET8 marks a function that returns an 8-byte struct (div_t, ldiv_t).
   The m68k-amigaos GCC returns every struct through memory (pointer in
   %a0); the AROS GCC returns structs of up to 8 bytes in %d0/%d1. */

#define __AROS_GM_LIBFUNCSTUB_SRET(fname, libbasename, lvo) \
    void __ ## fname ## _ ## libbasename ## _wrapper(void) \
    { \
        asm volatile( \
            ".weak " #fname "\n" \
            #fname ":\n" \
            "\tmove.l   " #libbasename ",%%a1\n" \
            "\tjmp %%a1@(%c0)\n" \
            : : "i" ((-lvo*LIB_VECTSIZE)) \
        ); \
    }
#define AROS_GM_LIBFUNCSTUB_SRET(fname, libbasename, lvo) \
    __AROS_GM_LIBFUNCSTUB_SRET(fname, libbasename, lvo)

#define __AROS_GM_RELLIBFUNCSTUB_SRET(fname, libbasename, lvo) \
    void __ ## fname ## _ ## libbasename ## _relwrapper(IPTR args) \
    { \
        asm volatile( \
            ".weak " #fname "\n" \
            #fname " :\n" \
            "\tmove.l %%a0,%%sp@-\n" \
            "\tjsr __aros_getoffsettable\n" \
            "\tmove.l __aros_rellib_offset_" #libbasename ", %%a1\n" \
            "\tmove.l %%a1@(%%d0), %%a1\n" \
            "\tmove.l %%sp@+,%%a0\n" \
            "\tjmp %%a1@(%c0)\n" \
            : : "i" ((-lvo*LIB_VECTSIZE)) \
            : \
        ); \
    }
#define AROS_GM_RELLIBFUNCSTUB_SRET(fname, libbasename, lvo) \
    __AROS_GM_RELLIBFUNCSTUB_SRET(fname, libbasename, lvo)

#define __AROS_GM_STACKCALL_SRET(fname, libbasename, libfuncname) \
    void libfuncname(void); \
    void __ ## fname ## _stackcall(void) \
    { \
        asm volatile( \
            "\t" __GM_STRINGIZE(libfuncname) " :\n" \
            "\tmove.l %a0,%sp@-\n" \
            "\tmove.l %a1,%sp@-\n" \
            "\tjsr __aros_setoffsettable\n" \
            "\taddq.l #4,%sp\n"     \
            "\tmove.l %sp@+,%a0\n" \
            "\tjmp  " #fname "\n"  \
        ); \
    }
#define AROS_GM_STACKCALL_SRET(fname, libbasename, lvo) \
     __AROS_GM_STACKCALL_SRET(fname, libbasename, AROS_SLIB_ENTRY(fname, libbasename, lvo))

#if defined(__amigaos__)
/* m68k-amigaos GCC: 8-byte structs come back through memory */
#define AROS_GM_LIBFUNCSTUB_SRET8    AROS_GM_LIBFUNCSTUB_SRET
#define AROS_GM_RELLIBFUNCSTUB_SRET8 AROS_GM_RELLIBFUNCSTUB_SRET
#define AROS_GM_STACKCALL_SRET8      AROS_GM_STACKCALL_SRET
#else
/* AROS GCC: 8-byte structs come back in %d0/%d1, %a0 is free */
#define AROS_GM_LIBFUNCSTUB_SRET8    AROS_GM_LIBFUNCSTUB
#define AROS_GM_RELLIBFUNCSTUB_SRET8 AROS_GM_RELLIBFUNCSTUB
#define AROS_GM_STACKCALL_SRET8      AROS_GM_STACKCALL
#endif

#endif /* AROS_M68K_GENMODULE_H */
