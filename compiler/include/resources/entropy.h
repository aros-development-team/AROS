/*
    Copyright (C) 2026, The AROS Development Team. All rights reserved.

    Desc: Public definitions for entropy.resource.
*/

#ifndef RESOURCES_ENTROPY_H
#define RESOURCES_ENTROPY_H

#include <exec/types.h>

#define ENTROPYNAME     "entropy.resource"

/* entropy.resource version */
#define ENTROPY_VERSION 2
#define ENTROPY_REVISION 0

/*
 * Source-quality flags, as reported by GetEntropyInfo().  They describe, in
 * architecture-neutral terms, which classes of entropy source the running
 * resource is able to draw on.  The software collector (EIF_SOFTWARE) is
 * always available; EIF_HARDWARE is set when an architecture back-end has
 * found a dedicated CPU/board entropy source, or the host's when hosted (the
 * identity of that source - e.g. a particular x86 instruction - is an
 * implementation detail and is not exposed here).
 */
#define EIB_SOFTWARE    0       /* generic software collector (always set)  */
#define EIB_HARDWARE    1       /* some CPU/board hardware source is present */
#define EIB_SEEDED      2       /* has had a seed of credited entropy (V2)  */

#define EIF_SOFTWARE    (1L << EIB_SOFTWARE)
#define EIF_HARDWARE    (1L << EIB_HARDWARE)
#define EIF_SEEDED      (1L << EIB_SEEDED)

/*
 * GetSeededEntropy() is there from this version on. OpenResource() takes no
 * version: look at lib_Version before the call.
 */
#define ENTROPY_SEEDED_VERSION  2

/* Results of GetSeededEntropy(). With any but the first, nothing was written. */
#define ENTROPYERR_OK           0       /* all the bytes were written        */
#define ENTROPYERR_PARAM        (-1)    /* no buffer                         */
#define ENTROPYERR_NOTSEEDED    (-2)    /* there is a source: it may come    */
#define ENTROPYERR_NOSOURCE     (-3)    /* there is none, until a reset      */

#endif /* RESOURCES_ENTROPY_H */
