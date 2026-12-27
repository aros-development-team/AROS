#!/usr/bin/env python3
"""Compile and run the counted lock handle regression."""
# Copyright (C) 2026, The AROS Development Team. All rights reserved.
#
# Native DOS can hand out the same lock for two holders: a handler that
# shares one lock structure between shared locks counts the holders itself.
# The program then holds one handle twice. The handle table and lock helpers
# come verbatim from m68kemu_runtime.c, their declarations from
# m68kemu_intern.h, the Lock, UnLock, Examine, Open, Close, GetDeviceProc and
# FreeDeviceProc thunks and the pattern match lock helpers from
# m68kemu_thunks.c, and DupLock, ParentDir, CreateDir, DupLockFromFH,
# ParentOfFH, OpenFromLock and AssignLock from m68kemu_thunks_gen.c, with
# native DOS replaced by a mock handler that returns the same lock for the
# same object and counts its holders. A handle held twice must stay valid
# until the program has freed it twice, and every UnLock must reach native
# DOS. A lock of its own that native DOS frees (a pattern match level, a
# DevProc) must leave the program's handle for the same shared lock as it
# is. The CurrentDir and SetProgramDir thunks, CreateNewProc and the process
# directory helpers from m68kemu_tasks.c run with mock processes: a lock that
# goes to a process as its current or program directory, and comes back from
# an exchange, keeps the holds the program has, and DosEntry frees no hold of
# the program's at a process's end. No AROS SDK, Moira checkout or emulated
# machine is needed.

import argparse
import os
from pathlib import Path
import re
import shlex
import subprocess  # nosec B404 - this developer test must run a compiler
import tempfile


def masked(source):
    return re.sub(
        r'//[^\n]*|/\*[\s\S]*?\*/|"(?:\\.|[^"\\])*"|\'(?:\\.|[^\'\\])*\'',
        lambda match: ''.join('\n' if c == '\n' else ' ' for c in match[0]),
        source,
    )


def located(source, start, end, filename):
    line = source[:start].count('\n') + 1
    return f'#line {line} "{filename}"\n' + source[start:end] + '\n'


def block_end(source, start):
    text = masked(source)
    end = text.index('{', start) + 1
    depth = 1
    while depth:
        depth += (text[end] == '{') - (text[end] == '}')
        end += 1
    return end


def extract_function(source, name, filename):
    match = re.search(
        r'(?m)^[^\n;{}]*\b' + re.escape(name) +
        r'\s*\([^;{}]*\)[^;{}]*\{', masked(source))
    if not match:
        raise ValueError(f'definition of {name} not found in {filename}')
    return located(source, match.start(), block_end(source, match.start()), filename)


PARTS = (('thunks.inc', 'm68kemu_thunks.c', ['thunk_dos_Lock', 'm68k_curdir_before_free', 'thunk_dos_UnLock', 'thunk_dos_Examine', 'thunk_dos_Open', 'thunk_dos_Close',
                                             'anchor_locks_dropped', 'anchor_locks_retired',
                                             'thunk_dos_GetDeviceProc_m', 'thunk_dos_FreeDeviceProc_m',
                                             'thunk_dos_CurrentDir', 'thunk_dos_SetProgramDir']),
         ('gen.inc', 'm68kemu_thunks_gen.c', ['thunk_dos_DupLock', 'thunk_dos_ParentDir', 'thunk_dos_CreateDir',
                                              'thunk_dos_DupLockFromFH', 'thunk_dos_ParentOfFH',
                                              'thunk_dos_OpenFromLock', 'thunk_dos_AssignLock']),
         ('tasks.inc', 'm68kemu_tasks.c', ['m68k_home_done', 'm68k_main_home_borrowed', 'm68k_home_caller_set',
                                           'm68k_home_caller_done', 'm68k_native_process_forget',
                                           'create_proc', 'm68k_dos_CreateNewProc']))
# The handle helpers whose declarations the thunks see; the counted release
# and the helper for a lock of native's own are absent before the change
# (the test then fails at run time).
PROTOTYPES = ['m68k_bptr_out', 'm68k_lock_out', 'm68k_lock_current', 'm68k_lock_current_unchanged',
              'm68k_lock_borrowed', 'm68k_lock_retire', 'm68k_lock_in', 'm68k_lock_release',
              'm68k_lock_owned_last', 'm68k_lock_read', 'm68k_lock_current_in', 'm68k_lock_refused',
              'm68k_lock_read_refused', 'm68k_bptr_drop_native', 'm68k_lock_take_owned',
              'm68k_lock_native_freed', 'm68k_bptr_in', 'm68k_bptr_drop', 'm68k_fh_in', 'm68k_native_out']
OPTIONAL = {'m68k_lock_release', 'm68k_lock_native_freed', 'm68k_lock_owned_last', 'm68k_lock_take_owned', 'm68k_curdir_before_free',
            'm68k_fh_in'}


