#!/usr/bin/env python3
"""Wrap a PKG v1 BSP with its ESP32-P4 image digests."""
import argparse
import hashlib
import struct
from pathlib import Path

HEADER_SIZE = 128


def envelope(core, package, core_limit, bsp_limit):
    if (not 56 <= len(core) <= core_limit or core[0] != 0xe9 or
            struct.unpack_from("<H", core, 12)[0] != 18 or core[23] != 1 or
            core[-32:] != hashlib.sha256(core[:-32]).digest()):
        raise ValueError("invalid or oversized ESP32-P4 image")
    if (not 8 < len(package) <= bsp_limit - HEADER_SIZE or
            package[:4] != b"PKG\x01" or
            struct.unpack_from(">I", package, 4)[0] != len(package)):
        raise ValueError("invalid or oversized PKG v1")
    header = (b"P4ABPKG\x01" + struct.pack("<II", len(core), len(package)) +
              hashlib.sha256(core).digest() + hashlib.sha256(package).digest())
    return header + hashlib.sha256(header).digest() + bytes(16) + package


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("core", type=Path)
    parser.add_argument("package", type=Path)
    parser.add_argument("output", type=Path)
    parser.add_argument("--core-limit", type=lambda value: int(value, 0), required=True)
    parser.add_argument("--bsp-limit", type=lambda value: int(value, 0), required=True)
    args = parser.parse_args()
    try:
        image = envelope(args.core.read_bytes(), args.package.read_bytes(),
                         args.core_limit, args.bsp_limit)
        temporary = args.output.with_name(args.output.name + ".tmp")
        temporary.write_bytes(image)
        temporary.replace(args.output)
    except (OSError, ValueError) as error:
        parser.exit(1, f"BSP image rejected: {error}\n")


if __name__ == "__main__":
    main()
