#!/usr/bin/env python3
"""Run the FMOVE fixture against a selected engine source tree."""
# Copyright (C) 2026, The AROS Development Team. All rights reserved.
# Author: Michele Dipace (@kaffeine1)

import argparse
import os
from pathlib import Path
import subprocess  # nosec B404 - invokes the host suite's local Makefile
import tempfile


def run(args, build_dir):
    suite = Path(__file__).resolve().parents[1]
    source = args.source_root.resolve()
    machine = os.uname().machine
    arch = {"arm64": "aarch64", "amd64": "x86_64"}.get(machine, machine)
    backend = source / "arch" / f"{arch}-all" / "m68kjit"
    command = [
        "make", "-C", str(suite),
        f"BUILD={build_dir}", f"ARCH={arch}",
        f"ENGINE={source / 'workbench/libs/m68kjit'}",
        f"M68KEMU={source / 'rom/m68kemu'}",
        f"BACKEND_DIR={backend}",
        "check-fpu-fmove",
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
    args = parser.parse_args()
    if args.build_dir is not None:
        build_dir = args.build_dir.resolve()
        if build_dir.exists() and any(build_dir.iterdir()):
            parser.error("--build-dir must be fresh")
        return run(args, build_dir)
    with tempfile.TemporaryDirectory(prefix="m68kjit-fmove-") as directory:
        return run(args, Path(directory))


if __name__ == "__main__":
    raise SystemExit(main())
