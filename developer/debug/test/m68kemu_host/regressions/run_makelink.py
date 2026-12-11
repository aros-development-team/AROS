#!/usr/bin/env python3
"""Exercise the DOS MakeLink thunk with a native call recorder."""
# Copyright (C) 2026, The AROS Development Team. All rights reserved.
# Author: Michele Dipace (@kaffeine1)

import argparse
import os
from pathlib import Path
import re
import shlex
import subprocess  # nosec B404 - the developer selects the compiler
import tempfile
from textwrap import dedent, indent

from run_bitmap_result import extract_function


def prepare(root):
    bridge = root / 'rom/m68kemu'
    intern = bridge / 'm68kemu_intern.h'
    runtime = bridge / 'm68kemu_runtime.c'
    include = root / 'compiler/include'
    headers = (intern, include / 'dos/dos.h', include / 'exec/memory.h',
               include / 'exec/nodes.h')
    definitions = '\n'.join(path.read_text(encoding='latin-1') for path in headers)
    constants = ('M68KEMU_HANDLE_BASE', 'M68KEMU_MAX_HANDLES', 'M68KEMU_LOCK_OWNED',
                 'M68KEMU_LOCK_BORROWED', 'MEMB_CLEAR', 'MEMF_CLEAR', 'NT_MSGPORT',
                 'DOSTRUE', 'DOSFALSE', 'ERROR_REQUIRED_ARG_MISSING', 'ERROR_INVALID_LOCK',
                 'ERROR_DISK_FULL', 'SHARED_LOCK', 'EXCLUSIVE_LOCK')
    macros = [re.search(r'^[ \t]*#define[ \t]+' + name + r'\b.*$', definitions, re.M)[0]
              for name in constants]
    parts = [extract_function(intern, name) for name in ('m68k_to_host', 'm68k_in_mem')]
    parts += [extract_function(runtime, name) for name in (
        'm68k_bptr_out', 'm68k_lock_out', 'm68k_lock_borrowed', 'lock_memory_valid',
        'm68k_filelock_valid', 'm68k_lock_read', 'handle_slot_release', 'm68k_bptr_drop')]

    # Keep only this fixture's rows from each real table, in table order.
    for kind, path, lvos in (
            ('thunks', bridge / 'm68kemu_thunks.c', {132, 444}),
            ('gen_thunks', bridge / 'm68kemu_thunks_gen.c', {444})):
        suffix = '_gen' if kind == 'gen_thunks' else ''
        table = path.read_text().split(f'm68kemu_thunks_dos{suffix}[] = {{', 1)[1].split('};', 1)[0]
        rows = [(int(lvo), fn) for lvo, fn in re.findall(r'\{\s*(\d+),\s*(\w+)\s*\}', table)
                if int(lvo) in lvos]
        required = 444 if suffix else 132
        assert required in {lvo for lvo, _ in rows}, (path, rows)
        parts += [extract_function(path, fn) for _, fn in rows]
        entries = ''.join(f'    {{ {lvo}, {fn} }},\n' for lvo, fn in rows)
        parts.append(f'static const struct M68KThunkEntry fixture_{kind}[] = {{\n{entries}}};\n')

    # Retain the bridge's two search loops and match conditions. At the
    # point where it dispatches a match, return the value to the fixture.
    dispatch = (bridge / 'm68kemu_moira.cpp').read_text()
    parts.append('static IPTR dispatch(struct M68KEmuContext *ctx, '
                 'const struct M68KFakeLibBase *lib, ULONG lvo_offset, void *cpu)\n{\n')
    end = 0
    for kind in ('thunks', 'gen_thunks'):
        search = re.search(
            rf'(?m)^ +for \(ULONG j = 0; j < lib->num_{kind}; j\+\+\)\s*\{{\s*'
            rf'if \(lib->{kind}\[j\]\.lvo == lvo_offset && lib->{kind}\[j\]\.thunk\)\s*\{{',
            dispatch)
        assert search and search.start() >= end and (not end or 'return;' in dispatch[end:search.start()])
        end = search.end()
        parts.append(indent(dedent(search[0]), '    ') +
                     f'\n            return lib->{kind}[j].thunk(ctx, cpu);\n        }}\n    }}\n')
    parts.append('    abort();\n}\n')
    return '\n'.join(macros) + '\n', '\n'.join(parts)


def run(args, output):
    constants, thunks = prepare(args.source_root)
    output.mkdir(parents=True, exist_ok=True)
    (output / 'makelink_constants.inc').write_text(constants)
    (output / 'makelink_thunks.inc').write_text(thunks)
    if args.prepare_only:
        return
    binary = output / 'test_makelink'
    flags = ['-fsanitize=address,undefined', '-fno-sanitize-recover=all'] if args.sanitize else []
    subprocess.run(shlex.split(args.cc) + flags + [  # nosec B603 - developer-selected compiler argv
        '-std=c99', '-Wall', '-Wextra', '-Werror', '-Wno-unused-parameter',
        '-O1', '-g', '-I' + str(output),
        str(Path(__file__).with_name('test_makelink.c')), '-o', str(binary),
    ], check=True)
    subprocess.run([str(binary)], check=True)  # nosec B603 - the fixture built above


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--source-root', type=Path, default=Path(__file__).resolve().parents[5])
    parser.add_argument('--build-dir', type=Path)
    parser.add_argument('--cc', default=os.environ.get('CC', 'cc'))
    parser.add_argument('--prepare-only', action='store_true')
    parser.add_argument('--sanitize', action='store_true')
    args = parser.parse_args()
    if args.build_dir:
        run(args, args.build_dir.resolve())
    else:
        with tempfile.TemporaryDirectory(prefix='m68kemu-makelink-') as directory:
            run(args, Path(directory))


if __name__ == '__main__':
    main()
