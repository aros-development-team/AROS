/*
    Copyright (C) 2026, The AROS Development Team. All rights reserved.

    Desc: What entropy.resource delivers, and when: the back-end asked, the
          bytes given, the seeded state. The caller holds eb_Lock.
*/

#include <exec/types.h>

#include "entropy_intern.h"

BOOL Entropy_CreditHardware(struct EntropyBase *EntropyBase)
{
    UBYTE hw[64];
    ULONG n;

    if (EntropyBase->eb_HWGather == NULL)
        return FALSE;

    n = EntropyBase->eb_HWGather(EntropyBase, hw, sizeof(hw));
    if (n)
        Entropy_Credit(EntropyBase, hw, n, n * EntropyBase->eb_HWBits);
    Entropy_Wipe(hw, sizeof(hw));

    return n != 0;
}

void Entropy_Deliver(struct EntropyBase *EntropyBase, UBYTE *out, ULONG len)
{
    UBYTE seed[128];
    ULONG n;

    /* Freshen the key from the always-available software collector... */
    n = Entropy_GatherSoftware(EntropyBase, seed, sizeof(seed));
    Entropy_CRNG_Reseed(EntropyBase, seed, n);
    Entropy_Wipe(seed, sizeof(seed));

    /* ...and from the hardware source, when one is installed. */
    Entropy_CreditHardware(EntropyBase);

    Entropy_CRNG_Generate(EntropyBase, out, len);
}

BOOL Entropy_SeedHardware(struct EntropyBase *EntropyBase, ULONG tries)
{
    ULONG n;

    for (n = 0; n < tries && !EntropyBase->eb_Seeded; n++)
        if (!Entropy_CreditHardware(EntropyBase))
            break;

    return EntropyBase->eb_Seeded;
}

LONG Entropy_DeliverSeeded(struct EntropyBase *EntropyBase,
                           UBYTE *out, ULONG len)
{
    if (out == NULL)
        return ENTROPYERR_PARAM;

    /* A source that was late may bring what is missing. */
    if (!Entropy_SeedHardware(EntropyBase, ENTROPY_CALL_TRIES))
        return EntropyBase->eb_HWGather ? ENTROPYERR_NOTSEEDED : ENTROPYERR_NOSOURCE;

    /* From here on nothing fails: not the source, which may have gone. */
    Entropy_Deliver(EntropyBase, out, len);

    return ENTROPYERR_OK;
}
