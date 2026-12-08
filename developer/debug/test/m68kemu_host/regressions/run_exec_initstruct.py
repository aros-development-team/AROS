#!/usr/bin/env python3
"""Build the exec InitStruct regression with the production table decoder."""
# Copyright (C) 2026, The AROS Development Team. All rights reserved.
# Author: Michele Dipace (@kaffeine1)

import argparse
import os
from pathlib import Path
import re
import shlex
import subprocess  # nosec B404 - the developer selects a compiler
import tempfile

from run_exec_ports import function


def prepare(root, output):
    bridge = root / 'rom/m68kemu'
    intern = bridge / 'm68kemu_intern.h'
    library = bridge / 'm68kemu_m68klib.c'
    source = [function(intern, name) for name in (
        'm68k_in_mem', 'm68k_read16', 'm68k_read32', 'm68k_write_allowed',
        'm68k_guest_write_guarded', 'm68k_write16', 'm68k_write32')]
    source.append(function(library, 'm68k_init_struct'))
    if 'M68KEmu_InitStruct(' in library.read_text():
        source.append(function(library, 'M68KEmu_InitStruct'))

    startup = function(bridge / 'm68kemu_run.c', 'setup_and_execute')
    if not re.search(r'm68kemu_thunks_exec,\s*m68kemu_thunks_exec_count,\s*'
                     r'm68kemu_thunks_exec_gen,\s*m68kemu_thunks_exec_gen_count', startup):
        raise ValueError('exec no longer installs these manual and generated tables')
    dispatch = (bridge / 'm68kemu_moira.cpp').read_text(encoding='latin1')
    manual = dispatch.index('lib->thunks[j].lvo == lvo_offset && lib->thunks[j].thunk')
    generated = dispatch.index('lib->gen_thunks[j].lvo == lvo_offset && lib->gen_thunks[j].thunk', manual)
    missing = dispatch.index('/* Unimplemented LVO', generated)
    if 'setD(0, 0);' not in dispatch[missing:dispatch.index('return;', missing)]:
        raise ValueError('the missing-vector path no longer returns zero')

    # Keep only the real -78 row from each table. Empty projections model
    # a lookup miss on the base, including its zero result in D0.
    for filename, table in (('m68kemu_thunks.c', 'm68kemu_thunks_exec'),
                            ('m68kemu_thunks_gen.c', 'm68kemu_thunks_exec_gen')):
        path = bridge / filename
        text = path.read_text(encoding='latin1')
        body = re.search(r'^const struct M68KThunkEntry ' + table +
                         r'\[\] = \{(.*?)^\};', text, re.M | re.S)[1]
        row = re.search(r'^[ \t]*\{\s*78,\s*(\w+)\s*\},', body, re.M)
        if row and row[1] != 'NULL':
            source.append(function(path, row[1]))
        source.append(f'static const struct M68KThunkEntry {table}[] = {{\n')
        if row:
            source.append(row[0] + '\n')
        source.append('    { 0, NULL }\n};\n')

    output.mkdir(parents=True, exist_ok=True)
    (output / 'exec_initstruct.inc').write_text(''.join(source))


def run(args, output):
    prepare(args.source_root, output)
    if args.prepare_only:
        return
    command = shlex.split(args.cc) + [
        '-std=c99', '-Wall', '-Wextra', '-Werror', '-Wno-unused-function',
        '-g', '-O1', '-I' + str(output), str(Path(__file__).with_name('test_exec_initstruct.c')),
        '-o', str(output / 'test_exec_initstruct')]
    if args.sanitize:
        command += ['-fsanitize=address,undefined', '-fno-sanitize-recover=all']
    subprocess.run(command, check=True)  # nosec B603 - explicit compiler argv
    env = os.environ.copy()
    env.setdefault('ASAN_OPTIONS', 'detect_leaks=0')
    subprocess.run([str(output / 'test_exec_initstruct')], check=True, env=env)  # nosec B603


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--source-root', type=Path, default=Path(__file__).resolve().parents[5])
    parser.add_argument('--build-dir', type=Path)
    parser.add_argument('--cc', default=os.environ.get('CC', 'cc'))
    parser.add_argument('--sanitize', action='store_true')
    parser.add_argument('--prepare-only', action='store_true')
    args = parser.parse_args()
    if args.build_dir:
        run(args, args.build_dir.resolve())
    else:
        with tempfile.TemporaryDirectory(prefix='m68kemu-initstruct-') as path:
            run(args, Path(path))


if __name__ == '__main__':
    main()
