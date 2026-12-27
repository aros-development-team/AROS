#!/usr/bin/env python3
"""Exercise the actual Exec FindName and OpenLibrary thunks in a host fixture."""
# Copyright (C) 2026, The AROS Development Team. All rights reserved.
# Author: Michele Dipace (@kaffeine1)

import argparse
import os
from pathlib import Path
import re
import shlex
import shutil
import subprocess  # nosec B404 - this developer test runs a selected compiler
import tempfile

from run_execbase_private import extract_function


def prepare(source, output):
    emu = source / 'rom/m68kemu'
    header, thunks = emu / 'm68kemu_intern.h', emu / 'm68kemu_thunks.c'
    output.mkdir(parents=True, exist_ok=True)
    shutil.copyfile(emu / 'm68kemu_offsets.h', output / 'm68kemu_offsets.h')

    nodes = (source / 'compiler/include/exec/nodes.h').read_text(encoding='latin1')
    kinds = [re.search(rf'^#define[ \t]+{name}[ \t]+\d+\b', nodes, re.M)[0]
             for name in ('NT_DEVICE', 'NT_LIBRARY')]
    native_list = re.search(r'^#define ML_NATIVE\(a\)[^\n]*', thunks.read_text(), re.M)[0]
    (output / 'constants.inc').write_text('\n'.join([*kinds, native_list]) + '\n')
    (output / 'accessors.inc').write_text(''.join(
        extract_function(header, name) for name in (
            'm68k_to_host', 'm68k_in_mem', 'm68k_read16', 'm68k_read32')))
    (output / 'thunks.inc').write_text(''.join(
        extract_function(thunks, name) for name in (
            'thunk_exec_FindName', 'open_library', 'thunk_exec_OpenLibrary',
            'thunk_exec_OldOpenLibrary')))


def run(args, output):
    prepare(args.source_root, output)
    if args.prepare_only:
        return 0
    directory = Path(__file__).resolve().parent
    binary = output / 'test_findname_m68klibs'
    command = shlex.split(args.cc) + [
        '-std=c99', '-Wall', '-Wextra', '-Werror', '-O1', '-g',
        '-I' + str(output), '-I' + str(directory.parent / 'stubs'),
        str(directory / 'test_findname_m68klibs.c'), '-o', str(binary),
    ]
    if args.sanitize:
        command += ['-fsanitize=address,undefined', '-fno-sanitize-recover=all']
    subprocess.run(command, check=True)  # nosec B603 - explicit compiler argument list
    env = os.environ.copy()
    env.setdefault('ASAN_OPTIONS', 'detect_leaks=0')
    return subprocess.run([str(binary)], env=env).returncode  # nosec B603


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--source-root', type=Path, default=Path(__file__).resolve().parents[5])
    parser.add_argument('--build-dir', type=Path)
    parser.add_argument('--cc', default=os.environ.get('CC', 'cc'))
    parser.add_argument('--sanitize', action='store_true')
    parser.add_argument('--prepare-only', action='store_true',
                        help='write the extracted includes without compiling or running')
    args = parser.parse_args()
    if args.prepare_only and not args.build_dir:
        parser.error('--prepare-only requires --build-dir')
    if args.build_dir:
        return run(args, args.build_dir.resolve())
    with tempfile.TemporaryDirectory(prefix='m68kemu-findname-m68klibs-') as path:
        return run(args, Path(path))


if __name__ == '__main__':
    raise SystemExit(main())
