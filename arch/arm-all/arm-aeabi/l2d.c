/*
    Copyright (C) 2009-2026, The AROS Development Team. All rights reserved.
*/

#include <inttypes.h>

uint64_t __aeabi_ul2d(uint64_t val)
{
    const uint64_t half = 0x400;
    uint64_t rest;
    uint64_t result;
    int zeros;

    if (val == 0)
        return 0;

    /* long has 32 bits, so this has to be the long long version */
    zeros = __builtin_clzll(val);
    val <<= zeros;

    /* The leading one of the mantissa adds the missing 1 to the exponent */
    result = ((uint64_t)(0x3FE + 63 - zeros) << 52) + (val >> 11);

    /* Round to nearest, ties to even. A carry goes into the exponent. */
    rest = val & (2 * half - 1);
    if (rest > half || (rest == half && (result & 1)))
        result++;

    return result;
}

uint64_t __aeabi_l2d(int64_t val)
{
    if (val == 0)
    return 0;

    if (val < 0)
        return (uint64_t)0x8000000000000000 | __aeabi_ul2d(-(uint64_t)val);
    else
        return __aeabi_ul2d((uint64_t)val);
}
