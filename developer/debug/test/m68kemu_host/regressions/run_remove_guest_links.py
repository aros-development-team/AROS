#!/usr/bin/env python3
"""Run the production exec list thunks on small ordinary lists: Remove unlinks a node where the program linked it."""
# Copyright (C) 2026, The AROS Development Team. All rights reserved.
# The list functions and thunks come verbatim from m68kemu_thunks.c and the memory accessors from m68kemu_intern.h;
# exec, the shadow table and the CPU registers are fixture doubles.
import argparse
import importlib.util
import os
from pathlib import Path
import re
import shlex
import subprocess  # nosec B404 - the developer explicitly selects a compiler
import tempfile

THUNK_NAMES = ('ml_addhead', 'ml_addtail', 'ml_remove', 'ml_slot_ok', 'ml_guest_linked', 'thunk_exec_Insert_m',
               'thunk_exec_AddHead_m', 'thunk_exec_AddTail_m', 'thunk_exec_Remove_m')
ACCESSOR_NAMES = ('m68k_read32', 'm68k_write_allowed', 'm68k_write32')


def run(args, output):
    here = Path(__file__).resolve().parent
    spec = importlib.util.spec_from_file_location('openlibrary_test_functions', here / 'run_openlibrary_versions.py')
    helper = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(helper)
    thunks = (args.source_root / 'rom/m68kemu/m68kemu_thunks.c').read_text()
    intern = (args.source_root / 'rom/m68kemu/m68kemu_intern.h').read_text()
    native = re.search(r'(?m)^#define ML_NATIVE\(a\) .*$', thunks)
    if not native:
        raise ValueError('ML_NATIVE not found')
    parts = [helper.extract_function(intern, n, 'm68kemu_intern.h') for n in ACCESSOR_NAMES]
    parts.append(native[0] + '\n')
    parts += [helper.extract_function(thunks, n) for n in THUNK_NAMES]
    output.mkdir(parents=True, exist_ok=True)
    (output / 'remove_guest_links.inc').write_text(''.join(parts))
    if args.prepare_only:
        return
    sanitizer = ['-fsanitize=address,undefined', '-fno-sanitize-recover=all'] if args.sanitize else []
    command = shlex.split(args.cc) + ['-std=c99', '-Wall', '-Wextra', '-Werror', '-Wno-unused-function', '-Wno-unused-parameter', '-g', '-O1',
                                       '-I' + str(output), str(here / 'test_remove_guest_links.c'), '-o', str(output / 'test_remove_guest_links')] + sanitizer
    subprocess.run(command, check=True)  # nosec B603 - developer-selected compiler argv
    env = os.environ.copy()
    env.setdefault('ASAN_OPTIONS', 'detect_leaks=0')
    subprocess.run([str(output / 'test_remove_guest_links')], check=True, env=env)  # nosec B603 - binary built above


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--source-root', type=Path, default=Path(__file__).resolve().parents[5])
    parser.add_argument('--build-dir', type=Path)
    parser.add_argument('--cc', default=os.environ.get('CC', 'cc'))
    parser.add_argument('--sanitize', action='store_true')
    parser.add_argument('--prepare-only', action='store_true')
    args = parser.parse_args()
    if args.build_dir:
        run(args, args.build_dir.resolve())
    else:
        with tempfile.TemporaryDirectory(prefix='m68kemu-remove-guest-links-') as path:
            run(args, Path(path))


if __name__ == '__main__':
    main()
