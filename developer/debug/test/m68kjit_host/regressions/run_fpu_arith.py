#!/usr/bin/env python3
"""Generate exact rational arithmetic vectors for the m68kjit host fixture."""
# Copyright (C) 2026, The AROS Development Team. All rights reserved.
# Author: Michele Dipace (@kaffeine1)

import argparse
from fractions import Fraction
import random

from run_fpu_round import (
    DOUBLE, EXT, SINGLE, OPERR, SNAN, binary_round, ext_bits, power,
)


N, Z, I, NAN = (1 << bit for bit in (27, 26, 25, 24))
NEG, INF = 0x8000, 0x7FFF
INTEGER, QUIET = 1 << 63, 1 << 62
ABS, NEGATE, ADD, SUB, CMP, TST = 0x18, 0x1A, 0x22, 0x28, 0x38, 0x3A
BASE_FPSR = 0x00350010   # Nonzero quotient and previously accrued divide by zero.
FORMATS = (EXT, SINGLE, DOUBLE)


def kind(value):
    se, sig = value
    if (se & INF) != INF:
        return "finite"
    return "nan" if sig % INTEGER else "inf"


def negative(value):
    return bool(value[0] & NEG)


def rational(bits):
    se, sig = bits
    value = Fraction(sig) * power((se & INF) - 16383 - 63)
    return -value if negative(bits) else value


def condition(bits):
    flags = N if negative(bits) else 0
    if kind(bits) == "nan":
        return flags | NAN
    if kind(bits) == "inf":
        return flags | I
    return flags if bits[1] else flags | Z


def comparison_key(bits):
    if kind(bits) == "inf":
        return (-1 if negative(bits) else 1), 0
    return 0, rational(bits)


def expected(op, fmt, mode, dst, src):
    # NaN rules are architectural. Finite expectations below use signed
    # Fractions throughout and round in the destination's units.
    nans = [value for value in ((dst, src) if op in (ADD, SUB, CMP) else (src,))
            if kind(value) == "nan"]
    if nans:
        sign_exp, payload = nans[0]
        status = SNAN if any(not bits & QUIET for _, bits in nans) else 0
        result = sign_exp, payload | QUIET
        return (dst if op in (CMP, TST) else result), condition(result) | status
    if op == CMP:
        a, b = comparison_key(dst), comparison_key(src)
        return dst, Z if a == b else N if a < b else 0
    if op == TST:
        return dst, condition(src)
    if op in (ABS, NEGATE):
        sign = op == NEGATE and not negative(src)
        if kind(src) == "inf":
            result = (INF | (NEG if sign else 0), src[1])
            return result, condition(result)
        value = abs(rational(src)) * (-1 if sign else 1)
    else:
        dst_sign = negative(dst)
        src_sign = negative(src) ^ (op == SUB)
        if kind(dst) == "inf" or kind(src) == "inf":
            if kind(dst) == kind(src) and dst_sign != src_sign:
                return (INF, 2**64 - 1), NAN | OPERR
            inf, sign = (dst, dst_sign) if kind(dst) == "inf" else (src, src_sign)
            result = (INF | (NEG if sign else 0), inf[1])
            return result, condition(result)
        a, b = rational(dst), rational(src)
        value = a - b if op == SUB else a + b
        sign = value < 0
        if not value:
            sign = dst_sign if not a and not b and dst_sign == src_sign else mode == 2
    result, status = binary_round(value, fmt, mode)
    bits = ext_bits(result, sign, fmt[1])
    return bits, condition(bits) | status


def vector(name, op, precision, mode, dst, src, forced=False, same_register=False):
    operation = op
    fpcr = (precision << 6) | (mode << 4)
    if forced:
        operation |= 0x40 if precision == 1 else 0x44
        fpcr ^= 0xC0  # Select the other precision in FPCR.
    extension = (0 if op == TST else 0x80) | operation
    if same_register:
        extension |= 0x0400
    result, fpsr = expected(op, FORMATS[precision], mode, dst, src)
    return name, fpcr, extension, *dst, *src, *result, BASE_FPSR | fpsr


