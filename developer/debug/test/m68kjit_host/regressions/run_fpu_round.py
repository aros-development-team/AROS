#!/usr/bin/env python3
"""Generate exact FMOVE expectations and run them against a selected engine."""
# Copyright (C) 2026, The AROS Development Team. All rights reserved.
# Author: Michele Dipace (@kaffeine1)

import argparse
from fractions import Fraction
from math import ceil, floor
import os
from pathlib import Path
import subprocess  # nosec B404 - invokes the host suite's local Makefile
import tempfile


EXT = (63, -16383, 16383)
SINGLE = (23, -126, 127)
DOUBLE = (52, -1022, 1023)
BINARY = {1: SINGLE, 5: DOUBLE}
SIZES = {0: 4, 1: 4, 4: 2, 5: 8, 6: 1}
INEXACT = 0x0208
UNDERFLOW = 0x0800
OVERFLOW = 0x1040
OPERR = 0x2080
SNAN = 0x4080


def power(exponent):
    return Fraction(2) ** exponent


def log2_floor(value):
    guess = value.numerator.bit_length() - value.denominator.bit_length()
    return guess - (value < power(guess))


def round_units(value, unit, mode):
    scaled = value / unit
    if mode == 0:
        return round(scaled)
    if mode == 1:
        return int(scaled)
    return floor(scaled) if mode == 2 else ceil(scaled)


def binary_round(value, fmt, mode):
    """Round the signed rational in destination units, before bit encoding."""
    fraction, lower, upper = fmt
    if not value:
        return value, 0
    tiny = abs(value) < power(lower)
    exponent = max(lower, log2_floor(abs(value)))
    unit = power(exponent - fraction)
    rounded = round_units(value, unit, mode) * unit
    if abs(rounded) >= power(upper + 1):
        if mode == 0 or mode == (2 if value < 0 else 3):
            return None, OVERFLOW | INEXACT
        largest = power(upper + 1) - power(upper - fraction)
        return (-largest if value < 0 else largest), OVERFLOW | INEXACT
    status = UNDERFLOW if tiny else 0
    if value != rounded:
        status |= INEXACT | (0x20 if tiny else 0)
    return rounded, status


def ext_bits(value, negative=False, minimum=EXT[1]):
    sign = 0x8000 if negative or value is not None and value < 0 else 0
    if value is None:
        return sign | 0x7FFF, 0
    if not value:
        return sign, 0
    exponent = max(minimum, log2_floor(abs(value)))
    sig = abs(value) / power(exponent - 63)
    assert sig.denominator == 1 and sig < 2**64
    return sign | (exponent + 16383), int(sig)


def ieee_bits(value, fmt, negative=False):
    fraction, lower, upper = fmt
    sign = int(negative or value is not None and value < 0)
    sign *= 2 ** (31 if fmt == SINGLE else 63)
    if value is None:
        return sign + (2 * upper + 1) * 2**fraction
    if not value:
        return sign
    exponent = log2_floor(abs(value))
    if exponent < lower:
        return sign + int(abs(value) / power(lower - fraction))
    tail = abs(value) / power(exponent - fraction) - 2**fraction
    return sign + (exponent + upper) * 2**fraction + int(tail)


def integer_round(value, width, mode):
    rounded = round_units(value, Fraction(1), mode)
    lower, upper = -(2 ** (width - 1)), 2 ** (width - 1) - 1
    if not lower <= rounded <= upper:
        return (lower if value < 0 else upper) % 2**width, OPERR
    return rounded % 2**width, INEXACT if rounded != value else 0


def store(name, fmt, fpcr, source, expected, status):
    cc_and_quotient = 0x0A350010  # Start with N/I, quotient 35 and accrued DZ.
    opcode = 0xF218 if SIZES[fmt] == 8 else 0xF200  # (A0)+ or D0
    ea = 0xA6B7C8D9A6B7C8D9 if SIZES[fmt] == 8 else 0xA6B7C8D9
    return (name, fpcr, opcode, 0x6000 | fmt << 10, SIZES[fmt], *source,
            ea, 0, 0, expected, cc_and_quotient | status)


