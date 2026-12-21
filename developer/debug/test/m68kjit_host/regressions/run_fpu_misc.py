#!/usr/bin/env python3
"""Generate exact FPU software-service arithmetic vectors."""
# Copyright (C) 2026, The AROS Development Team. All rights reserved.
# Author: Michele Dipace (@kaffeine1)

import argparse
from fractions import Fraction
import random

from run_fpu_arith import FORMATS, INF, INTEGER, NEG, QUIET, condition, kind, negative, rational
from run_fpu_muldiv import DIV, MUL, expected
from run_fpu_round import (
    EXT, INEXACT, OPERR, OVERFLOW, SNAN, binary_round, ext_bits, log2_floor, power, round_units,
)


FINT, FINTRZ, FSGLDIV, FSGLMUL = 0x01, 0x03, 0x24, 0x27
FGETEXP, FGETMAN, FMOD, FREM, FSCALE = 0x1E, 0x1F, 0x21, 0x25, 0x26
SGL_EXT = (23, EXT[1], EXT[2])
DEFAULT_NAN = (INF, 2**64 - 1)
SEED_QUOTIENT = 0x35
SPECIALS = (
    (0, 0), (NEG, 0), (INF, 0), (NEG | INF, INTEGER),
    (INF, QUIET | 0x1234), (NEG | INF, INTEGER | QUIET | 0x4321),
    (INF, INTEGER | 0x2468), (NEG | INF, 0x9753),
)


def nan_result(operands):
    nans = [bits for bits in operands if kind(bits) == "nan"]
    if not nans:
        return None
    se, sig = nans[0]
    status = SNAN if any(not (bits & QUIET) for _, bits in nans) else 0
    return (se, sig | QUIET), status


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


def extract_op(op, fmt, mode, src):
    """Extract normalized exponent (FGETEXP) or unrounded significand (FGETMAN)."""
    nan = nan_result((src,))
    if nan is not None:
        return nan
    if kind(src) == "inf":
        return DEFAULT_NAN, OPERR
    if not src[1]:
        return (src[0] & NEG, 0), 0
    value = rational(src)
    exp = log2_floor(abs(value))
    if op == FGETEXP:
        rounded, status = binary_round(Fraction(exp), fmt, mode)
        return ext_bits(rounded, exp < 0, fmt[1]), status
    # FGETMAN is not rounded: keep the normalized extended significand and clear EXC.
    return ext_bits(value / power(exp), negative(src), EXT[1]), 0


def scale_op(fmt, mode, dst, src):
    """Scale by truncated source; magnitude 2^14 or more forces overflow or underflow."""
    nan = nan_result((dst, src))
    if nan is not None:
        return nan
    if kind(src) == "inf":
        return DEFAULT_NAN, OPERR
    if kind(dst) == "inf":
        return (dst[0], 0), 0
    if not dst[1]:
        return (dst[0] & NEG, 0), 0
    src_val = rational(src)
    dst_neg = negative(dst)
    fraction, lower, upper = fmt
    if src_val >= 16384:
        synthetic = power(upper + 1) * (-1 if dst_neg else 1)
        rounded, status = binary_round(synthetic, fmt, mode)
        return ext_bits(rounded, dst_neg), status
    if src_val <= -16384:
        synthetic = power(lower - fraction - 2) * (-1 if dst_neg else 1)
        rounded, status = binary_round(synthetic, fmt, mode)
        return ext_bits(rounded, dst_neg), status
    scale = int(src_val)
    exact = rational(dst) * power(scale)
    rounded, status = binary_round(exact, fmt, mode)
    return ext_bits(rounded, dst_neg), status


