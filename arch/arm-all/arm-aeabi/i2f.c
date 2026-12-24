/*
    Copyright (C) 2009-2026, The AROS Development Team. All rights reserved.
*/

#include <inttypes.h>

uint32_t __aeabi_ui2f(uint32_t val)
{
    const uint32_t half = 0x80;
    uint32_t rest;
    uint32_t result;
    int zeros;

    if (val == 0)
        return 0;

    zeros = __builtin_clz(val);
    val <<= zeros;

    /* The leading one of the mantissa adds the missing 1 to the exponent */
    result = ((uint32_t)(0x7E + 31 - zeros) << 23) + (val >> 8);

    /* Round to nearest, ties to even. A carry goes into the exponent. */
    rest = val & (2 * half - 1);
    if (rest > half || (rest == half && (result & 1)))
        result++;

    return result;
}

uint32_t __aeabi_i2f(int32_t val)
{
    if (val == 0)
        return 0;

    if (val < 0)
        return 0x80000000 | __aeabi_ui2f(-(uint32_t)val);
    else
        return __aeabi_ui2f(val);
}

