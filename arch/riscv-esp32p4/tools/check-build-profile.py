#!/usr/bin/env python3
"""Pin an out-of-tree P4 build to one board; reject stale reuse."""
import argparse
import json
import os
import re
import tempfile
from pathlib import Path

DEFAULT_FLASH_MIB = 16
SUPPORTED_FLASH_MIB = (8, 16, 32)


def check(build, board, layout, flash_mib=DEFAULT_FLASH_MIB):
    if flash_mib not in SUPPORTED_FLASH_MIB:
        raise ValueError("unsupported flash capacity: choose 8, 16, or 32 MiB")
    if layout == "factory" and flash_mib != DEFAULT_FLASH_MIB:
        raise ValueError("factory layout requires the 16 MiB flash default")
    identity = {"board": board, "flash_mib": flash_mib}
    if layout != "factory":
        identity["flash_layout"] = layout
    marker = build / "config/esp32p4-build-profile.json"
    if marker.exists():
        stored_identity = json.loads(marker.read_text())
        # Older profiles omitted flash_mib and therefore always meant the
        # historical 16 MiB default. Preserve those build trees at 16 MiB.
        if isinstance(stored_identity, dict):
            stored_identity.setdefault("flash_mib", DEFAULT_FLASH_MIB)
        if stored_identity != identity:
            raise ValueError("board or flash layout changed: use a separate build directory")
        return
    marker.parent.mkdir(parents=True, exist_ok=True)
    descriptor, temporary = tempfile.mkstemp(prefix=".p4-profile-", dir=marker.parent)
    try:
        with os.fdopen(descriptor, "w") as output:
            json.dump(identity, output, sort_keys=True)
            output.write("\n")
        try:
            # Publish complete contents exclusively, even with parallel makes.
            os.link(temporary, marker)
        except FileExistsError:
            if json.loads(marker.read_text()) != identity:
                raise ValueError("concurrent build profile mismatch")
    finally:
        os.unlink(temporary)


def board_name(value):
    if not re.fullmatch(r"[a-z0-9][a-z0-9_-]*", value):
        raise argparse.ArgumentTypeError("invalid board identifier")
    return value


def main(argv=None):
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("build", type=Path)
    # Supported-board admission belongs to board.mk, not a second registry.
    parser.add_argument("board", type=board_name)
    parser.add_argument("layout", nargs="?", default="factory", choices=("factory", "ab"))
    parser.add_argument("--flash-mib", type=int, choices=SUPPORTED_FLASH_MIB,
                        default=DEFAULT_FLASH_MIB,
                        help="physical flash capacity in MiB (default: 16)")
    args = parser.parse_args(argv)
    try:
        check(args.build, args.board, args.layout, args.flash_mib)
    except (OSError, ValueError) as exc:
        parser.exit(1, f"P4 build profile rejected: {exc}\n")
    print("OK")


if __name__ == "__main__":
    main()
