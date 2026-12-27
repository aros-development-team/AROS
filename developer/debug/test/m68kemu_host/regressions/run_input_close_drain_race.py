#!/usr/bin/env python3
"""Run host regression for input.device CloseDevice() racing task-end drain."""
# Copyright (C) 2026, The AROS Development Team. All rights reserved.

import argparse
import os
from pathlib import Path
import re
import shlex
import subprocess  # nosec B404 - invokes the developer-selected compiler and test
import tempfile


def extract_function(path, name):
    """Extract one top-level C function definition, preserving line numbers."""
    source = path.read_text()
    masked = re.sub(
        r'//[^\n]*|/\*[\s\S]*?\*/|"(?:\\.|[^"\\])*"|\'(?:\\.|[^\'\\])*\'',
        lambda m: ''.join('\n' if c == '\n' else ' ' for c in m[0]),
        source,
    )
    match = re.search(
        r'(?m)^(?:static\s+)?\w[^\n;{}]*\b' + re.escape(name) + r'\s*\([^;{}]*\)[^;{}]*\{',
        masked,
    )
    if not match:
        raise ValueError(f'{path}: definition of {name} not found')
    end = masked.index('{', match.start()) + 1
    depth = 1
    while depth:
        depth += (masked[end] == '{') - (masked[end] == '}')
        end += 1
    line = source[:match.start()].count('\n') + 1
    return f'#line {line} "{path.name}"\n' + source[match.start():end] + '\n'


def prepare(root, output):
    bridge = root / 'rom/m68kemu'
    header = bridge / 'm68kemu_intern.h'
    devices = bridge / 'm68kemu_devices.c'
    thunks = bridge / 'm68kemu_thunks.c'

    header_text = header.read_text()
    devices_text = devices.read_text()

    const_defs = []
    for name in ('M68KEMU_MAX_IOREQS', 'M68KEMU_MAX_SHADOWS', 'M68KEMU_MAX_TASKS',
                 'SIGB_M68KEMU', 'SIGF_M68KEMU'):
        value = re.search(rf'^[ \t]*#define[ \t]+{name}[ \t]+([^\n]+)', header_text, re.M)[1]
        const_defs.append(f'#define {name} {value}\n')

    start = re.search(r'^#define IO_MSGTYPE\b', devices_text, re.M).start()
    end = devices_text.index('static struct M68KIoMap *io_find')
    constants = ''.join(const_defs) + devices_text[start:end]
    # Master has no task-end drain: with --source-root on master the fixture
    # is built without what this change adds, as the negative control.
    task_end = 'm68k_devices_task_end(' in devices_text
    if task_end:
        constants += re.search(r'^#define IO_DRAIN_TICKS [^\n]+', header_text, re.M)[0] + '\n'
    else:
        constants += '#define IO_DRAIN_TICKS 50\n'
    constants += re.search(r'^#define EXEC_REMOVE_WAIT_TICKS [^\n]+', header_text, re.M)[0] + '\n'
    (output / 'constants.inc').write_text(constants)

    iomap = re.search(r'struct M68KIoMap\s*\{[^}]*\}', header_text, re.S).group() + ';\n'
    if task_end:
        iomap = '#define FIXTURE_TASK_END 1\n' + iomap
    (output / 'iomap.inc').write_text(iomap)

    parts = []
    for fn in ('shadow_register', 'shadow_lookup', 'shadow_remove'):
        parts.append(extract_function(thunks, fn))

    parts.append('static const struct M68KThunkEntry dev_std_tab[2], dev_console_tab[3], dev_timer_tab[7];\n')
    parts.append('static BOOL input_request(struct M68KEmuContext *ctx, struct M68KIoMap *m, UBYTE flags);\n')
    parts.append('static void input_remove_handlers(struct M68KEmuContext *ctx, struct M68KIoMap *m, struct Task *task);\n')
    parts.append('static void audio_begin(struct M68KEmuContext *ctx, struct M68KIoMap *m, UBYTE flags);\n')
    parts.append('static void audio_discard_write_msg(struct Message *msg);\n')
    parts.append('BOOL m68k_release_audio_copy(struct M68KEmuContext *ctx, struct M68KIoMap *m);\n')

    dev_fns = [
        'io_find', 'io_slot_done', 'm68k_ioreq_of', 'input_handler_command', 'io_in',
        'audio_mirror_unported_start', 'm68k_ioreq_out', 'm68k_ioreq_getmsg',
        'io_port_task', 'io_reply_port', 'audio_copy_idle', 'io_free_slot',
        'io_open_slot', 'audio_copy_reply_port', 'audio_open_owner',
        'io_refresh_reply_port', 'io_wait_drained', 'io_submit_map',
        'audio_copy_done', 'io_refuse_audio', 'io_submit_async', 'm68k_OpenDevice',
        'io_port_wakes_me', 'io_wait', 'audio_drain', 'io_release',
        'm68k_release_audio_copy', 'port_targets_other', 'input_reply_may_be_linked',
        'io_disarm_reply_ports', 'io_drain_bounded', 'm68k_CloseDevice',
        'm68k_SendIO',
    ]
    task_end_only = frozenset((
        'io_port_wakes_me', 'io_slot_done', 'port_targets_other',
        'input_reply_may_be_linked', 'io_disarm_reply_ports', 'io_drain_bounded',
    ))
    index = dev_fns.index('io_wait')
    dev_fns[index:index] = ['io_wait_polls', 'io_wait_cancel']
    for fn in dev_fns:
        if task_end or fn not in task_end_only:
            parts.append(extract_function(devices, fn))

    (output / 'production.inc').write_text('\n'.join(parts) + '\n')


def run(args, output):
    output.mkdir(parents=True, exist_ok=True)
    prepare(args.source_root, output)
    if args.prepare_only:
        return 0
    exe = output / 'test_input_close_drain_race'
    command = shlex.split(args.cc) + [
        '-std=c99', '-Wall', '-Wextra', '-Werror', '-Wno-unused-parameter',
        '-Wno-unused-function', '-g', '-O1', '-I' + str(output),
        str(Path(__file__).with_name('test_input_close_drain_race.c')), '-o', str(exe),
    ]
    if args.sanitize:
        command += ['-fsanitize=address,undefined', '-fno-sanitize-recover=all']
    subprocess.run(command, check=True)  # nosec B603 - developer-selected compiler
    return subprocess.run([exe]).returncode  # nosec B603 - built above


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
    with tempfile.TemporaryDirectory(prefix='m68kemu-input-close-race-') as path:
        return run(args, Path(path))


if __name__ == '__main__':
    raise SystemExit(main())
