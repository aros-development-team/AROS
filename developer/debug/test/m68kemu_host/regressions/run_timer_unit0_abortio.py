#!/usr/bin/env python3
"""Run the timer.device unit-0 AbortIO regression against an AROS source tree."""
# Copyright (C) 2026, The AROS Development Team. All rights reserved.

import argparse
import os
from pathlib import Path
import re
import shlex
import subprocess  # nosec B404 - invokes the developer-selected compiler and test
import tempfile


def function(path, name):
    """Extract one top-level C function definition, preserving line numbers."""
    source = path.read_text()
    masked = re.sub(r'//[^\n]*|/\*[\s\S]*?\*/|"(?:\\.|[^"\\])*"|\'(?:\\.|[^\'\\])*\'',
                    lambda m: ''.join('\n' if c == '\n' else ' ' for c in m[0]), source)
    match = re.search(r'(?m)^\w[^\n;{}]*\b' + re.escape(name) + r'\s*\([^;{}]*\)[^;{}]*\{', masked)
    if not match:
        raise ValueError(f'{path}: definition of {name} not found')
    end = masked.index('{', match.start()) + 1
    depth = 1
    while depth:
        depth += (masked[end] == '{') - (masked[end] == '}')
        end += 1
    line = source[:match.start()].count('\n') + 1
    return f'#line {line} "{path.name}"\n' + source[match.start():end] + '\n'


def definitions(source, names):
    result = []
    for name in names:
        match = re.search(r'^[ \t]*#define[ \t]+' + name + r'[ \t]+([^\n]+)', source, re.M)
        if not match:
            raise ValueError(f'definition of {name} not found')
        result.append(f'#define {name} {match[1]}\n')
    return ''.join(result)


def prepare(root, output):
    bridge = root / 'rom/m68kemu'
    header = bridge / 'm68kemu_intern.h'
    devices = bridge / 'm68kemu_devices.c'

    header_text = header.read_text()
    devices_text = devices.read_text()

    constants = definitions(header_text, ('M68KEMU_MAX_IOREQS',))
    start = re.search(r'^#define IO_(MSGTYPE|REPLYPORT)', devices_text, re.M).start()
    constants += devices_text[start:devices_text.index('static struct M68KIoMap *io_find')]
    (output / 'constants.inc').write_text(constants)

    iomap = re.search(r'struct M68KIoMap\s*\{[^}]*\}', header_text, re.S).group()
    (output / 'iomap.inc').write_text(iomap + ';\n')

    prod = ''.join(function(devices, n) for n in ('io_find', 'dev_AbortIO', 'm68k_AbortIO'))
    (output / 'production.inc').write_text(prod)


def run(args, output):
    output.mkdir(parents=True, exist_ok=True)
    prepare(args.source_root, output)
    if args.prepare_only:
        return 0
    exe = output / 'test_timer_unit0_abortio'
    command = shlex.split(args.cc) + [
        '-std=c99', '-Wall', '-Wextra', '-Werror', '-Wno-unused-parameter',
        '-Wno-unused-function', '-g', '-O1', '-I' + str(output),
        str(Path(__file__).with_name('test_timer_unit0_abortio.c')), '-o', str(exe),
    ]
    if args.sanitize:
        command += ['-fsanitize=address,undefined', '-fno-sanitize-recover=all']
    subprocess.run(command, check=True)  # nosec B603 - developer-selected compiler or the fixture just built
    return subprocess.run([exe]).returncode  # nosec B603 - developer-selected compiler or the fixture just built


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--source-root', type=Path,
                        default=Path(__file__).resolve().parents[5])
    parser.add_argument('--build-dir', type=Path)
    parser.add_argument('--cc', default=os.environ.get('CC', 'cc'))
    parser.add_argument('--sanitize', action='store_true')
    parser.add_argument('--prepare-only', action='store_true')
    args = parser.parse_args()
    if args.build_dir:
        return run(args, args.build_dir.resolve())
    if args.prepare_only:
        parser.error('--prepare-only requires --build-dir')
    with tempfile.TemporaryDirectory(prefix='m68kemu-test_timer_unit0_abortio-') as path:
        return run(args, Path(path))


if __name__ == '__main__':
    raise SystemExit(main())