def remainder_op(op, fmt, mode, dst, src):
    """Compute truncated (FMOD) or nearest-even (FREM) remainder and quotient byte."""
    # Invalid and NaN operations clear the FPSR quotient byte to zero.
    nan = nan_result((dst, src))
    if nan is not None:
        return nan[0], nan[1], 0
    if kind(dst) == "inf" or (kind(src) == "finite" and not src[1]):
        return DEFAULT_NAN, OPERR, 0
    qsign = 0x80 if (negative(dst) != negative(src)) else 0
    if not dst[1]:
        return (dst[0] & NEG, 0), 0, qsign
    if kind(src) == "inf":
        rem = rational(dst)
        quotient = 0
    else:
        a, b = rational(dst), rational(src)
        q = a / b
        quotient = int(q) if op == FMOD else round(q)
        rem = a if quotient == 0 else (q - quotient) * b
    qbyte = qsign | (abs(quotient) & 0x7F)
    sign = negative(dst) if not rem else (rem < 0)
    rounded, status = binary_round(rem, fmt, mode)
    return ext_bits(rounded, sign), status, qbyte


def vector(name, op, precision, mode, dst, src, alias=False):
    eff_src = dst if alias else src
    quotient = SEED_QUOTIENT
    if op in (FINT, FINTRZ):
        result, status = round_integer(eff_src, 1 if op == FINTRZ else mode)
    elif op in (FSGLMUL, FSGLDIV):
        result, status = single_arithmetic(MUL if op == FSGLMUL else DIV, dst, eff_src, mode)
    elif op in (FGETEXP, FGETMAN):
        result, status = extract_op(op, FORMATS[precision], mode, eff_src)
    elif op == FSCALE:
        result, status = scale_op(FORMATS[precision], mode, dst, eff_src)
    else:
        result, status, quotient = remainder_op(op, FORMATS[precision], mode, dst, eff_src)
    fpcr = (precision << 6) | (mode << 4)
    extension = 0x80 | op | (0x0400 if alias else 0)
    fpsr = (quotient << 16) | condition(result) | status
    return name, fpcr, extension, *dst, *src, *result, fpsr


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


