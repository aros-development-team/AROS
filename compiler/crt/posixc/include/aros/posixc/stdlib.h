#ifndef _POSIXC_STDLIB_H_
#define _POSIXC_STDLIB_H_

/*
    Copyright © 1995-2026, The AROS Development Team. All rights reserved.
    $Id$

    POSIX.1-2008 header file stdlib.h
*/

#include <aros/features.h>
#include <aros/system.h>

/* C99 */
/* MB_CUR_MAX of the calling thread's locale (uselocale()) */
#ifndef MB_CUR_MAX
__BEGIN_DECLS
int __posixc_mb_cur_max(void);
__END_DECLS
#define MB_CUR_MAX      ((size_t)__posixc_mb_cur_max())
#endif
#include <aros/stdc/stdlib.h>

/* It seems that also stdlib.h defines alloca() */
#include <alloca.h>

__BEGIN_DECLS

/* GNU/SVID extensions */
#if defined(_GNU_SOURCE)
double drand48(void);
double erand48(unsigned short [3]);
char *initstate(unsigned, char *, int);
long int jrand48(unsigned short int [3]);
void lcong48(unsigned short int [7]);
long int lrand48(void);
long int mrand48(void);
long int nrand48(unsigned short int [3]);
unsigned short int *seed48(unsigned short int [3]);
void srand48(long int);
void srandom(unsigned);
#endif

/* POSIX.1-2001 (also required at X/Open 6 and later, i.e. __USE_XOPEN2K) */
#if defined(_GNU_SOURCE) || (_POSIX_C_SOURCE >= 200112L) || defined(__USE_XOPEN2K)
int setenv(const char *, const char *, int);
int unsetenv(const char *);
int posix_memalign(void **memptr, size_t alignment, size_t size);
#endif

/*
 * realpath() is older than POSIX.1-2001: it is an XSI extension from XPG4v2,
 * so it is also visible at _XOPEN_SOURCE >= 500 (__USE_XOPEN_EXTENDED), which
 * is the level <aros/features.h> falls back to when the source defines no
 * feature test macro at all.
 */
#if defined(_GNU_SOURCE) || (_POSIX_C_SOURCE >= 200112L) || defined(__USE_XOPEN2K) \
    || defined(__USE_XOPEN_EXTENDED) || defined(__USE_XOPEN2K8)
char *realpath(const char *__restrict, char *__restrict);
#endif

/* XSI extensions (X/Open, e.g. XPG4, POSIX.1-2001) */
#if defined(_GNU_SOURCE) || defined(_XOPEN_SOURCE)
int mkstemp(char *);
#endif

/* BSD / GNU extensions */
#if defined(_GNU_SOURCE) || defined(_BSD_SOURCE)
char *mktemp(char *);
int getloadavg(double loadavg[], int n);
#endif

/* Deprecated or unimplemented functions (preserved) */
/* NOTIMPL long a64l(const char *); */
/* NOTIMPL int getsubopt(char **, char *const *, char **); */
/* NOTIMPL int grantpt(int); */
/* NOTIMPL char *l64a(long); */
/* NOTIMPL char *mkdtemp(char *); */
/* NOTIMPL int posix_openpt(int); */
/* NOTIMPL char *ptsname(int); */
int rand_r(unsigned int *);
/* NOTIMPL void setkey(const char *); */
/* NOTIMPL int unlockpt(int); */

/* Always available */
int putenv(const char *);
long random(void);

/* Deprecated POSIX (still implemented) */
char *setstate(char *);
/* Marked obsolescent by XPG4v2 and dropped from POSIX.1-2008, but posixc
   still provides it. */
char *gcvt(double number, int ndigit, char *buf);

/* POSIX.1-2008 / XSI-7 / GNU extensions */
#if defined(_GNU_SOURCE) || (_XOPEN_SOURCE >= 700) || (_POSIX_C_SOURCE >= 200809L)
#include <aros/types/locale_t.h>

long                strtol_l(const char *__restrict nptr, char **__restrict endptr, int base, locale_t loc);
float               strtof_l(const char *__restrict nptr, char **__restrict endptr, locale_t loc);
double              strtod_l(const char *__restrict nptr, char **__restrict endptr, locale_t loc);
long double         strtold_l(const char *__restrict nptr, char **__restrict endptr, locale_t loc);
unsigned long       strtoul_l(const char *__restrict nptr, char **__restrict endptr, int base, locale_t loc);
long long           strtoll_l(const char *__restrict nptr, char **__restrict endptr, int base, locale_t loc);
unsigned long long  strtoull_l(const char *__restrict nptr, char **__restrict endptr, int base, locale_t loc);
#endif

POSIXCFUNC(char *, getenv, (const char *name));
POSIXCFUNC(int, system, (const char *string));

__END_DECLS

#endif /* _POSIXC_STDLIB_H_ */
