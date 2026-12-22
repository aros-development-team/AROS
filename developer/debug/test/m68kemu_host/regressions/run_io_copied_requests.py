#!/usr/bin/env python3
"""Run the focused io-copied-requests regression against an AROS source tree."""
# Copyright (C) 2026, The AROS Development Team. All rights reserved.

import argparse
import os
from pathlib import Path
import re
import shlex
import subprocess  # nosec B404 - this developer test runs a selected compiler
import tempfile

from device_commands import device_commands
from run_device_ioreqs_cleanup import console_units, definitions, extract_function


def device_bridge(source, intern):
    # The fixture supplies the native Exec and device calls. The device map,
    # the submission, collection and close paths are the production code.
    # Input handler installation runs on input.device's own task and is
    # replaced by recording stubs in the fixture.
    names = r'SIGB_M68KEMU|IO_DRAIN_TICKS|EXEC_REMOVE_WAIT_TICKS'
    prelude = ''.join(line + '\n' for line in
                      re.findall(rf'^#define (?:{names}) [^\n]+', intern, re.M))
    bridge = source[source.index('void *shadow_lookup'):]
    start = bridge.index('/* The m68k InputEvent union')
    end = bridge.index('static struct InputEvent input_events', start)
    return prelude + bridge[:start] + bridge[end:]


def prepare(root, output):
    source = (root / 'rom/m68kemu/m68kemu_devices.c').read_text()
    intern = (root / 'rom/m68kemu/m68kemu_intern.h').read_text()
    fields = re.search(r'struct M68KIoMap\s*\{[^}]*\}', intern, re.S).group()
    io = (root / 'compiler/include/exec/io.h').read_text(encoding='latin1')
    commands = ''.join(re.search(rf'^#define[ \t]+{name}[ \t]+.*$', io, re.M)[0] + '\n'
                       for name in ('CMD_READ', 'CMD_WRITE', 'CMD_UPDATE', 'CMD_CLEAR',
                                    'CMD_START'))
    (output / 'io_copy_map.inc').write_text(commands + device_commands(root) + fields + ';\n')
    bridge = root / 'rom/m68kemu'
    lookup = ''.join(extract_function(bridge / 'm68kemu_shadow.c', name)
                     for name in ('is_window_shadow', 'm68k_windowptr_in'))
    (output / 'io_copy_bridge.inc').write_text(
        lookup + console_units(root, output) + device_bridge(source, intern))
    thunks = (root / 'rom/m68kemu/m68kemu_thunks.c').read_text()
    shadow = (root / 'rom/m68kemu/m68kemu_shadow.c').read_text()
    offsets = definitions((bridge / 'm68kemu_offsets.h').read_text(),
                          ('M68K_WIN_MENUSTRIP', 'M68K_WIN_USERPORT',
                           'M68K_WIN_FLAGS', 'M68K_WIN_FLAGS_SYNC'))
    offsets += definitions(thunks, ('M68K_WIN_PROGRAM_FLAGS',))
    (output / 'console_thunks.inc').write_text(
        offsets + ''.join(extract_function(bridge / 'm68kemu_thunks.c', name) for name in (
            'thunk_intuition_CloseWindow', 'm68k_window_flags_in', 'thunk_exec_GetMsg',
            'thunk_exec_Wait_m', 'thunk_exec_WaitPort', 'sysrequest_window',
            'thunk_intuition_FreeSysRequest_m')))
    lifecycle = thunks[thunks.index('static IPTR thunk_exec_CreateIORequest_m('):
                       thunks.index('/* -282: AddTask(')]
    lifecycle += re.search(r'^#define ML_NATIVE.*$', thunks, re.M)[0] + '\n'
    lifecycle += thunks[thunks.index('static void ml_remove('):
                        thunks.index('/* exec -828: NewMinList')]
    lifecycle += thunks[thunks.index('static BOOL ml_slot_ok('):
                        thunks.index('/* exec -258: RemHead')]
    lifecycle += shadow[shadow.index('static void msgport_invalidate_aliases('):
                        shadow.index('/* ── Layout lookup by name')]
    (output / 'io_copy_lifecycle.inc').write_text(lifecycle)


def run(args, output):
    output.mkdir(parents=True, exist_ok=True)
    prepare(args.source_root, output)
    if args.prepare_only:
        return 0
    exe = output / 'test_io_copied_requests'
    command = shlex.split(args.cc) + [
        '-std=c99', '-Wall', '-Wextra', '-Werror', '-Wno-unused-parameter',
        '-Wno-unused-function', '-g', '-O1', '-I' + str(output),
        str(Path(__file__).with_name('test_io_copied_requests.c')), '-o', str(exe),
    ]
    if args.sanitize:
        command += ['-fsanitize=address,undefined', '-fno-sanitize-recover=all']
    if subprocess.run(command).returncode:  # nosec B603 - developer-selected compiler
        print('io_copied_requests: FAIL: the fixture does not build against this source')
        return 1
    return subprocess.run([exe]).returncode  # nosec B603 - the fixture just built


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
    with tempfile.TemporaryDirectory(prefix='m68kemu-test_io_copied_requests-') as path:
        return run(args, Path(path))


if __name__ == '__main__':
    raise SystemExit(main())
