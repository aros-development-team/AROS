#!/usr/bin/env python3
# Copyright (C) 2026, The AROS Development Team. All rights reserved.
# Author: Michele Dipace (@kaffeine1)

"""Generate vectors from the Motorola M68000 PRM FP predicate equations."""

import argparse
from itertools import product


def predicates(n, z, unordered):
    ordered = not unordered
    return (
        False,                                      # F
        z,                                          # EQ
        ordered and not n and not z,                # OGT
        z or (ordered and not n),                    # OGE
        ordered and n and not z,                    # OLT
        z or (ordered and n),                        # OLE
        ordered and not z,                          # OGL
        ordered,                                    # OR
        unordered,                                  # UN
        unordered or z,                             # UEQ
        unordered or (not n and not z),              # UGT
        unordered or z or not n,                    # UGE
        unordered or (n and not z),                  # ULT
        unordered or z or n,                        # ULE
        not z,                                      # NE
        True,                                       # T
    )


def write_vectors(stream):
    for cc, enable in product(range(16), (False, True)):
        fpsr = cc << 24 | 0x005D4628
        fpcr = 0x8000 if enable else 0
        unordered = bool(cc & 1)
        truth = predicates(bool(cc & 8), bool(cc & 4), unordered)
        for predicate, take in enumerate(truth + truth):
            bsun = predicate >= 16 and unordered
            decline = bsun and enable
            result = fpsr | (0x8080 if bsun and not decline else 0)
            print(f"{predicate:x} {fpsr:08x} {fpcr:x} {int(take)} "
                  f"{result:08x} {int(decline)}", file=stream)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--write-vectors", type=argparse.FileType("w"), required=True)
    args = parser.parse_args()
    with args.write_vectors as stream:
        write_vectors(stream)


if __name__ == "__main__":
    main()