def load(name, fmt, fpcr, source, ea, result, status, operation=0):
    opcode = 0xF218 if fmt == 5 else 0xF200
    extension = (0x4000 | fmt << 10 if fmt is not None else 0) | 0x80 | operation
    se, sig = result
    cc = (se >> 15) * 0x08000000
    if se & 0x7FFF == 0x7FFF:
        cc |= 0x01000000 if sig % 2**63 else 0x02000000
    elif sig == 0:
        cc |= 0x04000000
    return (name, fpcr, opcode, extension, SIZES.get(fmt, 0), *source, ea, se,
            sig, ea, 0x00350010 | cc | status)


def binary_cases():
    for fmt, precision in BINARY.items():
        frac, lower, upper = precision
        step = power(-frac)
        least = power(lower - frac)
        maximum = power(upper + 1) - power(upper - frac)
        values = (
            1 + step / 2 - power(-63), 1 + step / 2, 1 + step / 2 + power(-63),
            1 + 3 * step / 2, 2 - step / 2, maximum, maximum + power(upper - frac - 1),
            power(upper + 1), power(lower), power(lower) - least / 2, least,
            3 * least / 2, least / 2, least / 2 + least * power(-12), power(-16446),
        )
        for index, magnitude in enumerate(values):
            for sign in (1, -1):
                value = sign * magnitude
                source = ext_bits(value)
                for mode in range(4):
                    rounded, status = binary_round(value, precision, mode)
                    name = f"{fmt}-{index}-{sign}-{mode}"
                    options = mode << 4
                    # Use the other FPCR precision to catch accidental pre-rounding.
                    other = 2 if fmt == 1 else 1
                    yield store(f"binary-out-{name}", fmt, options | other << 6, source,
                                ieee_bits(rounded, precision, value < 0), status)
                    fpcr = options | (1 if fmt == 1 else 2) << 6
                    result = ext_bits(rounded, value < 0, lower)
                    yield load(f"fpcr-{name}", None, fpcr, source, 0xCAFEF00D, result, status)
                    operation = 0x40 if fmt == 1 else 0x44
                    yield load(f"forced-{name}", None, options | other << 6, source,
                               0xCAFEF00D, result, status, operation)


def integer_cases():
    for fmt in (6, 4, 0):
        width = SIZES[fmt] * 8
        edge = 2 ** (width - 1)
        values = (Fraction(1, 2), Fraction(3, 2), Fraction(5, 2), Fraction(1, 8),
                  Fraction(1, 2) + power(-60), edge - 1, edge - Fraction(1, 2),
                  edge, edge + Fraction(1, 2), edge + 1, power(100), power(-16446))
        for index, magnitude in enumerate(values):
            for sign in (1, -1):
                value = sign * magnitude
                for mode in range(4):
                    result, status = integer_round(value, width, mode)
                    name = f"integer-out-{fmt}-{index}-{sign}-{mode}"
                    yield store(name, fmt, 0x40 | mode << 4, ext_bits(value), result, status)

        for original in (-edge, -edge + 1, 0, edge - 1):
            # Also check that a byte/word ignores the upper input register bits.
            raw = original % 2**width | (0xD4E5F6A7 >> width) << width
            for precision, target in enumerate((EXT, SINGLE, DOUBLE)):
                for mode in range(4):
                    value, status = binary_round(Fraction(original), target, mode)
                    yield load(f"integer-in-{fmt}-{original}-{precision}-{mode}", fmt,
                               precision << 6 | mode << 4, (0, 0), raw, ext_bits(value), status)