def _extract(root, output):
    filename = 'm68kemu_runtime.c'
    source = (root / filename).read_text(encoding='latin-1')
    start = source.index('\nULONG m68k_bptr_out(') + 1
    last = source.index('\nvoid m68k_bptr_drop(', start) + 1
    runtime = located(source, start, block_end(source, last), filename)
    if 'BPTR m68k_fh_in(' in source:
        runtime += extract_function(source, 'fh_refused_line', filename)
        runtime += extract_function(source, 'm68k_fh_in', filename)
    (output / 'runtime.inc').write_text(runtime, encoding='latin-1')

    header = (root / 'm68kemu_intern.h').read_text(encoding='latin-1')
    protos = []
    for name in PROTOTYPES:
        match = re.search(r'(?m)^\w+\s+' + re.escape(name) + r'\(struct M68KEmuContext \*ctx[^;]*\);', header)
        if not match:
            if name in OPTIONAL:
                continue
            raise ValueError(f'declaration of {name} not found in m68kemu_intern.h')
        protos.append(located(header, match.start(), match.end(), 'm68kemu_intern.h'))
    (output / 'protos.inc').write_text(''.join(protos), encoding='latin-1')

    defines = []
    for name in ('M68KEMU_LOCK_OWNED', 'M68KEMU_LOCK_BORROWED', 'M68KEMU_MAX_SHADOWS'):
        match = re.search(r'(?m)^[ \t]*#define ' + name + r'\b.*$', header)
        if not match:
            raise ValueError(f'#define {name} not found in m68kemu_intern.h')
        defines.append(located(header, match.start(), match.end(), 'm68kemu_intern.h'))
    offsets = (root / 'm68kemu_offsets.h').read_text(encoding='latin-1')
    match = re.search(r'(?m)^#define M68K_SIZEOF_PROCESS\b.*$', offsets)
    if not match:
        raise ValueError('#define M68K_SIZEOF_PROCESS not found in m68kemu_offsets.h')
    defines.append(located(offsets, match.start(), match.end(), 'm68kemu_offsets.h'))
    thunks = (root / 'm68kemu_thunks.c').read_text(encoding='latin-1')
    match = re.search(r'(?m)^#define SHADOW_DEVPROC\b.*$', thunks)
    if not match:
        raise ValueError('#define SHADOW_DEVPROC not found in m68kemu_thunks.c')
    defines.append(located(thunks, match.start(), match.end(), 'm68kemu_thunks.c'))
    (output / 'defines.inc').write_text(''.join(defines), encoding='latin-1')

    tasks = (root / 'm68kemu_tasks.c').read_text(encoding='latin-1')
    match = re.search(r'(?m)^struct M68KChild\n\{[^}]*\n\};$', tasks)
    if not match:
        raise ValueError('struct M68KChild not found in m68kemu_tasks.c')
    (output / 'child.inc').write_text(located(tasks, match.start(), match.end(), 'm68kemu_tasks.c'), encoding='latin-1')

    for inc, filename, names in PARTS:
        source = (root / filename).read_text(encoding='latin-1')
        (output / inc).write_text('\n'.join(extract_function(source, name, filename) for name in names),
                                  encoding='latin-1')


def run(args, output):
    output.mkdir(parents=True, exist_ok=True)
    _extract(args.source_root / 'rom/m68kemu', output)
    command = shlex.split(args.cc) + [
        '-std=gnu11', '-Wall', '-Wextra', '-Werror', '-Wno-unused-function', '-Wno-unused-parameter',
        '-g', '-O1', '-I' + str(output),
        str(Path(__file__).with_name('test_lock_handle_count.c')),
        '-o', str(output / 'test_lock_handle_count'),
    ]
    if args.sanitize:
        command += ['-fsanitize=address,undefined', '-fno-sanitize-recover=all']
    # Argument lists avoid a shell; the developer selects the compiler.
    subprocess.run(command, check=True)  # nosec B603
    env = os.environ.copy()
    env.setdefault('ASAN_OPTIONS', 'detect_leaks=0')
    # Execute only the test binary built above in the selected build directory.
    subprocess.run([str(output / 'test_lock_handle_count')], check=True, env=env)  # nosec B603


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--source-root', type=Path,
                        default=Path(__file__).resolve().parents[5])
    parser.add_argument('--build-dir', type=Path)
    parser.add_argument('--cc', default=os.environ.get('CC', 'cc'))
    parser.add_argument('--sanitize', action='store_true')
    args = parser.parse_args()
    if args.build_dir:
        run(args, args.build_dir.resolve())
    else:
        with tempfile.TemporaryDirectory(prefix='m68kemu-lock-handle-count-') as path:
            run(args, Path(path))


if __name__ == '__main__':
    main()
