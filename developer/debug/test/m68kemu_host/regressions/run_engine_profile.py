#!/usr/bin/env python3
"""Compile the engine selection of m68kemu_engine.c with stand-in engines."""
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
    defines = re.findall(r'^#define M68KEMU_ENGINE_(?:LIBRARY|VERSION)\b.*$', text, re.M)
    body = re.search(r'^static const char \*eng_open\(struct M68KEmuContext \*ctx\)\n\{\n.*?^\}\n',
                     text, re.M | re.S)
    if len(defines) != 2 or not body:
        raise ValueError(f'{source}: eng_open or the engine library name not found')
    line = text.count('\n', 0, body.start()) + 1
    output.mkdir(parents=True, exist_ok=True)
    (output / 'engine-open.inc').write_text(
        '\n'.join(defines) + f'\n#line {line} "m68kemu_engine.c"\n' + body.group(0),
        encoding='utf-8',
    )


def run(args, output):
    here = Path(__file__).resolve().parent
    rom = args.source_root / 'rom/m68kemu'
    prepare(args.engine_source or rom / 'm68kemu_engine.c', output)
    binary = output / 'test_engine_profile'
    command = shlex.split(args.cc) + [
        '-std=c11', '-O1', '-g', '-Wall', '-Wextra', '-Werror', '-Wno-unused-parameter',
        '-I' + str(output), '-I' + str(rom), '-I' + str(here.parent / 'stubs'),
        str(here / 'test_engine_profile.c'), '-o', str(binary),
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
    parser.add_argument('--engine-source', type=Path, help='test an alternate m68kemu_engine.c')
    parser.add_argument('--cc', default=os.environ.get('CC', 'cc'))
    parser.add_argument('--sanitize', action='store_true')
    args = parser.parse_args()
    with tempfile.TemporaryDirectory(prefix='m68kemu-engine-profile-') as directory:
        return run(args, Path(directory))


if __name__ == '__main__':
    raise SystemExit(main())
