#ifndef AROS_X86_64_GENMODULE_H
#define AROS_X86_64_GENMODULE_H

/*
    Copyright (C) 1995-2026, The AROS Development Team. All rights reserved.
    $Id$

    Desc: genmodule specific definitions for x86_64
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
            #fname " :\n" \
            "\tmovabsq $" #libbasename ", %%r11\n" \
            "\tmovq (%%r11),%%r11\n" \
            "\tjmp  *%c0(%%r11)\n" \
            : : "i" ((-lvo)*LIB_VECTSIZE) \
        ); \
    }
#define AROS_GM_LIBFUNCSTUB(fname, libbasename, lvo) \
    __AROS_GM_LIBFUNCSTUB(fname, libbasename, lvo)

/* Macro: AROS_GM_RELLIBFUNCSTUB(functionname, libbasename, lvo)
   Same as AROS_GM_LIBFUNCSTUB but finds libbase at an offset in
   the current libbase

   Every argument register is kept across the call to
   __aros_getoffsettable(), as in __AROS_GM_STACKCALL below: the integer
   ones, %rax and %xmm0-%xmm7. On a task's first call it sets up the
   task's storage (task.resource), which may change any of them.
   After the seven pushes the stack is 16-byte aligned, as the call needs.
*/
#define __AROS_GM_RELLIBFUNCSTUB(fname, libbasename, lvo) \
    void __ ## fname ## _ ## libbasename ## _relwrapper(void) \
    { \
        asm volatile( \
            ".weak " #fname "\n" \
            "\t" #fname " :\n"   \
            "\tpushq %%rax\n"     \
            "\tpushq %%rdi\n"     \
            "\tpushq %%rsi\n"     \
            "\tpushq %%rdx\n"     \
            "\tpushq %%rcx\n"     \
            "\tpushq %%r8\n"      \
            "\tpushq %%r9\n"      \
            "\tsubq  $128,%%rsp\n" \
            "\tmovdqu %%xmm0,0(%%rsp)\n" \
            "\tmovdqu %%xmm1,16(%%rsp)\n" \
            "\tmovdqu %%xmm2,32(%%rsp)\n" \
            "\tmovdqu %%xmm3,48(%%rsp)\n" \
            "\tmovdqu %%xmm4,64(%%rsp)\n" \
            "\tmovdqu %%xmm5,80(%%rsp)\n" \
            "\tmovdqu %%xmm6,96(%%rsp)\n" \
            "\tmovdqu %%xmm7,112(%%rsp)\n" \
            "\tmovabsq $__aros_getoffsettable,%%r11\n" \
            "\tcall *%%r11\n" \
            "\taddq __aros_rellib_offset_" #libbasename "(%%rip), %%rax\n" \
            "\tmovq (%%rax),%%r11\n" \
            "\tmovdqu 0(%%rsp),%%xmm0\n" \
            "\tmovdqu 16(%%rsp),%%xmm1\n" \
            "\tmovdqu 32(%%rsp),%%xmm2\n" \
            "\tmovdqu 48(%%rsp),%%xmm3\n" \
            "\tmovdqu 64(%%rsp),%%xmm4\n" \
            "\tmovdqu 80(%%rsp),%%xmm5\n" \
            "\tmovdqu 96(%%rsp),%%xmm6\n" \
            "\tmovdqu 112(%%rsp),%%xmm7\n" \
            "\taddq  $128,%%rsp\n" \
            "\tpopq %%r9\n"      \
            "\tpopq %%r8\n"      \
            "\tpopq %%rcx\n"     \
            "\tpopq %%rdx\n"     \
            "\tpopq %%rsi\n"     \
            "\tpopq %%rdi\n"     \
            "\tpopq %%rax\n"     \
            "\tjmp  *%c0(%%r11)\n" \
            : : "i" ((-lvo)*LIB_VECTSIZE) \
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
 * the base in %r11, since the caller will
 * have used the AROS_LIBFUNCSTUB() macro.
 *
 * Every argument register is kept across the call to
 * __aros_setoffsettable(): the integer ones, %rax (the vector register
 * count of a variadic call) and %xmm0-%xmm7, which carry floating-point
 * arguments. The callee may change any of them (they are caller-saved),
 * and does when it sets up the caller's task storage (task.resource).
 * After the seven pushes the stack is 16-byte aligned, as the call needs.
 */

#define __GM_STRINGIZE(x) #x
#define __AROS_GM_STACKCALL(fname, libbasename, libfuncname) \
    void libfuncname(void); \
    void __ ## fname ## _stackcall(void) \
    { \
        asm volatile( \
            "\t" __GM_STRINGIZE(libfuncname) " :\n" \
            "\tpushq %%rax\n"     \
            "\tpushq %%rdi\n"     \
            "\tpushq %%rsi\n"     \
            "\tpushq %%rdx\n"     \
            "\tpushq %%rcx\n"     \
            "\tpushq %%r8\n"      \
            "\tpushq %%r9\n"      \
            "\tsubq  $128,%%rsp\n" \
            "\tmovdqu %%xmm0,0(%%rsp)\n" \
            "\tmovdqu %%xmm1,16(%%rsp)\n" \
            "\tmovdqu %%xmm2,32(%%rsp)\n" \
            "\tmovdqu %%xmm3,48(%%rsp)\n" \
            "\tmovdqu %%xmm4,64(%%rsp)\n" \
            "\tmovdqu %%xmm5,80(%%rsp)\n" \
            "\tmovdqu %%xmm6,96(%%rsp)\n" \
            "\tmovdqu %%xmm7,112(%%rsp)\n" \
            "\tmovq  %%r11,%%rdi\n" \
            "\tmovabsq $__aros_setoffsettable,%%r11\n" \
            "\tcall *%%r11\n" \
            "\tmovdqu 0(%%rsp),%%xmm0\n" \
            "\tmovdqu 16(%%rsp),%%xmm1\n" \
            "\tmovdqu 32(%%rsp),%%xmm2\n" \
            "\tmovdqu 48(%%rsp),%%xmm3\n" \
            "\tmovdqu 64(%%rsp),%%xmm4\n" \
            "\tmovdqu 80(%%rsp),%%xmm5\n" \
            "\tmovdqu 96(%%rsp),%%xmm6\n" \
            "\tmovdqu 112(%%rsp),%%xmm7\n" \
            "\taddq  $128,%%rsp\n" \
            "\tpopq %%r9\n"      \
            "\tpopq %%r8\n"      \
            "\tpopq %%rcx\n"     \
            "\tpopq %%rdx\n"     \
            "\tpopq %%rsi\n"     \
            "\tpopq %%rdi\n"     \
            "\tpopq %%rax\n"     \
            "\tmovabsq $" #fname ",%%r11\n" \
            "\tjmp  *%%r11\n" \
            : : : \
        ); \
    }
    
#define AROS_GM_STACKCALL(fname, libbasename, lvo) \
     __AROS_GM_STACKCALL(fname, libbasename, AROS_SLIB_ENTRY(fname, libbasename, lvo))

/* Macro: AROS_GM_STACKALIAS(functionname, libbasename, lvo)
   This macro will generate an alias 'alias' for function
   'functionname'
*/

#if defined(__clang__)
  #define AROS_GM_STACKALIAS(fn, lib, lvo) 
#else
 #define __AROS_GM_STACKALIAS(fname, alias) \
    void alias(void); \
    asm(".weak " __GM_STRINGIZE(alias) "\n" \
        "\t.set " __GM_STRINGIZE(alias) "," #fname \
    );
 #define AROS_GM_STACKALIAS(fname, libbasename, lvo) \
    __AROS_GM_STACKALIAS(fname, AROS_SLIB_ENTRY(fname, libbasename, lvo))
#endif

#endif /* AROS_X86_64_GENMODULE_H */
