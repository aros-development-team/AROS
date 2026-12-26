/*
    Copyright (C) 2009-2026, The AROS Development Team. All rights reserved.
*/

#include <inttypes.h>

void __attribute__((noreturn)) __aeabi_ldiv0(uint64_t);

/* The argument of __builtin_clz() must not be zero */
static int first_bit(uint64_t v)
{
        uint32_t high = v >> 32;

        if (high != 0)
                return __builtin_clz(high);

        return 32 + __builtin_clz((uint32_t)v);
}

uint64_t __uldiv(uint64_t a, uint64_t b)
{
        uint64_t ret = 0;
        if (b == 0)
        {
                __aeabi_ldiv0(a);
        }
        else if (b > a)
        {
                return 0;
        }
        else
        {
                int first_bit_a = first_bit(a);
                int first_bit_b = first_bit(b);
                uint64_t mask = 0x00000001ULL << (first_bit_b-first_bit_a);
                b <<= (first_bit_b - first_bit_a);

                do
                {
                        if (a >= b)
                        {
                                ret |= mask;
                                a -= b;
                        }

                        mask >>=1;
                        b >>=1;
                } while(mask);
        }
        return ret;
}

uint64_t __uldivmod_helper(uint64_t a, uint64_t b, uint64_t *remainder)
{
        uint64_t quotient;

        quotient = __uldiv(a, b);

        *remainder = a - b * quotient;

        return quotient;
}
