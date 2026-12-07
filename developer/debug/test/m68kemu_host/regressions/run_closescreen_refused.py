#!/usr/bin/env python3
"""Verify thunk_intuition_CloseScreen() preserves state when native refuses."""
# Copyright (C) 2026, The AROS Development Team. All rights reserved.
# Author: Michele Dipace (@kaffeine1)

import argparse
import os
from pathlib import Path
import re
import shlex
import subprocess  # nosec B404 - invokes the developer-selected compiler and test
import sys
import tempfile

sys.dont_write_bytecode = True
from run_execbase_private import extract_function

HERE = Path(__file__).resolve().parent


def definitions(source, names):
    out = []
    for name in names:
        m = re.search(
            r'^[ \t]*#define[ \t]+' + re.escape(name) + r'[ \t]+([^\n]+)',
            source,
            re.M,
        )
        if not m:
            raise ValueError(f'definition of {name} not found')
        out.append(f'#define {name} {m[1]}\n')
    return ''.join(out)


def prepare(root, output):
    bridge = root / 'rom/m68kemu'
    thunks = bridge / 'm68kemu_thunks.c'
    offsets = bridge / 'm68kemu_offsets.h'

    thunks_text = thunks.read_text()
    offsets_text = offsets.read_text()

    defs = definitions(
        thunks_text,
        (
            'M68K_IB_ACTIVESCREEN',
            'M68K_IB_FIRSTSCREEN',
            'M68K_GB_ACTIVIEW',
            'M68K_SIZEOF_VIEW',
        ),
    )
    defs += definitions(offsets_text, ('M68K_SCR_VIEWPORT',))
    (output / 'constants.inc').write_text(defs)

    prod = (
        extract_function(thunks, 'note_screen_in_bases')
        + '\n'
        + extract_function(thunks, 'thunk_intuition_CloseScreen')
    )
    (output / 'closescreen.inc').write_text(prod)


def run(args, output):
    output.mkdir(parents=True, exist_ok=True)
    prepare(args.source_root.resolve(), output)
    if args.prepare_only:
        print(f'Prepared closescreen-refused fixture in {output}')
        return 0

    binary = output / 'test_closescreen_refused'
    command = shlex.split(args.cc) + [
        '-std=c99',
        '-Wall',
        '-Wextra',
        '-Werror',
        '-Wno-unused-parameter',
        '-Wno-unused-function',
        '-g',
        '-O1',
        '-I' + str(output),
        str(HERE / 'test_closescreen_refused.c'),
        '-o',
        str(binary),
    ]
    if args.sanitize:
        command += ['-fsanitize=address,undefined', '-fno-sanitize-recover=all']
    subprocess.run(command, check=True)  # nosec B603
    env = os.environ.copy()
    env.setdefault('ASAN_OPTIONS', 'detect_leaks=0')
    return subprocess.run([str(binary)], env=env, timeout=30).returncode  # nosec B603


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--source-root', default=HERE.parents[4], type=Path)
    parser.add_argument('--build-dir', type=Path)
    parser.add_argument('--cc', default=os.environ.get('CC', 'cc'))
    parser.add_argument('--sanitize', action='store_true')
    parser.add_argument('--prepare-only', action='store_true')
    args = parser.parse_args()
    if args.prepare_only and args.build_dir is None:
        parser.error('--prepare-only requires --build-dir')
    if args.build_dir:
        return run(args, args.build_dir.resolve())
    with tempfile.TemporaryDirectory(prefix='m68kemu-closescreen-') as scratch:
        return run(args, Path(scratch))


if __name__ == '__main__':
    raise SystemExit(main())