def finite_cases():
    zero = (0, 0)
    one = ext_bits(Fraction(1))
    yield vector("extended-1-plus-2^-60", ADD, 0, 0, one, ext_bits(power(-60)))
    yield vector("compare-below-selected-ulp", CMP, 1, 0, one, ext_bits(1 + power(-60)))
    yield vector("compare-beyond-selected-range", CMP, 1, 0,
                 ext_bits(power(16383)), ext_bits(-power(16383)))
    yield vector("test-tiny-with-single-precision", TST, 1, 0, zero, (0x8000, 1))
    for precision, (fraction, lower, upper) in enumerate(FORMATS):
        ulp = power(-fraction)
        least = power(lower - fraction)
        largest = power(upper + 1) - power(upper - fraction)
        min_normal = power(lower)
        pairs = (
            (Fraction(1), ulp / 2),              # Ties to even and odd.
            (Fraction(1) + ulp, ulp / 2),
            (Fraction(1), ulp / 2 - power(-fraction - 4)),
            (Fraction(1), ulp / 2 + power(-fraction - 4)),
            (2 - ulp, ulp / 2),                  # Rounding carry.
            (Fraction(1), power(-16446)),        # Sticky beyond the alignment window.
            (Fraction(1), 1 - power(-64)),       # Deep exact cancellation.
            (Fraction(1), Fraction(1)),
            (largest, largest),                 # Intermediate exponent beyond range.
            (largest, power(upper - fraction - 1)),
            (min_normal, least),                 # Exact tiny difference.
            (least, least),
        )
        if precision:
            pairs += (
                (Fraction(1) + ulp / 2, power(-80)),  # Pre-rounding changes the answer.
                (min_normal, least / 2),              # Tiny result rounding up to normal.
                (least, least / 2),
                (least, least / 2 - power(lower - fraction - 6)),
                (Fraction(0), least / 2),
                (Fraction(0), power(upper + 1)),
            )
        for index, (a, b) in enumerate(pairs):
            for sign in (1, -1):
                dst, src = ext_bits(sign * a), ext_bits(sign * b)
                for mode in range(4):
                    for op in (ADD, SUB, ABS, NEGATE):
                        tag = f"edge-{precision}-{index}-{sign}-{mode}-{op}"
                        yield vector(tag, op, precision, mode, dst, src)
                        if precision:
                            yield vector(tag + "-forced", op, precision, mode, dst, src, True)
                    yield vector(f"zero-dst-{precision}-{index}-{sign}-{mode}",
                                 SUB, precision, mode, zero, dst)

    # The noncanonical -1 equals the normalized -1. Zero and unnormal
    # inputs also cross the exponent-zero encoding boundary.
    unnormal = (0xC000, INTEGER // 2)
    for op in (ADD, SUB, CMP, TST, NEGATE, ABS):
        yield vector(f"unnormal-{op}", op, 0, 0, ext_bits(Fraction(-1)), unnormal)
        yield vector(f"least-subnormal-{op}", op, 0, 0, (0, 2), (0, 1))
        yield vector(f"same-register-{op}", op, 0, 0, one, one, same_register=True)


def special_cases():
    operands = (
        (0, 0), (NEG, 0), (INF, 0), (NEG | INF, INTEGER),
        (INF, QUIET | 0x1234), (NEG | INF, INTEGER | QUIET | 0x4321),
        (INF, INTEGER | 0x2468), (NEG | INF, 0x9753),
        ext_bits(Fraction(-3)), ext_bits(Fraction(2)),
    )
    for op in (ADD, SUB, CMP):
        for i, dst in enumerate(operands):
            for j, src in enumerate(operands):
                for mode in (0, 2):
                    yield vector(f"special-{op}-{i}-{j}-{mode}", op, 0, mode, dst, src)
    for op in (TST, NEGATE, ABS):
        for i, src in enumerate(operands):
            for precision in range(3):
                yield vector(f"monadic-{op}-{i}-{precision}", op, precision, 0, operands[0], src)
                if precision and op != TST:
                    yield vector(f"monadic-forced-{op}-{i}-{precision}", op, precision, 0,
                                 operands[0], src, True)


def random_cases():
    rng = random.Random(68040)  # nosec B311 - fixed seed for reproducible test vectors
    for index in range(512):
        exponent = rng.choice([0, 1, 0x3C01, 0x3F81, 0x3FFF, 0x407E, 0x43FE, 0x7FFE,
                               rng.randrange(0x7FFF)])
        other = min(0x7FFE, max(0, exponent + rng.choice(
            [0, -1, 1, -2, 2, -3, 3, 11, -40, 63, -64, 65, 66, 67, -68, -1000])))
        dst = exponent | (rng.randrange(2) << 15), INTEGER | rng.getrandbits(63)
        src = other | (rng.randrange(2) << 15), INTEGER | rng.getrandbits(63)
        for op in (ADD, SUB, CMP):
            yield vector(f"sample-{index}-{op}", op, rng.randrange(3), rng.randrange(4), dst, src)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--write-vectors", required=True, type=argparse.FileType("w"))
    args = parser.parse_args()
    with args.write_vectors as output:
        for cases in (finite_cases(), special_cases(), random_cases()):
            for name, *fields in cases:
                print(name, *(format(value, "x") for value in fields), file=output)


if __name__ == "__main__":
    main()
