#!/usr/bin/env python3
"""Run the Process pr_CurrentDir projection and CurrentDir sync regression."""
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


def prepare(root, output):
    bridge = root / 'rom/m68kemu'
    header = bridge / 'm68kemu_intern.h'
    offsets = bridge / 'm68kemu_offsets.h'
    runtime = bridge / 'm68kemu_runtime.c'
    shadow = bridge / 'm68kemu_shadow.c'
    tasks = bridge / 'm68kemu_tasks.c'
    thunks = bridge / 'm68kemu_thunks.c'
    generated = bridge / 'm68kemu_thunks_gen.c'

    header_text = header.read_text()
    offsets_text = offsets.read_text()
    shadow_text = shadow.read_text()

    constants = (
        definitions(header_text, (
            'M68KEMU_MAX_SHADOWS', 'M68KEMU_MAX_HANDLES', 'M68KEMU_HANDLE_BASE',
            'M68KEMU_MAX_TASKS',
            'M68KEMU_LOCK_OWNED', 'M68KEMU_LOCK_BORROWED', 'M68KEMU_FAULT_STUB',
        )) +
        definitions(offsets_text, (
            'M68K_SIZEOF_PROCESS', 'M68K_SIZEOF_CLI',
            'M68K_PR_MSGPORT', 'M68K_PR_CURRENTDIR',
            'M68K_PR_CIS', 'M68K_PR_COS', 'M68K_PR_CES',
            'M68K_PR_CLI', 'M68K_PR_ARGUMENTS',
            'M68K_CLI_DEFAULTSTACK', 'M68K_CLI_MODULE', 'M68K_CLI_COMMANDNAME',
            'M68K_TC_TRAPCODE', 'M68K_TC_TRAPALLOC', 'M68K_DEFAULT_TRAPALLOC',
        ))
    )
    (output / 'constants.inc').write_text(constants)

    runtime_text = runtime.read_text()
    tasks_text = tasks.read_text()

    prod = function(tasks, 'm68k_ts_find') + function(tasks, 'm68k_ts')
    for fn in ('m68k_bptr_out', 'm68k_bptr_in', 'm68k_lock_out', 'm68k_lock_taken',
               'lock_current_out', 'm68k_lock_current', 'm68k_lock_current_unchanged',
               'm68k_lock_borrowed', 'handle_slot_release', 'lock_slot_end', 'lock_hold_end',
               'm68k_lock_retire',
               'm68k_lock_native_freed', 'm68k_bptr_drop_native',
               'm68k_lock_take_owned',
               'm68k_lock_in', 'm68k_lock_release', 'm68k_lock_owned_last',
               'lock_memory_valid', 'm68k_filelock_valid', 'm68k_lock_read',
               'm68k_lock_current_in', 'lock_refused_line', 'm68k_lock_refused',
               'm68k_lock_read_refused'):
        if fn in ('m68k_lock_take_owned', 'm68k_lock_owned_last') and \
                not re.search(r'(?m)^BOOL\s+' + fn + r'\s*\(', runtime_text):
            continue
        # a lock lent to the program, or still used by a process of the
        # program, keeps its slot (m68kemu_tasks.c), when the tree has it
        if fn in ('m68k_lock_taken', 'lock_slot_end', 'lock_hold_end') and \
                not re.search(r'(?m)^(?:static\s+void|ULONG)\s+' + fn + r'\s*\(', runtime_text):
            continue
        if fn == 'lock_slot_end':
            prod += 'BOOL m68k_lock_in_use(struct M68KEmuContext *ctx, BPTR b, BOOL taken);\n'
        prod += function(runtime, fn)

    prod += function(shadow, 'm68k_process_streams')
    for fn in ('m68k_process_curdir', 'm68k_process_curdir_selected'):
        if re.search(r'(?m)^void\s+' + fn + r'\s*\(', shadow_text):
            prod += function(shadow, fn)

    prod += function(thunks, 'shadow_register')
    prod += function(thunks, 'shadow_lookup')
    prod += function(thunks, 'shadow_remove')
    prod += function(thunks, 'm68k_process_of')
    if re.search(r'(?m)^static\s+void\s+m68k_curdir_before_free\s*\(', thunks.read_text()):
        prod += function(thunks, 'm68k_curdir_before_free')
    prod += function(thunks, 'thunk_dos_UnLock')
    prod += function(thunks, 'thunk_dos_CurrentDir')
    prod += function(thunks, 'thunk_dos_DoPkt')
    prod += function(thunks, 'thunk_dos_Lock')
    prod += function(generated, 'thunk_dos_DupLock')

    child_match = re.search(r'(?m)^struct M68KChild\n\{[^}]*\n\};$', tasks_text)
    if not child_match:
        raise ValueError(f'{tasks}: struct M68KChild not found')
    child_line = tasks_text[:child_match.start()].count('\n') + 1
    prod += f'#line {child_line} "{tasks.name}"\n' + child_match.group(0) + '\n'

    if re.search(r'(?m)^BOOL\s+m68k_lock_in_use\s*\(', tasks_text):
        prod += function(tasks, 'lock_used_by')
        prod += function(tasks, 'm68k_lock_in_use')
    for fn in ('m68k_ts_main', 'm68k_home_done', 'm68k_home_caller_set',
               'm68k_home_caller_done', 'child_entry', 'proc_name',
               'm68k_forget_entry', 'm68k_process_forget', 'm68k_native_process_forget',
               'create_proc', 'm68k_dos_CreateNewProc', 'm68k_dos_CreateProc'):
        prod += function(tasks, fn)

    (output / 'production.inc').write_text(prod)


def run(args, output):
    output.mkdir(parents=True, exist_ok=True)
    prepare(args.source_root, output)
    if args.prepare_only:
        return 0
    exe = output / 'test_process_curdir'
    command = shlex.split(args.cc) + [
        '-std=c99', '-Wall', '-Wextra', '-Werror', '-Wno-unused-parameter',
        '-Wno-unused-function', '-Wno-sign-compare', '-g', '-O1', '-I' + str(output),
        str(Path(__file__).with_name('test_process_curdir.c')), '-o', str(exe),
    ]
    if args.sanitize:
        command += ['-fsanitize=address,undefined', '-fno-sanitize-recover=all']
    subprocess.run(command, check=True)  # nosec B603 - developer-selected compiler or fixture
    return subprocess.run([exe]).returncode  # nosec B603 - developer-selected compiler or fixture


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
    with tempfile.TemporaryDirectory(prefix='m68kemu-test_process_curdir-') as path:
        return run(args, Path(path))


if __name__ == '__main__':
    raise SystemExit(main())
