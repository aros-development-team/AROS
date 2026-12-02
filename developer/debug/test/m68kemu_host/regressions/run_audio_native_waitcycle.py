#!/usr/bin/env python3
"""Run the focused audio-native-waitcycle regression against an AROS source tree."""
# Copyright (C) 2026, The AROS Development Team. All rights reserved.
# Author: Michele Dipace (@kaffeine1)

import argparse
import os
from pathlib import Path
import re
import shlex
import subprocess  # nosec B404 - this developer test runs a selected compiler
import tempfile


def function(source, name):
    """Extract one top-level AROS C definition, including its body."""
    start = re.search(r"^\w[^\n]*\b" + name + r"\([^\n]*\)\n\{", source, re.M)
    if start is None:
        raise ValueError(f"definition missing: {name}")
    end = source.index("\n}", start.end()) + 2
    return source[start.start():end]


def prepare(root, output):
    source = (root / 'workbench/devs/audio/audio_commands.c').read_text(encoding='latin-1')
    start = source.index('struct AudioControl\n{') if 'struct AudioControl\n{' in source else -1
    common = ('ReplyWaitCycles', 'FlushUnit', 'ResetUnit', 'process_UnitsCmd',
              'audio_WAITCYCLE', 'audio_ABORTIO')
    if start >= 0:
        helpers = ('abort_audio_reply', 'stop_audio_write', 'wait_audio_cycle',
                   'abort_unit_write', 'unlink_audio_request', 'abort_audio_request')
        control = source[start:source.index('VOID process_UnitsCmd', start)]
    else:
        helpers = ('_ADCMD_WAITCYCLE', 'AbortIOUnit', '_CMD_ABORTIO')
        control = ''
    definitions = [function(source, name) for name in helpers]
    definitions.append(control)
    definitions.extend(function(source, name) for name in common)
    (output / 'audio_worker.inc').write_text('\n\n'.join(definitions) + '\n')


def run(args, output):
    output.mkdir(parents=True, exist_ok=True)
    prepare(args.source_root, output)
    if args.prepare_only:
        return 0
    exe = output / 'test_audio_native_waitcycle'
    command = shlex.split(args.cc) + [
        '-std=c99', '-Wall', '-Wextra', '-Werror', '-Wno-unused-parameter',
        '-Wno-unused-function', '-g', '-O1', '-I' + str(output),
        str(Path(__file__).with_name('test_audio_native_waitcycle.c')), '-o', str(exe),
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
    with tempfile.TemporaryDirectory(prefix='m68kemu-test_audio_native_waitcycle-') as path:
        return run(args, Path(path))


if __name__ == '__main__':
    raise SystemExit(main())
