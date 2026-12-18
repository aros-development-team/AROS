#!/usr/bin/env python3
# Copyright (C) 2026, The AROS Development Team. All rights reserved.
# Author: Michele Dipace (@kaffeine1)
"""Compile the ExecBase ThisTask handoff and FindTask regression."""

import argparse
import os
from pathlib import Path
import re
import shlex
import shutil
import subprocess  # nosec B404 - this developer test runs a selected compiler
import tempfile

from run_execbase_private import extract_function, extract_gil_queue


def prepare(source, output):
    output.mkdir(parents=True)
    emu = source / 'rom/m68kemu'
    header = emu / 'm68kemu_intern.h'
    tasks = emu / 'm68kemu_tasks.c'
    shadow = emu / 'm68kemu_shadow.c'
    thunks = emu / 'm68kemu_thunks.c'

    def write_functions(filename, path, names):
        (output / filename).write_text(''.join(extract_function(path, name) for name in names))

    nodes = (source / 'compiler/include/exec/nodes.h').read_text(encoding='latin1')
    intern = header.read_text()
    constants = []
    for name, code in (('NT_PROCESS', nodes), ('M68KEMU_MAX_TASKS', intern), ('M68KEMU_MAX_SHADOWS', intern),
                       ('M68KEMU_FAULT_STUB', intern)):
        match = re.search(rf'^[ \t]*#define[ \t]+{name}[ \t]+(?:0x[0-9a-fA-F]+|\d+)\b', code, re.M)
        if not match:
            raise ValueError(f'No numeric definition found for {name}')
        constants.append(match[0].lstrip())
    constants.extend(re.findall(r'^#define SIG[BF]_M68KEMU [^\n]+', intern, re.M))
    gil_type = re.search(r'^struct M68KGil\n\{[^}]+\};', intern, re.M)
    (output / 'gil_type.inc').write_text(gil_type[0] + '\n' if gil_type else '')
    if gil_type:
        constants.append('#define FIXTURE_GIL_QUEUE 1')
    if 'm68k_blitter_task_drop(' in tasks.read_text():
        constants.append('#define FIXTURE_BLITTER 1')
    if 'm68k_chipset_irq_task_drop(' in tasks.read_text():
        constants.append('#define FIXTURE_IRQ_DROP 1')
    (output / 'constants.inc').write_text('\n'.join(constants) + '\n')
    shutil.copyfile(emu / 'm68kemu_offsets.h', output / 'm68kemu_offsets.h')
    write_functions('accessors.inc', header,
                    ('m68k_in_mem', 'm68k_read32', 'm68k_write_allowed', 'm68k_write16',
                     'm68k_write32'))
    write_functions('nesting.inc', shadow, ('m68k_nest_counts_at', 'm68k_nest_counts'))
    write_functions('process.inc', thunks, (
        'shadow_register', 'shadow_lookup', 'shadow_remove', 'm68k_process_of', 'thunk_exec_FindTask'))
    write_functions('lifetime.inc', tasks, ('m68k_ts_drop', 'm68k_forget_entry', 'm68k_process_forget'))

    # Exercise the native lock implementation on this revision, including
    # the real ThisTask publisher and all its lock dependencies.
    gil = extract_gil_queue(tasks) if gil_type else ''
    gil += ''.join(extract_function(tasks, name) for name in (
        'm68k_gil_init', 'm68k_gil_publish_task', 'm68k_task_shadow', 'gil_switch_task',
        'm68k_gil_obtain', 'gil_release', 'm68k_gil_release'))
    (output / 'gil.inc').write_text(gil)


def run(args, output):
    prepare(args.source_root, output)
    if args.prepare_only:
        return
    directory = Path(__file__).resolve().parent
    binary = output / 'test_execbase_thistask'
    command = shlex.split(args.cc) + [
        '-std=c99', '-Wall', '-Wextra', '-Werror', '-O1', '-g',
        '-I' + str(output), '-I' + str(directory.parent / 'stubs'),
        str(directory / 'test_execbase_thistask.c'), '-o', str(binary)]
    if args.sanitize:
        command += ['-fsanitize=address,undefined', '-fno-sanitize-recover=all']
    subprocess.run(command, check=True)  # nosec B603 - explicit compiler argument list
    env = os.environ.copy()
    env.setdefault('ASAN_OPTIONS', 'detect_leaks=0')
    subprocess.run([str(binary)], check=True, env=env)  # nosec B603 - run the fixture just built


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--source-root', type=Path, default=Path(__file__).resolve().parents[5])
    parser.add_argument('--build-dir', type=Path)
    parser.add_argument('--cc', default=os.environ.get('CC', 'cc'))
    parser.add_argument('--sanitize', action='store_true')
    parser.add_argument('--prepare-only', action='store_true',
                        help='extract production code without compiling; requires --build-dir')
    args = parser.parse_args()
    if args.prepare_only and not args.build_dir:
        parser.error('--prepare-only requires --build-dir')
    if args.build_dir:
        run(args, args.build_dir.resolve())
    else:
        with tempfile.TemporaryDirectory(prefix='m68kemu-execbase-thistask-') as directory:
            run(args, Path(directory) / 'build')


if __name__ == '__main__':
    main()