def extract_cases():
    largest = power(EXT[2] + 1) - power(EXT[2] - EXT[0])
    magnitudes = (
        power(-16383), power(-1074), power(-1022), power(-149), power(-126),
        Fraction(3, 4), Fraction(1), 1 + power(-63), 1 + power(-53),
        1 + 3 * power(-53), 1 + power(-24), 1 + 3 * power(-24),
        2 - power(-24), 2 - power(-53), 2 - power(-63), Fraction(2),
        Fraction(3), power(16383), largest,
    )
    denorms = (
        (0, 1), (NEG, 3), (0, 1 << 62), (0, (1 << 63) - 1), (NEG, (1 << 63) - 1),
    )
    unnormals = (
        (0x3FFF, 0), (NEG | 0x3FFF, 0), (0x4000, INTEGER // 2),
        (NEG | 0x4000, INTEGER // 2), (0x4001, 1 << 61), (0x0001, 1), (0x4005, 3),
        (0x7FFE, 1), (NEG | 0x7FFE, 1),
    )
    sources = (
        SPECIALS + denorms + unnormals
        + tuple(ext_bits(sign * Fraction(x)) for x in magnitudes for sign in (-1, 1))
    )
    for precision in range(3):
        for mode in range(4):
            for i, src in enumerate(sources):
                for op in (FGETEXP, FGETMAN):
                    tag = f"extract-{op:02x}-{precision}-{mode}-{i}"
                    yield vector(tag, op, precision, mode, SPECIALS[6], src)
    alias_ops = (
        ext_bits(Fraction(-3, 2) - power(-24)), ext_bits(Fraction(1)),
        (0, 1), (NEG, 0), (INF, 0), SPECIALS[4], SPECIALS[7],
    )
    for i, operand in enumerate(alias_ops):
        for op in (FGETEXP, FGETMAN):
            yield vector(f"alias-{op:02x}-{i}", op, i % 3, i % 4, operand, SPECIALS[6], True)


def scale_cases():
    largest = power(EXT[2] + 1) - power(EXT[2] - EXT[0])
    special_ops = SPECIALS + (
        (0x3FFF, INTEGER), (NEG | 0x4000, INTEGER + 7),
        (0x400D, INTEGER), (NEG | 0x400D, INTEGER),
        (INF, INTEGER | QUIET | 0x111), (NEG | INF, 0x222),
        (0x3FFF, 0), (NEG | 0x3FFF, 0),
    )
    for i, dst in enumerate(special_ops):
        for j, src in enumerate(special_ops):
            yield vector(f"scale-spec-{i}-{j}", FSCALE, (i + j) % 3, (i + 2 * j) % 4, dst, src)

    cutoffs = (
        ((0x0000, INTEGER), (0x400C, 0xFFFC000000000000)),  # 2^-16383, +16383
        ((0x0000, INTEGER), (0x400C, 0xFFFE000000000000)),  # 2^-16383, +16383.5
        ((0x0000, INTEGER), (0x400C, 0xFFFFFFFFFFFFFFFF)),  # 2^-16383, 16384 - 2^-50
        ((0x0000, INTEGER), (0x400D, INTEGER)),             # 2^-16383, +16384
        ((0x0000, INTEGER), (0x400D, 0x8002000000000000)),  # 2^-16383, +16384.5
        ((0x0000, INTEGER), ext_bits(power(100))),          # 2^-16383, +2^100
        ((0x0000, INTEGER), (0x400D, INTEGER // 2)),        # unnormal +8192 (< cutoff)
        ((0x0000, INTEGER), (0x400E, INTEGER // 2)),        # unnormal +16384 (at cutoff)
        ((0x7FFE, INTEGER), (NEG | 0x400C, 0xFFFC000000000000)),
        ((0x7FFE, INTEGER), (NEG | 0x400C, 0xFFFE000000000000)),
        ((0x7FFE, INTEGER), (NEG | 0x400C, 0xFFFFFFFFFFFFFFFF)),
        ((0x7FFE, INTEGER), (NEG | 0x400D, INTEGER)),
        ((0x7FFE, INTEGER), (NEG | 0x400D, 0x8002000000000000)),
        ((0x7FFE, INTEGER), ext_bits(-power(100))),
        ((0x0000, 1), ext_bits(Fraction(63))),
        ((0x0000, 1), ext_bits(Fraction(16383))),
        ((0x0000, 1), (0x400D, INTEGER)),
    )
    for precision in range(3):
        for mode in range(4):
            for i, (dst, src) in enumerate(cutoffs):
                for neg in (0, NEG):
                    d = (dst[0] ^ neg, dst[1])
                    yield vector(f"scale-cut-{precision}-{mode}-{i}-{int(bool(neg))}",
                                 FSCALE, precision, mode, d, src)

    pairs = (
        (3, Fraction(-7, 4)), (3, Fraction(-3, 2)), (3, Fraction(-3, 4)),
        (3, Fraction(-1, 2)), (3, -power(-16446)), (3, power(-16446)),
        (3, Fraction(1, 2)), (3, Fraction(3, 4)), (3, Fraction(7, 4)),
        (power(-16383), -1), (power(-16383), -63), (power(-16383), -64),
        (power(-16446), 0), (power(-16446), 1), (power(-16446), 62),
        (power(-16446), 63), (power(-16446), 64), (power(-16446), -1),
        (3 * power(-16446), -1), (power(16383), 1), (largest, 0),
        (power(127), 1), (power(127), 0), (power(127) * (2 - power(-24)), 0),
        (power(-126), -1), (power(-126), -23), (power(-126), -24),
        (power(-126) - power(-150), 0), (3 * power(-149), -1),
        (power(1023), 1), (power(1023) * (2 - power(-53)), 0),
        (power(-1022), -1), (power(-1022), -52), (power(-1022), -53),
        (power(-1022) - power(-1075), 0), (3 * power(-1074), -1),
        (1 + power(-24), Fraction(-1, 2)), (1 + 3 * power(-24), 0),
        (2 - power(-24), Fraction(7, 8)), (1 + power(-53), Fraction(-1, 4)),
        (1 + power(-63), 0),
    )
    for precision in range(3):
        for mode in range(4):
            for i, (a, b) in enumerate(pairs):
                for sign in (-1, 1):
                    dst, src = ext_bits(sign * Fraction(a)), ext_bits(Fraction(b))
                    yield vector(f"scale-edge-{precision}-{mode}-{i}-{sign}",
                                 FSCALE, precision, mode, dst, src)

    unnorm_pairs = (
        ((NEG | 0x4000, INTEGER // 2), ext_bits(Fraction(1))),
        ((NEG | 0x4000, INTEGER // 2), ext_bits(Fraction(-1))),
        ((NEG | 0x4000, INTEGER // 2), (0x4000, INTEGER // 2)),
        ((0x0001, 1), (0, 0)),
        ((0x0001, 1), ext_bits(Fraction(1))),
        ((0x0001, 1), ext_bits(Fraction(62))),
        ((0x3FFF, INTEGER), (0, 1)),
        ((0x3FFF, INTEGER), (NEG, 1)),
    )
    for i, (dst, src) in enumerate(unnorm_pairs):
        yield vector(f"scale-unnorm-{i}", FSCALE, i % 3, i % 4, dst, src)

    alias_ops = (
        ext_bits(Fraction(7, 2)), ext_bits(Fraction(-5, 2)), (0, 0), (NEG, 0),
        (0x400D, INTEGER), (NEG | 0x400D, INTEGER), (0, 1), SPECIALS[7],
    )
    for i, operand in enumerate(alias_ops):
        yield vector(f"alias-26-{i}", FSCALE, i % 3, i % 4, operand, SPECIALS[6], True)


def remainder_special_cases():
    special_ops = SPECIALS + (
        (0x3FFF, INTEGER), (NEG | 0x4000, INTEGER), (0x40C7, INTEGER),
        (0, 1), (NEG | 0x4000, INTEGER // 2), (0x3FFF, 0),
    )
    for i, dst in enumerate(special_ops):
        for j, src in enumerate(special_ops):
            for op in (FMOD, FREM):
                prec = 1 if (dst == (0x40C7, INTEGER) or j % 3 == 1) else 0
                yield vector(f"rem-spec-{op:02x}-{i}-{j}", op, prec, (i + j) % 4, dst, src)


def remainder_edge_cases():
    # Quotient-byte, destination-rounding and range boundaries across all modes.
    edge_pairs = (
        ((NEG | 0x3FFF, 0x8000008000000000), (0x4001, INTEGER)),  # Single tie / +4
        ((NEG | 0x3FFF, 0x8000000000000400), (0x4001, INTEGER)),  # Double tie / +4
        ((0, 3), (0, 2)),                                         # 3u / 2u exact tiny
        ((0x40C7, INTEGER), (0x40C9, INTEGER)),                   # 2^200 / 2^202
        ((0x40C7, INTEGER), (NEG | INF, 0)),                      # 2^200 / -Inf
        ((0x44AF, INTEGER), (0x44B1, INTEGER)),                   # 2^1200 / 2^1202
        ((0x44AF, INTEGER), (NEG | INF, 0)),                      # 2^1200 / -Inf
        ((0x3FFF, INTEGER), (NEG | 0x4000, INTEGER)),             # +1 / -2 -> q=80
        ((NEG, 0), (NEG | INF, 0)),                               # -0 / -Inf -> q=00
        ((NEG | 0x4007, INTEGER), (0x4000, INTEGER)),             # -256 / +2 -> q=80
        ((0x3FFF, INTEGER), (NEG, 0)),                            # +1 / -0 -> OPERR
        ((0x3FFF, INTEGER), (NEG | INF, QUIET | 0x42)),           # +1 / qNaN
        ((0x3FFF, INTEGER), (NEG | INF, 0x42)),                   # +1 / sNaN
    )
    for precision in range(3):
        for mode in range(4):
            for i, (dst, src) in enumerate(edge_pairs):
                for op in (FMOD, FREM):
                    yield vector(f"rem-edge-{op:02x}-{precision}-{mode}-{i}",
                                 op, precision, mode, dst, src)


def remainder_pair_cases():
    # Exact ties, quotient-byte sign/wraparound, wide exponent spans, tiny remainders.
    largest = power(EXT[2] + 1) - power(EXT[2] - EXT[0])
    pairs = (
        (1, 2), (3, 2), (5, 2), (7, 2),
        (1 + power(-63), 2), (1 - power(-63), 2),
        (3 - power(-62), 2), (3 + power(-62), 2),
        (2, 2), (4, 2), (254, 2), (255, 2), (256, 2), (257, 2), (258, 2), (259, 2),
        (3, Fraction(3, 2)), (power(63) + 1, 2), (power(100) + 3 * power(37), 7),
        (power(16383), 3), (power(16383), 3 * power(-16446)),
        (largest, power(-16446)), (largest, 3 * power(-16446)),
        (power(16383), power(16383) - power(16320)),
        (5 * power(-16446), 2 * power(-16446)),
        (power(-16383), 3 * power(-16446)),
        (power(-126) + power(-149), power(-126)),
        (power(-126) + power(-150), power(-126)),
        (power(-126) - power(-150), power(-125)),
        (power(-1022) + power(-1075), power(-1022)),
        (power(-1022) - power(-1075), power(-1021)),
        (3 * ((1 << 60) + 1), 2 * ((1 << 60) + 1)),
        (5 * ((1 << 60) + 1), 2 * ((1 << 60) + 1)),
        (7 * ((1 << 60) + 1), 2 * ((1 << 60) + 1)),
    )
    for i, (a, b) in enumerate(pairs):
        for sa in (1, -1):
            for sb in (1, -1):
                dst, src = ext_bits(sa * Fraction(a)), ext_bits(sb * Fraction(b))
                for precision in range(3):
                    mode = (i + precision + (sa < 0) + 2 * (sb < 0)) % 4
                    for op in (FMOD, FREM):
                        tag = f"rem-{op:02x}-{i}-{int(sa < 0)}{int(sb < 0)}-{precision}"
                        yield vector(tag, op, precision, mode, dst, src)


def remainder_carry_cases():
    # 64-bit carry-out and exact half-divisor boundary pairs for FMOD/FREM.
    carry_pairs = (
        ((0x403E, 0xFFFFFFFFFFFFFFFF), (0x403E, 0x8000000000000001)),
        ((0x3FFF, 0xFFFFFFFFFFFFFFFF), (0x4000, 0xFFFFFFFFFFFFFFFF)),
        ((0x3FFF, 0xFFFFFFFFFFFFFFFF), (0x4000, 0xFFFFFFFFFFFFFFFE)),
        ((0x3FFF, 0xFFFFFFFFFFFFFFFE), (0x4000, 0xFFFFFFFFFFFFFFFF)),
        ((0x3FFF, 0x8000000000000001), (0x3FFF, 0xFFFFFFFFFFFFFFFF)),
        ((0x3FFF, 0x8000000000000000), (0x3FFF, 0xFFFFFFFFFFFFFFFF)),
        ((0x3FFE, 0xFFFFFFFFFFFFFFFE), (0x3FFF, 0xFFFFFFFFFFFFFFFF)),
        ((0x4001, 0xC000000000000000), (0x4000, 0xFFFFFFFFFFFFFFFF)),
        ((0x4001, 0xBFFFFFFFFFFFFFFF), (0x4000, 0xFFFFFFFFFFFFFFFF)),
    )
    for i, (dst, src) in enumerate(carry_pairs):
        for sa in (0, NEG):
            for sb in (0, NEG):
                d, s = (dst[0] ^ sa, dst[1]), (src[0] ^ sb, src[1])
                for op in (FMOD, FREM):
                    tag = f"rem-c-{op:02x}-{i}-{int(bool(sa))}{int(bool(sb))}"
                    yield vector(tag, op, 0, (i + int(bool(sa))) % 4, d, s)


def remainder_mode_cases():
    # Verify all 4 rounding modes on exact-zero remainder and tie cases.
    for i, (a, b) in enumerate(((4, 2), (5, 2), (7, 2), (255, 2), (256, 2))):
        for sa in (1, -1):
            for sb in (1, -1):
                dst, src = ext_bits(sa * Fraction(a)), ext_bits(sb * Fraction(b))
                for mode in range(4):
                    for op in (FMOD, FREM):
                        tag = f"rem-m-{op:02x}-{i}-{int(sa < 0)}{int(sb < 0)}-{mode}"
                        yield vector(tag, op, 0, mode, dst, src)


def remainder_alias_cases():
    alias_ops = (
        ext_bits(Fraction(3)), ext_bits(Fraction(-3)), (0, 0), (NEG, 0),
        (INF, 0), SPECIALS[4], SPECIALS[7], (0, 1),
    )
    for i, operand in enumerate(alias_ops):
        for op in (FMOD, FREM):
            yield vector(f"alias-{op:02x}-{i}", op, i % 3, i % 4, operand, SPECIALS[6], True)


def extra_random_cases():
    rng = random.Random(680413)  # nosec B311 - fixed seed for reproducible test vectors
    for i in range(256):
        kind_pick = i % 8
        if kind_pick == 0:
            src = rng.choice((0, NEG)), rng.randrange(1, INTEGER)
        elif kind_pick == 1:
            src = rng.randrange(1, 0x7FFF) | rng.choice((0, NEG)), rng.randrange(1, INTEGER)
        else:
            exp = rng.randrange(-16383, 16384)
            src = (exp + 16383) | rng.choice((0, NEG)), INTEGER | rng.getrandbits(63)
        for op in (FGETEXP, FGETMAN):
            yield vector(f"sample-{op:02x}-{i}", op, rng.randrange(3), rng.randrange(4),
                         SPECIALS[6], src)

    for i in range(256):
        prec = rng.randrange(3)
        mode = rng.randrange(4)
        _, lower, upper = FORMATS[prec]
        if i % 4 == 0:
            de = rng.randrange(max(-16383, lower - 70), min(16384, upper + 5))
            se = rng.randrange(-4, 15)
        elif i % 4 == 1:
            de = rng.choice((-16383, -16382, -1022, -126, 0, 127, 1023, 16382, 16383))
            se = rng.choice((13, 14, 15))
        elif i % 4 == 2:
            de = -16383
            se = rng.randrange(-64, 15)
            dst = rng.choice((0, NEG)), rng.randrange(1, 1 << 64)
            src = (se + 16383) | rng.choice((0, NEG)), INTEGER | rng.getrandbits(63)
            yield vector(f"sample-26-{i}", FSCALE, prec, mode, dst, src)
            continue
        else:
            de = rng.randrange(-16383, 16384)
            se = rng.randrange(-20, 16)
        dst = (de + 16383) | rng.choice((0, NEG)), INTEGER | rng.getrandbits(63)
        src = (se + 16383) | rng.choice((0, NEG)), INTEGER | rng.getrandbits(63)
        yield vector(f"sample-26-{i}", FSCALE, prec, mode, dst, src)

    for i in range(256):
        prec = rng.randrange(3)
        mode = rng.randrange(4)
        if i % 4 == 0:
            be = rng.randrange(-1000, 1000)
            ae = min(16383, max(-16383, be + rng.randrange(-4, 16)))
        elif i % 4 == 1:
            be = rng.randrange(-1000, 1000)
            ae = min(16383, max(-16383, be + rng.randrange(16, 150)))
        elif i % 4 == 2:
            be = rng.randrange(-16383, -1000)
            ae = rng.randrange(1000, 16384)
        else:
            dst = rng.choice((0, NEG)), rng.randrange(1, 1 << 64)
            src = rng.choice((0, NEG)), rng.randrange(1, 1 << 64)
            for op in (FMOD, FREM):
                yield vector(f"sample-{op:02x}-{i}", op, prec, mode, dst, src)
            continue
        dst = (ae + 16383) | rng.choice((0, NEG)), INTEGER | rng.getrandbits(63)
        src = (be + 16383) | rng.choice((0, NEG)), INTEGER | rng.getrandbits(63)
        for op in (FMOD, FREM):
            yield vector(f"sample-{op:02x}-{i}", op, prec, mode, dst, src)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--write-vectors", required=True, type=argparse.FileType("w"))
    args = parser.parse_args()
    with args.write_vectors as output:
        for cases in (integer_cases, single_cases, random_cases,
                      extract_cases, scale_cases, remainder_special_cases,
                      remainder_edge_cases, remainder_pair_cases,
                      remainder_carry_cases, remainder_mode_cases,
                      remainder_alias_cases, extra_random_cases):
            for name, *fields in cases():
                assert len(name) <= 63 and name.isascii(), name
                print(name, *(f"{value:x}" for value in fields), file=output)


if __name__ == "__main__":
    main()
