#!/usr/bin/env python3
# Copyright (C) 2026, The AROS Development Team. All rights reserved.
# Author: Michele Dipace (@kaffeine1)

"""Generate FMOVEM.X memory images independently of the translator."""

import argparse
import struct
from pathlib import Path


DATA = 0x1801
FP_IMAGE = (
    (0x0000, 0),
    (0x8000, 0),
    (0x3FFF, 0x81FEDCBA76543210),
    (0x7FFF, 0),
    (0xFFFF, 0xC56789AB12345678),
    (0x7FFF, 0x8123456712345678),
    (0x0000, 0x0010020408102040),
    (0xC123, 0xBEEF00FF00001234),
)
MEMORY_IMAGE = tuple(
    (exponent ^ 0x8000, significand ^ 0x1234567890ABCDEF)
    for exponent, significand in reversed(FP_IMAGE)
)


def pack_extended(values, padding=0):
    return b"".join(struct.pack(">HHQ", exponent, padding, significand)
                    for exponent, significand in values)


def vectors():
    # An always addresses A2.
    forms = (
        (0xF222, 0xE000, (), True, "pre"),
        (0xF212, 0xF000, (), True, "control"),
        (0xF22A, 0xF000, (0xFFFA,), True, "displacement"),
        (0xF21A, 0xD000, (), False, "post"),
        (0xF212, 0xD000, (), False, "control"),
        (0xF238, 0xD000, (DATA,), False, "absolute"),
    )
    for opcode, command, ea_words, store, form in forms:
        for dynamic in (False, True):
            for mask in range(256):
                # Lay out selected registers at ascending memory addresses.
                # Predecrement reverses the association of mask bits to FPn.
                fp_numbers = range(8)
                bits = f"{mask:08b}"
                if form == "pre":
                    bits = bits[::-1]
                selected = [fp for fp, bit in zip(fp_numbers, bits) if bit == "1"]
                extent = len(pack_extended([FP_IMAGE[fp] for fp in selected]))
                old_a = DATA + (extent if form == "pre" else
                                6 if form == "displacement" else 0)
                new_a = DATA if form == "pre" else old_a + (extent if form == "post" else 0)
                dn = mask % 8
                d_value = 0xDEADBE00 | mask
                extension = command | (0x0800 | dn << 4 if dynamic else mask)
                old_ram = bytes([0xA5]) * 96
                new_ram = old_ram
                new_fp = list(FP_IMAGE)
                if store:
                    new_ram = pack_extended([FP_IMAGE[fp] for fp in selected]) + old_ram[extent:]
                else:
                    old_ram = pack_extended(MEMORY_IMAGE, 0xDEAD)
                    new_ram = old_ram
                    for fp, value in zip(selected, MEMORY_IMAGE):
                        new_fp[fp] = value
                yield (f"{opcode:04x} {extension:04x} {len(ea_words) + 2} "
                       f"{(ea_words or (0,))[0]:04x} {dn} {d_value:08x} "
                       f"{old_a:08x} {new_a:08x} {old_ram.hex()} "
                       f"{new_ram.hex()} {pack_extended(new_fp).hex()}")


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--write-vectors", type=Path, required=True)
    args = parser.parse_args()
    with args.write_vectors.open("w", encoding="ascii") as output:
        print(pack_extended(FP_IMAGE).hex(), file=output)
        for vector in vectors():
            print(vector, file=output)


if __name__ == "__main__":
    main()
