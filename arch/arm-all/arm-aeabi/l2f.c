/*
    Copyright (C) 2009-2026, The AROS Development Team. All rights reserved.
*/

#include <inttypes.h>

uint32_t __aeabi_ul2f(uint64_t val)
{
    const uint64_t half = 0x8000000000ULL;
    uint64_t rest;
    uint32_t result;
    int zeros;

    if (val == 0)
        return 0;

    /* long has 32 bits, so this has to be the long long version */
    zeros = __builtin_clzll(val);
    val <<= zeros;

    /* The leading one of the mantissa adds the missing 1 to the exponent */
    result = ((uint32_t)(0x7E + 63 - zeros) << 23) + (uint32_t)(val >> 40);

    /* Round to nearest, ties to even. A carry goes into the exponent. */
    rest = val & (2 * half - 1);
    if (rest > half || (rest == half && (result & 1)))
        result++;

    return result;
}

uint32_t __aeabi_l2f(int64_t val)
{
    if (val == 0)
        return 0;
    else if (val < 0)
        return 0x80000000 | __aeabi_ul2f(-(uint64_t)val);
    else
        return __aeabi_ul2f(val);
}
