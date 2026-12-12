#!/usr/bin/env python3
"""Generate exact round-to-integer and single-significand arithmetic vectors."""
# Copyright (C) 2026, The AROS Development Team. All rights reserved.
# Author: Michele Dipace (@kaffeine1)

import argparse
from fractions import Fraction
import random

from run_fpu_arith import INF, INTEGER, NEG, QUIET, condition, kind, negative, rational
from run_fpu_muldiv import DIV, MUL, expected
from run_fpu_round import (
    EXT, INEXACT, OVERFLOW, SNAN, binary_round, ext_bits, log2_floor, power, round_units,
)


FINT, FINTRZ, FSGLDIV, FSGLMUL = 0x01, 0x03, 0x24, 0x27
SGL_EXT = (23, EXT[1], EXT[2])
SPECIALS = (
    (0, 0), (NEG, 0), (INF, 0), (NEG | INF, INTEGER),
    (INF, QUIET | 0x1234), (NEG | INF, INTEGER | QUIET | 0x4321),
    (INF, INTEGER | 0x2468), (NEG | INF, 0x9753),
)


def round_integer(src, mode):
    if kind(src) == "nan":
        return (src[0], src[1] | QUIET), SNAN if not src[1] & QUIET else 0
    if kind(src) == "inf":
        return src, 0
    value = rational(src)
    rounded = round_units(value, Fraction(1), mode)
    return ext_bits(Fraction(rounded), negative(src)), INEXACT if value != rounded else 0


def truncate_significand(value):
    quantum = power(log2_floor(abs(value)) - SGL_EXT[0])
    return int(value / quantum) * quantum


def single_arithmetic(op, dst, src, mode):
    if any(kind(bits) != "finite" or not bits[1] for bits in (dst, src)):
        return expected(op, SGL_EXT, mode, dst, src)
    a, b = (truncate_significand(rational(bits)) for bits in (dst, src))
    exact = a * b if op == MUL else a / b
    rounded, status = binary_round(exact, SGL_EXT, mode)
    if status & OVERFLOW and rounded is not None:
        largest = power(EXT[2] + 1) - power(EXT[2] - EXT[0])
        rounded = -largest if exact < 0 else largest
    return ext_bits(rounded, exact < 0), status


def vector(name, op, precision, mode, dst, src, alias=False):
    if op in (FINT, FINTRZ):
        result, status = round_integer(src, 1 if op == FINTRZ else mode)
    else:
        result, status = single_arithmetic(MUL if op == FSGLMUL else DIV, dst, src, mode)
    fpcr = (precision << 6) | (mode << 4)
    extension = 0x80 | op | (0x0400 if alias else 0)
    return name, fpcr, extension, *dst, *src, *result, 0x00350000 | condition(result) | status


def integer_cases():
    eps = power(-64)
    magnitudes = (
        power(-16446), power(-100), Fraction(1, 2) - eps, Fraction(1, 2),
        Fraction(1, 2) + eps, Fraction(3, 4), 1 - eps, Fraction(3, 2),
        Fraction(5, 2), Fraction(7, 2), power(24) + 1, power(24) + Fraction(3, 2),
        power(53) + 1, power(63) - Fraction(1, 2), power(63) + 1, power(150) + power(100),
        power(16383),
    )
    sources = SPECIALS + tuple(ext_bits(sign * Fraction(x)) for x in magnitudes for sign in (-1, 1))
    for precision in range(3):
        for mode in range(4):
            for i, src in enumerate(sources):
                for op in (FINT, FINTRZ):
                    yield vector(f"integer-{op}-{precision}-{mode}-{i}", op, precision, mode,
                                 SPECIALS[6], src)


def single_cases():
    ulp, low = power(-23), power(-63)
    small, large = power(-16383), power(16383)
    even = Fraction(3, 2)
    pairs = (
        (1 + low, 1 - low / 2), (1 + ulp - low, 1 + ulp / 2),
        (1 + ulp, even), (1 + 3 * ulp, even), (1 + ulp, 1 + ulp),
        (1, 1 + low), (2 - ulp, 2 - ulp), (1, 3), (2, 3), (3, 2),
        (power(900), power(200)), (power(-900), power(200)),
        (large, 2), (large, Fraction(1, 2)), (small, Fraction(1, 2)),
        (small * ulp, Fraction(1, 2)), (small * ulp, 2), (small * power(-63), 2),
        (large * (2 - ulp), 1 + ulp), (large * (2 - ulp), 1 - ulp / 2),
    )
    for precision in range(3):
        for mode in range(4):
            for i, (a, b) in enumerate(pairs):
                for sign in (-1, 1):
                    dst, src = ext_bits(Fraction(a) * sign), ext_bits(Fraction(b))
                    for op in (FSGLMUL, FSGLDIV):
                        yield vector(f"single-{op}-{precision}-{mode}-{i}-{sign}", op, precision,
                                     mode, dst, src)
    operands = SPECIALS + ((0x3FFF, INTEGER), (NEG | 0x4000, INTEGER + 7))
    for i, dst in enumerate(operands):
        for j, src in enumerate(operands):
            for op in (FSGLMUL, FSGLDIV):
                yield vector(f"special-{op}-{i}-{j}", op, 1, (i + j) % 4, dst, src)
    for op in (FINT, FINTRZ, FSGLMUL, FSGLDIV):
        operand = ext_bits(Fraction(3, 2) + low)
        yield vector(f"alias-{op}", op, 2, 3, operand, operand, True)


def random_cases():
    rng = random.Random(680412)  # nosec B311 - fixed seed for reproducible test vectors
    for i in range(384):
        a = rng.randrange(-16383, 16384)
        b = rng.choice((a, -a, rng.randrange(-16383, 16384)))
        dst = (a + 16383) | rng.choice((0, NEG)), INTEGER | rng.getrandbits(63)
        src = (b + 16383) | rng.choice((0, NEG)), INTEGER | rng.getrandbits(63)
        for op in (FSGLMUL, FSGLDIV):
            yield vector(f"sample-{op}-{i}", op, rng.randrange(3), rng.randrange(4), dst, src)
        exponent = rng.randrange(-64, 65)
        src = (exponent + 16383) | rng.choice((0, NEG)), INTEGER | rng.getrandbits(63)
        for op in (FINT, FINTRZ):
            yield vector(f"sample-{op}-{i}", op, rng.randrange(3), rng.randrange(4), dst, src)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--write-vectors", required=True, type=argparse.FileType("w"))
    args = parser.parse_args()
    with args.write_vectors as output:
        for cases in (integer_cases, single_cases, random_cases):
            for name, *fields in cases():
                print(name, *(f"{value:x}" for value in fields), file=output)


if __name__ == "__main__":
    main()
