#!/usr/bin/env python3
"""Compile the production math library thunks with a host register fixture."""
# Copyright (C) 2026, The AROS Development Team. All rights reserved.
# Author: Michele Dipace (@kaffeine1)

import argparse
import os
from pathlib import Path
import re
import shlex
import subprocess  # nosec B404 - this developer test runs a selected compiler
import tempfile


def prepare(source, output):
    text = source.read_text(encoding='utf-8')
    # Keep the math helpers, thunks and tables together so their macros and
    # the registered LVOs are the ones from the source under test.
    block = re.search(
        r'^#include "m68kemu_thunks\.h"\n(.*?)'
        r'^const ULONG m68kemu_math_libs_count\b[^;\n]*;',
        text, re.M | re.S,
    )
    if not block:
        raise ValueError(f'{source}: math thunk block not found')
    start = block.start(1)
    line = text.count('\n', 0, start) + 1
    output.mkdir(parents=True, exist_ok=True)
    (output / 'math-under-test.inc').write_text(
        f'#line {line} "m68kemu_math.c"\n' + text[start:block.end()] + '\n',
        encoding='utf-8',
    )


def run(args, output):
    here = Path(__file__).resolve().parent
    rom = args.source_root / 'rom/m68kemu'
    prepare(args.math_source or rom / 'm68kemu_math.c', output)
    if args.prepare_only:
        return 0

    binary = output / 'test_math_order'
    command = shlex.split(args.cc) + [
        '-std=c11', '-O1', '-g', '-Wall', '-Wextra', '-Werror',
        '-I' + str(output), '-I' + str(rom), '-I' + str(here.parent / 'stubs'),
        str(here / 'test_math_order.c'), '-lm', '-o', str(binary),
    ]
    if args.sanitize:
        command.extend(['-fsanitize=address,undefined', '-fno-sanitize-recover=all',
                        '-fno-omit-frame-pointer'])
    subprocess.run(command, check=True)  # nosec B603 - developer-selected compiler argv
    env = os.environ.copy()
    env.setdefault('ASAN_OPTIONS', 'detect_leaks=0')
    return subprocess.run([str(binary)], env=env).returncode  # nosec B603


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--source-root', type=Path, default=Path(__file__).resolve().parents[5])
    parser.add_argument('--math-source', type=Path, help='test an alternate m68kemu_math.c')
    parser.add_argument('--build-dir', type=Path)
    parser.add_argument('--cc', default=os.environ.get('CC', 'cc'))
    parser.add_argument('--prepare-only', action='store_true')
    parser.add_argument('--sanitize', action='store_true')
    args = parser.parse_args()
    if args.prepare_only and args.build_dir is None:
        parser.error('--prepare-only requires --build-dir')
    if args.build_dir:
        return run(args, args.build_dir.resolve())
    with tempfile.TemporaryDirectory(prefix='m68kemu-math-order-') as directory:
        return run(args, Path(directory))


if __name__ == '__main__':
    raise SystemExit(main())
