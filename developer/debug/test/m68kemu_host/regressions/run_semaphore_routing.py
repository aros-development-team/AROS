#!/usr/bin/env python3
"""Compile the routing of the program's semaphores: its own memory or a native semaphore."""
# Copyright (C) 2026, The AROS Development Team. All rights reserved.
# InitSemaphore, ObtainSemaphore, AttemptSemaphore, ReleaseSemaphore and
# the semaphore helpers come verbatim from m68kemu_tasks.c, the readers and
# m68k_to_host_or_shadow from m68kemu_intern.h. A semaphore the program
# keeps at the address of a BOOPSI object or class it holds (a 68k class
# whose instance data starts at the object) stays in its memory. No AROS SDK,
# Moira checkout or emulated machine is needed.

import argparse
import os
from pathlib import Path
import re
import shlex
import subprocess  # nosec B404 - this developer test must run a compiler
import tempfile


def extract_function(source, name, filename):
    masked = re.sub(
        r'//[^\n]*|/\*[\s\S]*?\*/|"(?:\\.|[^"\\])*"|\'(?:\\.|[^\'\\])*\'',
        lambda match: ''.join('\n' if c == '\n' else ' ' for c in match[0]),
        source,
    )
    match = re.search(
        r'(?m)^[^\n;{}]*\b' + re.escape(name) +
        r'\s*\([^;{}]*\)[^;{}]*\{', masked)
    if not match:
        raise ValueError(f'definition of {name} not found in {filename}')
    end = masked.index('{', match.start()) + 1
    depth = 1
    while depth:
        depth += (masked[end] == '{') - (masked[end] == '}')
        end += 1
    line = source[:match.start()].count('\n') + 1
    return f'#line {line} "{filename}"\n' + source[match.start():end] + '\n'


def located(source, start, end, filename):
    line = source[:start].count('\n') + 1
    return f'#line {line} "{filename}"\n' + source[start:end] + '\n'


def extract_define(source, name, filename):
    match = re.search(r'(?m)^#define ' + re.escape(name) + r'\b.*$', source)
    if not match:
        raise ValueError(f'#define {name} not found in {filename}')
    return located(source, match.start(), match.end(), filename)


KINDS = {'define': extract_define, 'function': extract_function}

# in source order within each file
INTERN = ('m68kemu_intern.h', [('define', 'SIGB_M68KEMU'), ('define', 'SIGF_M68KEMU'),
                               ('function', 'm68k_to_host_or_shadow'), ('function', 'm68k_in_mem'), ('function', 'm68k_read16'),
                               ('function', 'm68k_read32'), ('function', 'm68k_write_allowed'), ('function', 'm68k_write16'),
                               ('function', 'm68k_write32')])
TASKS = ('m68kemu_tasks.c', [('define', 'LN_TYPE'), ('define', 'SS_NESTCOUNT'), ('define', 'SS_WAITQUEUE'), ('define', 'SS_OWNER'),
                             ('define', 'SS_QUEUECOUNT'), ('define', 'SR_WAITER'), ('define', 'SR_SIZE'), ('define', 'SEM_SHADOW_BOBJ'), ('define', 'SEM_SHADOW_BCLASS'),
                             ('function', 'sem_count'), ('function', 'sem_me'), ('function', 'sem_handover'), ('function', 'sem_wait'),
                             ('function', 'sem_at_boopsi'), ('function', 'sem_native'), ('function', 'm68k_sem_init'),
                             ('function', 'm68k_sem_obtain'), ('function', 'm68k_sem_release'), ('function', 'm68k_sem_list'),
                             ('function', 'list_addtail'), ('function', 'list_remhead')])
TASKS[1].insert(TASKS[1].index(('function', 'sem_wait')), ('function', 'sem_withdraw'))
# Older source revisions omit these definitions and reach the regression assertions.
OPTIONAL = {'SIGB_M68KEMU', 'SIGF_M68KEMU', 'SEM_SHADOW_BOBJ', 'SEM_SHADOW_BCLASS', 'sem_at_boopsi'}


def value(source, name):
    match = re.search(r'(?m)^#define ' + re.escape(name) + r'\s+(\d+)\b', source)
    return int(match[1]) if match else None


def prepare(source_root, output):
    output.mkdir(parents=True, exist_ok=True)
    root = source_root / 'rom/m68kemu'
    tasks = (root / 'm68kemu_tasks.c').read_text(encoding='latin-1')
    boopsi = (root / 'm68kemu_boopsi.c').read_text(encoding='latin-1')
    mine = value(tasks, 'SEM_SHADOW_BOBJ')
    for a, b in (('SEM_SHADOW_BOBJ', 'SHADOW_BOBJ'), ('SEM_SHADOW_BCLASS', 'SHADOW_BCLASS')):
        if value(tasks, a) is not None and value(tasks, a) != value(boopsi, b):
            raise ValueError('%s in m68kemu_tasks.c differs from %s in m68kemu_boopsi.c' % (a, b))
    for inc, (filename, parts) in (('intern.inc', INTERN), ('tasks.inc', TASKS)):
        source = (root / filename).read_text(encoding='latin-1')
        text = []
        for kind, name in parts:
            try:
                text.append(KINDS[kind](source, name, filename))
            except ValueError:
                if name not in OPTIONAL:
                    raise
        (output / inc).write_text('\n'.join(text), encoding='latin-1')
    return mine is None


def run(args, output):
    no_sem_at_boopsi = prepare(args.source_root, output)
    command = shlex.split(args.cxx) + [
        '-std=c++17', '-Wall', '-Wextra', '-Werror', '-Wno-unused-function',
        '-g', '-O1', '-I' + str(output),
        str(Path(__file__).with_name('test_semaphore_routing.cpp')),
        '-o', str(output / 'test_semaphore_routing'),
    ]
    if args.sanitize:
        command += ['-fsanitize=address,undefined', '-fno-sanitize-recover=all']
    if no_sem_at_boopsi:
        command += ['-DNO_SEM_AT_BOOPSI']
    # Argument lists avoid a shell; the developer selects the compiler.
    subprocess.run(command, check=True)  # nosec B603
    env = os.environ.copy()
    env.setdefault('ASAN_OPTIONS', 'detect_leaks=0')
    # Execute only the test binary built above in the selected build directory.
    subprocess.run([str(output / 'test_semaphore_routing')], check=True, env=env)  # nosec B603


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--source-root', type=Path,
                        default=Path(__file__).resolve().parents[5])
    parser.add_argument('--build-dir', type=Path)
    parser.add_argument('--cxx', default=os.environ.get('CXX', 'c++'))
    parser.add_argument('--sanitize', action='store_true')
    args = parser.parse_args()
    if args.build_dir:
        run(args, args.build_dir.resolve())
    else:
        with tempfile.TemporaryDirectory(prefix='m68kemu-semaphore-routing-') as path:
            run(args, Path(path))


if __name__ == '__main__':
    main()
