#!/usr/bin/env python3
# Copyright (C) 2026, The AROS Development Team. All rights reserved.

"""Print the fixed-point pi constants after certifying the reduction bound.

From workbench/libs/m68kjit, run:
    python3 gen_fpu_trig_table.py > m68kjit_fpu_trig_table.h
"""

BITS = 16832
PREFIX = 192
CANCEL = 96


def atan_bounds(divisor, scale):
    """Bound scale * atan(1/divisor) by summing the alternating series."""
    low = high = 0
    power = divisor
    odd = 1
    sign = 1
    while power * odd < scale:
        term = scale // (power * odd)
        if sign > 0:
            low += term
            high += term + 1
        else:
            low -= term + 1
            high -= term
        power *= divisor * divisor
        odd += 2
        sign = -sign
    # The first omitted term bounds the alternating tail.
    return (low, high + 1) if sign > 0 else (low - 1, high)


def constants():
    # pi = 16 atan(1/5) - 4 atan(1/239).
    guard = 32
    scale = 1 << (BITS + guard)
    a, b = atan_bounds(5, scale)
    c, d = atan_bounds(239, scale)
    low, high = 16 * a - 4 * d, 16 * b - 4 * c
    half_shift = BITS + guard - 255
    pi_half = low >> half_shift
    reciprocal = (scale << (BITS + 1)) // high
    if pi_half != high >> half_shift or reciprocal != (scale << (BITS + 1)) // low:
        raise ValueError("Increase the guard precision")
    return pi_half, reciprocal


def certify(reciprocal):
    """Check all continued fractions needed for the cancellation bound."""
    base = 1 << PREFIX
    gap = 1 << (PREFIX - CANCEL)
    for exponent in range(-1, 16384):
        offset = BITS + 63 - exponent - PREFIX
        fraction = (reciprocal >> offset) % base
        numerator, denominator = fraction, base
        prev, q = 1, 0
        # Each remainder is |q*fraction - p*base| for the current convergent p/q.
        while denominator:
            digit, remainder = divmod(numerator, denominator)
            prev, q = q, prev + digit * q
            if q >= 1 << 64:
                break
            if remainder <= gap:
                raise ValueError(f"Cancellation bound fails at exponent {exponent}")
            numerator, denominator = denominator, remainder


def words(value, count):
    for start in range(0, count, 4):
        row = [f"0x{(value >> (32 * i)) & 0xFFFFFFFF:08X}u"
               for i in range(start, min(start + 4, count))]
        print("    " + ", ".join(row) + ",")


def main():
    pi_half, reciprocal = constants()
    certify(reciprocal)
    print("""/*
    Copyright (C) 2026, The AROS Development Team. All rights reserved.

    From workbench/libs/m68kjit, regenerate with:
    python3 gen_fpu_trig_table.py > m68kjit_fpu_trig_table.h
    The alternating sums for pi = 16*atan(1/5) - 4*atan(1/239) use 16864
    fraction bits. Their bounds give the same floors for pi/2 at 256
    fraction bits and 2/pi at 16832 fraction bits.
    Words are least significant first.
*/""")
    print("static const struct HJFixed fpu_fixed_pi_half =\n{{")
    words(pi_half, 9)
    print("}};\n")
    print(f"enum {{ FP_REDUCE_BITS = {BITS}, FP_REDUCE_WORDS = FP_REDUCE_BITS / 32 }};")
    print("static const uint32_t fpu_fixed_two_over_pi[FP_REDUCE_WORDS] =\n{")
    words(reciprocal, BITS // 32)
    print("};")


if __name__ == "__main__":
    main()
