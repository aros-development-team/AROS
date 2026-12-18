#!/usr/bin/env python3
"""Run the focused audio-copied-requests regression against an AROS source tree."""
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


def device_prelude(intern):
    names = r'SIGB_M68KEMU|IO_DRAIN_TICKS|EXEC_REMOVE_WAIT_TICKS'
    return ''.join(line + '\n' for line in re.findall(rf'^#define (?:{names}) [^\n]+', intern, re.M))


def audio_device_bridge(source, intern):
    # The stubs supply the host Exec calls. Keep the device map, dispatch
    # table and the audio request paths wired together as in production.
    bridge = source[source.index('void *shadow_lookup'):]
    bridge = device_prelude(intern) + bridge
    if 'struct M68KInputHandler\n{' not in bridge:
        return bridge
    start = bridge.index('/* The m68k InputEvent union')
    end = bridge.index('static struct InputEvent input_events', start)
    # A call to either input-only operation is a dispatch error in these tests.
    stubs = '''static void input_remove_handlers(struct M68KEmuContext *ctx,
                                  struct M68KIoMap *map, struct Task *task)
{
    abort();
}

static void input_handler_complete(struct M68KEmuContext *ctx,
                                   struct M68KIoMap *map, UBYTE flags)
{
    abort();
}

'''
    return bridge[:start] + stubs + bridge[end:]


def prepare(root, output):
    source = (root / 'rom/m68kemu/m68kemu_devices.c').read_text()

    intern = (root / 'rom/m68kemu/m68kemu_intern.h').read_text()
    fields = re.search(r'struct M68KIoMap\s*\{[^}]*\}', intern, re.S).group()
    separate_paula = '#define FIXTURE_SEPARATE_PAULA 1\n' if 'm68k_paula_holder(' in source else ''
    (output / 'audio_map.inc').write_text(separate_paula + fields + ';\n')
    (output / 'audio_bridge.inc').write_text(audio_device_bridge(source, intern))
    thunks = (root / 'rom/m68kemu/m68kemu_thunks.c').read_text()
    names = ('thunk_exec_GetMsg', 'thunk_exec_DeleteIORequest_m',
             'thunk_exec_AllocMem', 'thunk_exec_FreeMem')
    (output / 'audio_thunks.inc').write_text(
        '\n'.join(function(thunks, name) for name in names) + '\n')


def run(args, output):
    output.mkdir(parents=True, exist_ok=True)
    prepare(args.source_root, output)
    if args.prepare_only:
        return 0
    exe = output / 'test_audio_copied_requests'
    command = shlex.split(args.cc) + [
        '-std=c99', '-Wall', '-Wextra', '-Werror', '-Wno-unused-parameter',
        '-Wno-unused-function', '-g', '-O1', '-I' + str(output),
        str(Path(__file__).with_name('test_audio_copied_requests.c')), '-o', str(exe),
    ]
    if args.sanitize:
        command += ['-fsanitize=address,undefined', '-fno-sanitize-recover=all']
    if args.owner_reuse:
        command += ['-DFIXTURE_TEST_AUDIO_OWNER_REUSE=1']
    subprocess.run(command, check=True)  # nosec B603 - developer-selected compiler or the fixture just built
    return subprocess.run([exe]).returncode  # nosec B603 - developer-selected compiler or the fixture just built


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--source-root', type=Path,
                        default=Path(__file__).resolve().parents[5])
    parser.add_argument('--build-dir', type=Path)
    parser.add_argument('--cc', default=os.environ.get('CC', 'cc'))
    parser.add_argument('--sanitize', action='store_true')
    parser.add_argument('--owner-reuse', action='store_true',
                        help='run only the two-open copy address reuse case')
    parser.add_argument('--prepare-only', action='store_true')
    args = parser.parse_args()
    if args.build_dir:
        return run(args, args.build_dir.resolve())
    if args.prepare_only:
        parser.error('--prepare-only requires --build-dir')
    with tempfile.TemporaryDirectory(prefix='m68kemu-test_audio_copied_requests-') as path:
        return run(args, Path(path))


if __name__ == '__main__':
    raise SystemExit(main())