def special_cases():
    for fmt, (frac, lower, upper) in BINARY.items():
        for sign in (0, 1):
            z = (sign << 15, 0)
            inf = (z[0] | 0x7FFF, 0)
            sign_bit = sign << (SIZES[fmt] * 8 - 1)
            inf_bits = sign_bit | (2 * upper + 1) << frac
            for label, src, bits in (("zero", z, sign_bit), ("inf", inf, inf_bits)):
                yield store(f"{label}-out-{fmt}-{sign}", fmt, 0, src, bits, 0)
                yield load(f"{label}-in-{fmt}-{sign}", fmt, 0, z, bits, src, 0)

            quiet_bit = 1 << (frac - 1)
            for label, payload, status in (("qnan", quiet_bit | 0x35, 0), ("snan", 1, SNAN)):
                widened = payload << (63 - frac)
                quiet = (inf[0], widened | 2**62)
                yield load(f"{label}-in-{fmt}-{sign}", fmt, 0, z, inf_bits | payload,
                           quiet, status)
                # Additional payload bits below the narrowing point are discarded.
                yield store(f"{label}-out-{fmt}-{sign}", fmt, 0, (inf[0], widened | 1),
                            inf_bits | quiet_bit | payload, status)
                yield load(f"{label}-reg-{fmt}-{sign}", None, (1 if fmt == 1 else 2) << 6,
                           (inf[0], widened | 1), 0, (quiet[0], quiet[1] | 1), status)

            least = sign_bit | 1
            widened = ext_bits((-1 if sign else 1) * power(lower - frac))
            yield load(f"subnormal-in-{fmt}-{sign}", fmt, 0, z, least, widened, 0)

    yield load("unnormal-reg-single", None, 0x40, (0x4000, 2**62 + 2**38), 0,
               ext_bits(Fraction(1)), INEXACT)
    yield load("extended-denormal-reg", None, 0, (0x8000, 1), 0, (0x8000, 1), UNDERFLOW)
    source = ieee_bits(power(-149), SINGLE)
    yield load("forced-double-from-single", 1, 0xC0, (0, 0), source,
               ext_bits(power(-149)), 0, 0x44)

    for fmt in (6, 4, 0):
        width = SIZES[fmt] * 8
        yield store(f"pos-inf-int-{fmt}", fmt, 0, (0x7FFF, 0), 2**(width - 1) - 1, OPERR)
        yield store(f"neg-inf-int-{fmt}", fmt, 0, (0xFFFF, 0), 2**(width - 1), OPERR)
        payload = 0xD512345600000008
        top = payload >> (64 - width)
        yield store(f"qnan-int-{fmt}", fmt, 0, (0xFFFF, payload), top, OPERR)
        yield store(f"snan-int-{fmt}", fmt, 0, (0x7FFF, payload ^ 2**62), top, SNAN)
        yield store(f"neg-zero-int-{fmt}", fmt, 0, (0x8000, 0), 0, 0)


def write_vectors(path):
    with path.open("w", encoding="ascii") as output:
        for generate in (binary_cases, integer_cases, special_cases):
            for name, *values in generate():
                print(name, *(f"{value:x}" for value in values), file=output)


def run(args, build_dir):
    suite = Path(__file__).resolve().parents[1]
    source = args.source_root.resolve()
    machine = os.uname().machine
    arch = {"arm64": "aarch64", "amd64": "x86_64"}.get(machine, machine)
    command = [
        "make", "-C", str(suite),
        f"BUILD={build_dir}", f"ARCH={arch}",
        f"ENGINE={source / 'workbench/libs/m68kjit'}",
        f"M68KEMU={source / 'rom/m68kemu'}",
        f"BACKEND_DIR={source / 'arch' / (arch + '-all') / 'm68kjit'}",
        "check-fpu-round",
    ]
    if args.prepare_only:
        command.insert(1, "-n")
    return subprocess.run(command, check=False).returncode  # nosec B603


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--source-root", type=Path,
                        default=Path(__file__).resolve().parents[5])
    parser.add_argument("--build-dir", type=Path)
    parser.add_argument("--prepare-only", action="store_true",
                        help="print the make recipes without compiling or running")
    parser.add_argument("--write-vectors", type=Path,
                        help="write the exact reference input for the host fixture")
    args = parser.parse_args()
    if args.write_vectors is not None:
        write_vectors(args.write_vectors)
        return 0
    if args.build_dir is not None:
        build_dir = args.build_dir.resolve()
        if build_dir.exists() and any(build_dir.iterdir()):
            parser.error("--build-dir must be fresh")
        return run(args, build_dir)
    with tempfile.TemporaryDirectory(prefix="m68kjit-round-") as directory:
        return run(args, Path(directory))


if __name__ == "__main__":
    raise SystemExit(main())
