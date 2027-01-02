#!/usr/bin/env python3
"""Run the focused audio-open-key regression against an AROS source tree."""
# Copyright (C) 2026-2027, The AROS Development Team. All rights reserved.
# Author: Michele Dipace (@kaffeine1)

import argparse
import os
from pathlib import Path
import re
import shlex
import subprocess  # nosec B404 - this developer test runs a selected compiler
import tempfile

from device_commands import device_commands


def function(source, name):
    """Extract one top-level AROS C definition, including its body."""
    start = re.search(r"^\w[^\n]*\b" + name + r"\([^\n]*\)\n\{", source, re.M)
    if start is None:
        raise ValueError(f"definition missing: {name}")
    end = source.index("\n}", start.end()) + 2
    return source[start.start():end]


def prepare(root, output):
    source = (root / 'rom/m68kemu/m68kemu_devices.c').read_text()

    intern = (root / 'rom/m68kemu/m68kemu_intern.h').read_text()
    fields = re.search(r'struct M68KIoMap\s*\{[^}]*\}', intern, re.S).group()
    (output / 'audio_map.inc').write_text(fields + ';\n')
    start = source.index('#define IO_MSGTYPE')
    constants = source[start:
                       source.index('static struct M68KIoMap *io_find')]
    constants += device_commands(root)
    constants += re.search(r'^#define SIGB_M68KEMU [^\n]+', intern, re.M)[0] + '\n'
    names = ['io_find', 'input_handler_command', 'io_takes_time', 'io_in', 'm68k_port_twin',
             'io_port_task', 'io_reply_port', 'io_init_request',
             'm68k_OpenDevice']
    (output / 'audio_bridge.inc').write_text(
        constants + '\n'.join(function(source, name) for name in names) + '\n')


def run(args, output):
    output.mkdir(parents=True, exist_ok=True)
    prepare(args.source_root, output)
    if args.prepare_only:
        return 0
    exe = output / 'test_audio_open_key'
    command = shlex.split(args.cc) + [
        '-std=c99', '-Wall', '-Wextra', '-Werror', '-Wno-unused-parameter',
        '-Wno-unused-function', '-g', '-O1', '-I' + str(output),
        str(Path(__file__).with_name('test_audio_open_key.c')), '-o', str(exe),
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
    with tempfile.TemporaryDirectory(prefix='m68kemu-test_audio_open_key-') as path:
        return run(args, Path(path))


if __name__ == '__main__':
    raise SystemExit(main())
