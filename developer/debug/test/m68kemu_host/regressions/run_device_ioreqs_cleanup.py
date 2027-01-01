#!/usr/bin/env python3
"""Run the device IORequest task-end drain and context cleanup regression."""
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
    out = []
    for name in names:
        m = re.search(r'^[ \t]*#define[ \t]+' + re.escape(name) + r'[ \t]+([^\n]+)', source, re.M)
        if not m:
            raise ValueError(f'definition of {name} not found')
        out.append(f'#define {name} {m[1]}\n')
    return ''.join(out)


# Added by the task-end drain. Master has none of them: with --source-root
# on master the fixture is built without them, as the negative control.
TASK_END_ONLY = frozenset((
    'io_slot_done',
    'input_reply_may_be_linked', 'io_port_wakes_me', 'audio_close_finish',
    'audio_copy_is_bound', 'port_targets_other', 'io_disarm_reply_ports',
    'io_drain_bounded', 'io_task_takes_hold', 'io_task_end_tag',
    'io_task_end_proc_port', 'm68k_devices_task_end', 'm68k_devices_take_hold',
    'm68k_devices_busy', 'm68k_devices_cleanup',
))


def device_functions(task_end):
    names = (
        'io_find', 'io_slot_done', 'm68k_ioreq_of', 'input_handler_command', 'io_in',
        'audio_mirror_unported_start', 'm68k_ioreq_out', 'm68k_ioreq_getmsg',
        'm68k_port_twin', 'm68k_port_twin_pin', 'io_port_task',
        'm68k_port_twins_freed', 'port_twin_in_ioreqs', 'm68k_port_twins_cleanup',
        'io_reply_port', 'audio_copy_idle', 'io_free_slot', 'io_open_slot',
        'audio_copy_reply_port', 'audio_open_owner',
        'io_refresh_reply_port', 'io_wait_drained', 'io_submit_map',
        'audio_copy_done', 'io_refuse_audio', 'io_submit_async',
        'dev_BeginIO', 'dev_AbortIO', 'm68k_OpenDevice',
        'input_reply_may_be_linked', 'io_port_wakes_me', 'io_wait', 'audio_drain',
        'io_release', 'm68k_release_audio_copy', 'audio_close_finish',
        'audio_copy_is_bound', 'audio_close', 'm68k_audio_cleanup',
        'port_targets_other', 'io_disarm_reply_ports', 'io_drain_bounded',
        'io_task_takes_hold', 'io_task_end_tag', 'io_task_end_proc_port',
        'm68k_devices_task_end', 'm68k_devices_take_hold', 'm68k_devices_busy',
        'm68k_devices_cleanup',
        'io_do_request',
        'm68k_CloseDevice', 'm68k_DoIO', 'm68k_SendIO', 'm68k_CheckIO',
        'm68k_WaitIO', 'm68k_AbortIO',
    )
    return [name for name in names if task_end or name not in TASK_END_ONLY]


def prepare(root, output):
    bridge = root / 'rom/m68kemu'
    header = bridge / 'm68kemu_intern.h'
    devices = bridge / 'm68kemu_devices.c'
    tasks = bridge / 'm68kemu_tasks.c'
    thunks = bridge / 'm68kemu_thunks.c'

    header_text = header.read_text()
    devices_text = devices.read_text()

    constants = definitions(header_text, (
        'M68KEMU_MAX_IOREQS', 'M68KEMU_MAX_SHADOWS', 'M68KEMU_MAX_TASKS',
        'SIGB_M68KEMU', 'SIGF_M68KEMU',
    ))
    start = re.search(r'^#define IO_MSGTYPE\b', devices_text, re.M).start()
    constants += devices_text[start:devices_text.index('static struct M68KIoMap *io_find')]
    task_end = 'm68k_devices_task_end(' in devices_text
    if task_end:
        constants += definitions(header_text, ('IO_DRAIN_TICKS',))
    else:
        constants += '#define IO_DRAIN_TICKS 50\n'
    constants += definitions(header_text, ('EXEC_REMOVE_WAIT_TICKS',))
    (output / 'constants.inc').write_text(constants)

    iomap = ''
    if task_end:
        iomap = ('#define HAVE_DEVICE_TASK_END 1\n' +
                 re.search(r'struct M68KHoldWaiter\s*\{[^}]*\}', header_text, re.S).group() +
                 ';\n')
    iomap += re.search(r'struct M68KIoMap\s*\{[^}]*\}', header_text, re.S).group() + ';\n'
    (output / 'iomap.inc').write_text(iomap)

    parts = []
    for fn in ('m68k_in_mem', 'm68k_to_host', 'm68k_read16', 'm68k_read32',
               'm68k_write_allowed', 'm68k_write16', 'm68k_write32'):
        parts.append(extract_function(header, fn))

    for fn in ('shadow_register', 'shadow_lookup', 'shadow_remove'):
        parts.append(extract_function(thunks, fn))

    dev_fns = device_functions(task_end)

    parts.append('static const struct M68KThunkEntry dev_std_tab[2], dev_console_tab[3], dev_timer_tab[7];\n')
    parts.append('static BOOL input_request(struct M68KEmuContext *ctx, struct M68KIoMap *m, UBYTE flags);\n')
    parts.append('static void input_remove_handlers(struct M68KEmuContext *ctx, struct M68KIoMap *m, struct Task *task);\n')
    parts.append('static void audio_begin(struct M68KEmuContext *ctx, struct M68KIoMap *m, UBYTE flags);\n')
    parts.append('static void audio_discard_write_msg(struct Message *msg);\n')
    parts.append('IPTR m68k_AbortIO(struct M68KEmuContext *ctx, void *cpu);\n')
    parts.append('BOOL m68k_release_audio_copy(struct M68KEmuContext *ctx, struct M68KIoMap *m);\n')

    index = dev_fns.index('io_wait')
    dev_fns[index:index] = ['io_wait_polls', 'io_wait_cancel']
    for fn in dev_fns:
        parts.append(extract_function(devices, fn))

    if not task_end:
        parts.append('static void m68k_devices_cleanup(struct M68KEmuContext *ctx) { (void)ctx; }\n')

    parts.append(extract_function(tasks, 'm68k_ts_drop'))

    (output / 'production.inc').write_text('\n'.join(parts) + '\n')


def run(args, output):
    output.mkdir(parents=True, exist_ok=True)
    prepare(args.source_root, output)
    if args.prepare_only:
        return 0
    exe = output / 'test_device_ioreqs_cleanup'
    command = shlex.split(args.cc) + [
        '-std=c99', '-Wall', '-Wextra', '-Werror', '-Wno-unused-parameter',
        '-Wno-unused-function', '-g', '-O1', '-I' + str(output),
        str(Path(__file__).with_name('test_device_ioreqs_cleanup.c')), '-o', str(exe),
    ]
    if args.sanitize:
        command += ['-fsanitize=address,undefined', '-fno-sanitize-recover=all']
    subprocess.run(command, check=True)  # nosec B603 - developer-selected compiler
    return subprocess.run([exe]).returncode  # nosec B603 - just built above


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
    with tempfile.TemporaryDirectory(prefix='m68kemu-dev-ioreqs-') as path:
        return run(args, Path(path))


if __name__ == '__main__':
    raise SystemExit(main())
