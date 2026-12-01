/*
    Copyright (C) 2026, The AROS Development Team. All rights reserved.

    Desc: Internal data structures for entropy.resource.
*/

#ifndef ENTROPY_INTERN_H
#define ENTROPY_INTERN_H

#include <exec/types.h>
#include <exec/libraries.h>
#include <exec/semaphores.h>

#include <resources/entropy.h>

/* Size of the ChaCha20 CSPRNG state that backs the resource. */
#define ENTROPY_KEYSZ   32      /* 256-bit key                              */
#define ENTROPY_NONCESZ 12      /* 96-bit nonce                             */

/* Credited bits that make a seed: as many as the key has. */
#define ENTROPY_SEED_BITS 256

/* How often the back-end is asked for its first seed, at initialisation. */
#define ENTROPY_SEED_TRIES 16

/* How often by one GetSeededEntropy(), with the lock held: what they bring
   stays, and the next call goes on from there. */
#define ENTROPY_CALL_TRIES 8

struct EntropyBase;

/*
 * A hardware entropy back-end.  Architecture-specific code installs one of
 * these through Entropy_HW_Init(); it must place up to length bytes of raw
 * hardware entropy into buffer and return the number of bytes actually
 * produced (0 if the hardware failed to deliver this time).  The generic
 * resource treats whatever it returns as an additional seed - it is always
 * run through the CSPRNG, never handed to the caller directly - so a weak or
 * even hostile source can only ever help, never weaken, the output.
 *
 * It is called with eb_Lock held and must not wait: how much it may do is
 * limited by itself, not by its caller, which limits how often it is called.
 */
typedef ULONG (*entropy_hwfn)(struct EntropyBase *EntropyBase,
                              UBYTE *buffer, ULONG length);

struct EntropyBase
{
    struct Library          eb_LibNode;
    struct SignalSemaphore  eb_Lock;        /* serialises pool access       */

    /* ChaCha20 "fast key erasure" CSPRNG state. */
    UBYTE                   eb_Key[ENTROPY_KEYSZ];
    UBYTE                   eb_Nonce[ENTROPY_NONCESZ];
    ULONG                   eb_Counter;     /* ChaCha block counter         */

    ULONG                   eb_Sequence;    /* monotonic per-request tick   */

    /* What the system's own sources bring, kept apart until it makes a seed. */
    UBYTE                   eb_Pool[ENTROPY_KEYSZ];
    ULONG                   eb_Bits;        /* credited to eb_Pool          */
    ULONG                   eb_Seeded;      /* the key has had such a seed  */

    /* Hardware back-end, installed by Entropy_HW_Init() (NULL = software). */
    entropy_hwfn            eb_HWGather;
    APTR                    eb_HWData;      /* private to the back-end      */
    ULONG                   eb_HWBits;      /* credited per byte it brings  */
    ULONG                   eb_Flags;       /* EIF_* source flags           */
};

/* --- CSPRNG core (entropy_chacha.c) ------------------------------------- */

/* Take len bytes of any origin into the CSPRNG key. They earn no credit. */
void Entropy_CRNG_Reseed(struct EntropyBase *EntropyBase,
                         const UBYTE *seed, ULONG len);

/* Take len bytes of one of the system's own sources, estimated to bring bits
   of entropy, into the pool. When the pool has a seed's worth it goes into the
   key all at once: in small doses, with output in between, each could be
   guessed on its own. */
void Entropy_Credit(struct EntropyBase *EntropyBase,
                    const UBYTE *data, ULONG len, ULONG bits);

/* Ask the back-end once, if there is one, and credit what it brings.
   FALSE if it brought nothing. */
BOOL Entropy_CreditHardware(struct EntropyBase *EntropyBase);

/* Ask the back-end until it has brought a seed or has nothing, at most tries
   times. Whether the resource is seeded. */
BOOL Entropy_SeedHardware(struct EntropyBase *EntropyBase, ULONG tries);

/* GetSeededEntropy(): ENTROPYERR_xxx. Either all of out is written or none of
   it. The caller holds eb_Lock. */
LONG Entropy_DeliverSeeded(struct EntropyBase *EntropyBase,
                           UBYTE *out, ULONG len);

/* Freshen the key from all sources, then produce len bytes. The caller holds
   eb_Lock. */
void Entropy_Deliver(struct EntropyBase *EntropyBase, UBYTE *out, ULONG len);

/* Produce len bytes of CSPRNG output into out, advancing (and erasing) the
   key as it goes so past output cannot be recomputed from the new state. */
void Entropy_CRNG_Generate(struct EntropyBase *EntropyBase,
                           UBYTE *out, ULONG len);

/* --- Generic software entropy source (entropy_software.c) --------------- */

/* Sample cheap, always-available system state (scheduler counters, pointers,
   free-memory figures, timing jitter) into buffer, returning the number of
   bytes written (<= length). */
ULONG Entropy_GatherSoftware(struct EntropyBase *EntropyBase,
                             UBYTE *buffer, ULONG length);

/* --- Hardware back-end hook (entropy_hw.c, overridable per arch) --------- */

/* Whether there is a source is decided here, once: eb_HWGather stays NULL when
   there is none, and GetSeededEntropy() says so for good. A source that has
   nothing just then (it warms up, it stalls) is installed all the same. */
/* Called once at resource init.  The generic implementation installs no
   hardware source; an architecture override detects CPU/board entropy
   hardware (e.g. x86 RDRAND/RDSEED) and, if present, sets eb_HWGather, its
   estimate eb_HWBits and the matching EIF_* bits in eb_Flags. */
void Entropy_HW_Init(struct EntropyBase *EntropyBase);

/* --- eb_Seeded ----------------------------------------------------------- */

/* Set once, with eb_Lock held. GetEntropyInfo() reads it without: atomic, so
   that it is whole and really read, and relaxed, for it is information and
   orders nothing. Who holds the lock may read it plainly. */
#define ENTROPY_SETSEEDED(e) __atomic_store_n(&(e)->eb_Seeded, TRUE, __ATOMIC_RELAXED)
#define ENTROPY_ISSEEDED(e)  __atomic_load_n(&(e)->eb_Seeded, __ATOMIC_RELAXED)

/* --- small shared helper ------------------------------------------------ */

/* Zero memory such that the compiler may not optimise the wipe away (used to
   erase transient key/seed material). */
static inline void Entropy_Wipe(void *p, ULONG len)
{
    volatile UBYTE *b = (volatile UBYTE *)p;
    while (len--)
        *b++ = 0;
}

#endif /* ENTROPY_INTERN_H */
