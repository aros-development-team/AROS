#!/usr/bin/env python3
"""Generate rational multiply, divide and square-root reference vectors."""
# Copyright (C) 2026, The AROS Development Team. All rights reserved.
# Author: Michele Dipace (@kaffeine1)

import argparse
from fractions import Fraction
from math import isqrt
import random

from run_fpu_arith import INF, INTEGER, NEG, QUIET, condition, kind, negative, rational
from run_fpu_round import (
    DOUBLE, EXT, SINGLE, INEXACT, OPERR, OVERFLOW, SNAN, UNDERFLOW,
    binary_round, ext_bits, log2_floor, power,
)


SQRT, DIV, MUL = 0x04, 0x20, 0x23
SINGLE_OP = {SQRT: 0x41, DIV: 0x60, MUL: 0x63}
FORMATS = (EXT, SINGLE, DOUBLE)
DZ = 0x0410
ZERO, ONE = (0, 0), (0x3FFF, INTEGER)
INVALID = (INF, 2**64 - 1), OPERR


def sqrt_round(value, fmt, mode):
    """Measure the root in destination units using squared boundaries."""
    fraction, lower, upper = fmt
    exponent = log2_floor(value) // 2
    unit = power(max(lower, exponent) - fraction)
    squared = value / (unit * unit)
    k = isqrt(squared.numerator // squared.denominator)
    exact = k * k == squared
    if not exact:
        midpoint_squared = Fraction((2 * k + 1)**2, 4)
        nearest_up = squared > midpoint_squared or (squared == midpoint_squared and k % 2)
        if mode == 3 or (mode == 0 and nearest_up):
            k += 1
    rounded = k * unit
    if rounded >= power(upper + 1):
        rounded = None if mode in (0, 3) else power(upper + 1) - power(upper - fraction)
        return rounded, OVERFLOW | INEXACT
    tiny = exponent < lower
    status = UNDERFLOW if tiny else 0
    if not exact:
        status |= INEXACT | (0x20 if tiny else 0)
    return rounded, status


def expected(op, fmt, mode, dst, src):
    nans = [bits for bits in ((src,) if op == SQRT else (dst, src)) if kind(bits) == "nan"]
    if nans:
        se, sig = nans[0]
        return (se, sig | QUIET), SNAN if any(not bits & QUIET for _, bits in nans) else 0

    a_inf, b_inf = kind(dst) == "inf", kind(src) == "inf"
    if op == SQRT:
        if not b_inf and not src[1]:
            return (src[0] & NEG, 0), 0
        if negative(src):
            return INVALID
        if b_inf:
            return src, 0
        rounded, status = sqrt_round(rational(src), fmt, mode)
        return ext_bits(rounded, minimum=fmt[1]), status

    sign = NEG if negative(dst) != negative(src) else 0
    a_zero, b_zero = not a_inf and not dst[1], not b_inf and not src[1]
    if op == MUL:
        if (a_inf and b_zero) or (b_inf and a_zero):
            return INVALID
        if a_inf or b_inf:
            return (sign | INF, (dst if a_inf else src)[1]), 0
        if a_zero or b_zero:
            return (sign, 0), 0
        value = rational(dst) * rational(src)
    else:
        if (a_inf and b_inf) or (a_zero and b_zero):
            return INVALID
        if a_inf:
            return (sign | INF, dst[1]), 0
        if b_inf or a_zero:
            return (sign, 0), 0
        if b_zero:
            return (sign | INF, 0), DZ
        value = rational(dst) / rational(src)
    rounded, status = binary_round(value, fmt, mode)
    return ext_bits(rounded, bool(sign), fmt[1]), status


def vector(name, op, precision, mode, dst, src, forced=False, same_register=False):
    encoding = op
    fpcr = (precision << 6) | (mode << 4)
    if forced:
        encoding = SINGLE_OP[op] + (4 if precision == 2 else 0)
        fpcr ^= 0xC0  # Select the other precision in FPCR.
    extension = 0x80 | encoding | (0x0400 if same_register else 0)
    result, status = expected(op, FORMATS[precision], mode, dst, src)
    return name, fpcr, extension, *dst, *src, *result, 0x00350000 | condition(result) | status


def precision_cases():
    for precision, (fraction, lower, upper) in enumerate(FORMATS):
        ulp = power(-fraction)
        min_normal = power(lower)
        least = power(lower - fraction)
        largest = power(upper + 1) - power(upper - fraction)
        pairs = {
            MUL: (
                (1 + power(-32), 1 + power(-32) - power(-63)),
                (1 + power(-32), 1 + power(-32)),
                (1 + power(-32), 1 + power(-32) + power(-63)),
                (Fraction(3, 2), 1 + power(-63)),
                (1 + ulp, 1 + ulp),
                (1 + ulp, 1 - ulp / 2),
                (min_normal, 1 - ulp / 2),        # Tiny before rounding to normal.
                (least, 1), (least, Fraction(1, 2)), (least, Fraction(3, 4)),
                (largest, 1 + ulp), (largest, 2),
                (least, least), (largest, largest),
            ),
            DIV: (
                (1, 3), (3, 2), (2, 3), (3, 1),
                (1 + power(-63), 1 + power(-62)),
                (least, 1), (least, 2), (least, 3),
                (largest, 1 - ulp / 2), (largest, Fraction(1, 2)),
                (least, largest), (largest, least),
            ),
        }
        roots = (
            1, 2, 4, Fraction(1, 2), Fraction(1, 4), 1 + ulp, 1 + 2 * ulp,
            4 - 2 * ulp, least, largest, power(-16446), power(16383),
            power(max(-16446, 2 * lower)), power(min(16383, 2 * upper)),
        )
        if precision:
            pairs[MUL] += ((1 + ulp, 1 + ulp / 2), (largest, 1 + ulp / 2))
            pairs[DIV] += (
                (1 + ulp, 1 + ulp / 2), (1 + ulp / 2, 1), (1 + 3 * ulp / 2, 1),
                (min_normal, 1 + ulp / 2),
            )
            roots += (least**2, least**2 / 4, least**2 / 2, min_normal**2,
                      power(2 * (upper + 1)))
        if precision == 1:
            midpoint_square = (1 + ulp / 2)**2
            roots += (midpoint_square - power(-63), midpoint_square,
                      midpoint_square + power(-63), (1 + 3 * ulp / 2)**2)
        for mode in range(4):
            for op, operands in pairs.items():
                for i, (a, b) in enumerate(operands):
                    for sign in (-1, 1):
                        tag = f"edge-{op}-{precision}-{mode}-{i}-{sign}"
                        dst, src = ext_bits(sign * Fraction(a)), ext_bits(Fraction(b))
                        yield vector(tag, op, precision, mode, dst, src)
                        if precision:
                            yield vector(tag + "-forced", op, precision, mode, dst, src, True)
            for i, value in enumerate(roots):
                tag = f"root-{precision}-{mode}-{i}"
                src = ext_bits(Fraction(value))
                yield vector(tag, SQRT, precision, mode, ZERO, src)
                if precision:
                    yield vector(tag + "-forced", SQRT, precision, mode, ZERO, src, True)


def special_cases():
    operands = (
        ZERO, (NEG, 0), (INF, 0), (NEG | INF, INTEGER), (INF, QUIET | 0x1234),
        (NEG | INF, INTEGER | QUIET | 0x4321), (INF, INTEGER | 0x2468), (NEG | INF, 0x9753),
        ext_bits(Fraction(-3)), ext_bits(Fraction(2)), (0, 1), (NEG | 0x4000, INTEGER // 2),
    )
    for precision in range(3):
        for i, a in enumerate(operands):
            for j, b in enumerate(operands):
                for op in (MUL, DIV):
                    yield vector(f"special-{op}-{precision}-{i}-{j}", op, precision, 0, a, b)
            # The previous destination is ignored by square root, even a signaling NaN.
            yield vector(f"special-root-{precision}-{i}", SQRT, precision, 0, operands[6], a)
    for op in (MUL, DIV, SQRT):
        value = ext_bits(Fraction(2))
        yield vector(f"same-register-{op}", op, 0, 0, value, value, same_register=True)


def random_cases():
    rng = random.Random(680402)  # nosec B311 - fixed seed for reproducible test vectors
    for i in range(512):
        a = rng.randrange(-16383, 16384)
        b = rng.choice((a, -a, a + 1, -a - 1, rng.randrange(-16383, 16384)))
        b = min(16383, max(-16383, b))
        sign = rng.choice((0, NEG))
        dst = (a + 16383) | sign, INTEGER | rng.getrandbits(63)
        src = b + 16383, INTEGER | rng.getrandbits(63)
        for op in (MUL, DIV, SQRT):
            precision = rng.randrange(3)
            yield vector(f"sample-{i}-{op}", op, precision, rng.randrange(4), dst, src,
                         bool(precision and rng.randrange(2)))


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--write-vectors", required=True, type=argparse.FileType("w"))
    args = parser.parse_args()
    with args.write_vectors as output:
        for cases in (precision_cases(), special_cases(), random_cases()):
            for name, *fields in cases:
                print(name, *(format(value, "x") for value in fields), file=output)


if __name__ == "__main__":
    main()
