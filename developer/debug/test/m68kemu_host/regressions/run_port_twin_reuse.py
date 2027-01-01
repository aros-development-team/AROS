#!/usr/bin/env python3
"""Run the port-twin guest-memory reuse regression against an AROS source tree."""
# Copyright (C) 2026, The AROS Development Team. All rights reserved.
# Author: Michele Dipace (@kaffeine1)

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


def audio_mark_helpers(devices_text):
    if re.search(r'^static (?:void|BOOL) io_wait_drained\(', devices_text, re.M):
        return ['io_wait_drained']
    return []


def prepare(root, output):
    bridge = root / 'rom/m68kemu'
    header = bridge / 'm68kemu_intern.h'
    offsets = bridge / 'm68kemu_offsets.h'
    memory = bridge / 'm68kemu_memory.c'
    thunks = bridge / 'm68kemu_thunks.c'
    devices = bridge / 'm68kemu_devices.c'
    tasks = bridge / 'm68kemu_tasks.c'
    exec_memory = root / 'compiler/include/exec/memory.h'

    header_text = header.read_text()
    devices_text = devices.read_text()

    constants = definitions(header_text, (
        'RGN_CHIP', 'RGN_FAST', 'M68KEMU_CHIP_END', 'FB_NEXT', 'FB_SIZE',
        'M68KEMU_ROM_BASE', 'M68KEMU_ROM_SIZE', 'M68KEMU_ROM_END',
        'M68KEMU_MAX_IOREQS', 'M68KEMU_MAX_SHADOWS', 'SIGB_M68KEMU',
        'EXEC_REMOVE_WAIT_TICKS',
    )) + definitions(offsets.read_text(), (
        'M68KEMU_HEAP_HDR', 'M68KEMU_HEAP_MIN_SPLIT',
        'M68K_MH_FIRST', 'M68K_MH_FREE',
    )) + definitions(exec_memory.read_text(encoding='latin-1'), (
        'MEM_BLOCKSIZE', 'MEM_BLOCKMASK', 'MEMB_CHIP', 'MEMF_CHIP',
        'MEMB_FAST', 'MEMF_FAST', 'MEMB_CLEAR', 'MEMF_CLEAR',
        'MEMB_PUBLIC', 'MEMF_PUBLIC',
    ))
    constants += definitions(offsets.read_text(), ('M68K_SIZEOF_TASK',))
    exec_errors = root / 'compiler/include/exec/errors.h'
    constants += definitions(exec_errors.read_text(encoding='latin-1'),
                             ('IOERR_ABORTED', 'IOERR_NOCMD'))
    start = re.search(r'^#define IO_(MSGTYPE|REPLYPORT)', devices_text, re.M).start()
    constants += devices_text[start:devices_text.index('static struct M68KIoMap *io_find')]
    if 'void m68k_port_twins_freed(' in devices_text:
        constants += '#define HAVE_PORT_TWINS_FREED 1\n'
    if 'void m68k_port_twins_cleanup(' in devices_text:
        constants += '#define HAVE_PORT_TWINS_CLEANUP 1\n'
    (output / 'constants.inc').write_text(constants)

    iomap = re.search(r'struct M68KIoMap\s*\{[^}]*\}', header_text, re.S).group()
    (output / 'iomap.inc').write_text(iomap + ';\n')
    runner = re.search(r'^struct M68KExecTask\n\{[^}]*\};', tasks.read_text(), re.M).group()
    (output / 'runner.inc').write_text(runner + '\n')
    removal = ('exec_task_forget', 'm68k_exec_detach', 'exec_task_wait_removal')
    (output / 'removal.inc').write_text(''.join(function(tasks, n) for n in removal))

    accessors = ['m68k_in_mem', 'm68k_read16', 'm68k_read32']
    if re.search(r'^static inline BOOL m68k_write_allowed\s*\(', header_text, re.M):
        accessors.append('m68k_write_allowed')
    accessors.append('m68k_write32')
    (output / 'accessors.inc').write_text(''.join(function(header, n) for n in accessors))

    shadow_code = ''.join(function(thunks, n) for n in (
        'shadow_register', 'shadow_lookup', 'shadow_remove'))

    dev_names = ['m68k_port_twin']
    if 'void m68k_port_twin_pin(' in devices_text:
        dev_names.append('m68k_port_twin_pin')
    if 'static void io_port_task(' in devices_text:
        dev_names.append('io_port_task')
    if 'void m68k_port_twins_freed(' in devices_text:
        dev_names.append('m68k_port_twins_freed')
    if 'static BOOL port_twin_in_ioreqs(' in devices_text:
        dev_names.append('port_twin_in_ioreqs')
    if 'void m68k_port_twins_cleanup(' in devices_text:
        dev_names.append('m68k_port_twins_cleanup')
    dev_names.append('io_find')
    dev_names.extend(audio_mark_helpers(devices_text))
    if 'static void io_refresh_reply_port(' in devices_text:
        dev_names.append('io_refresh_reply_port')
    dev_names += ['io_submit_map', 'io_wait']
    wait_index = dev_names.index('io_wait')
    dev_names[wait_index:wait_index] = ['io_wait_polls', 'io_wait_cancel']
    dev_names += ['audio_copy_done', 'm68k_WaitIO']
    dev_code = ''.join(function(devices, n) for n in dev_names)

    heap_code = ''.join(function(memory, n) for n in (
        'heap_publish', 'M68KEmu_HeapRegion', 'heap_largest',
        'heap_alloc_in', 'M68KEmu_HeapAlloc', 'M68KEmu_HeapFree'))

    (output / 'production.inc').write_text(shadow_code + dev_code + heap_code)


def run(args, output):
    output.mkdir(parents=True, exist_ok=True)
    prepare(args.source_root, output)
    if args.prepare_only:
        return 0
    exe = output / 'test_port_twin_reuse'
    command = shlex.split(args.cc) + [
        '-std=c99', '-Wall', '-Wextra', '-Werror', '-Wno-unused-parameter',
        '-Wno-unused-function', '-g', '-O1', '-I' + str(output),
        str(Path(__file__).with_name('test_port_twin_reuse.c')), '-o', str(exe),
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
    with tempfile.TemporaryDirectory(prefix='m68kemu-test_port_twin_reuse-') as path:
        return run(args, Path(path))


if __name__ == '__main__':
    raise SystemExit(main())
