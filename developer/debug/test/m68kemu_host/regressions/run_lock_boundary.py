#!/usr/bin/env python3
"""Compile the file-lock handle boundary: only an owned lock reaches native UnLock."""
# Copyright (C) 2026, The AROS Development Team. All rights reserved.
# The handle table and lock helpers come verbatim from m68kemu_runtime.c,
# the Lock, UnLock and CurrentDir thunks from m68kemu_thunks.c, DupLock,
# ParentDir and GetProgramDir from m68kemu_thunks_gen.c, with native DOS
# replaced by opaque tokens: valid lock routes and NULL keep working, and a
# released, foreign, program-memory or unaligned value never reaches native
# UnLock. No AROS SDK, Moira checkout or emulated machine is needed.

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


def extract_struct(source, name, filename):
    match = re.search(r'(?m)^struct ' + re.escape(name) + r'\n\{[^}]*\n\};$', source)
    if not match:
        raise ValueError(f'struct {name} not found in {filename}')
    return located(source, match.start(), match.end(), filename)


def extract_define(source, name, filename):
    match = re.search(r'(?m)^#define ' + re.escape(name) + r'\b.*$', source)
    if not match:
        raise ValueError(f'#define {name} not found in {filename}')
    return located(source, match.start(), match.end(), filename)


def extract_body(source, start, name, filename):
    """From start to the end of the first brace block after it."""
    masked = re.sub(
        r'//[^\n]*|/\*[\s\S]*?\*/|"(?:\\.|[^"\\])*"|\'(?:\\.|[^\'\\])*\'',
        lambda match: ''.join('\n' if c == '\n' else ' ' for c in match[0]),
        source,
    )
    end = masked.index('{', start) + 1
    depth = 1
    while depth:
        depth += (masked[end] == '{') - (masked[end] == '}')
        end += 1
    return located(source, start, end, filename)


KINDS = {'function': extract_function}

PARTS = (('runtime.inc', 'm68kemu_runtime.c', ['m68k_bptr_out', 'm68k_lock_out', 'm68k_lock_in', 'm68k_lock_refused', 'm68k_bptr_drop_native', 'm68k_bptr_in', 'm68k_native_out', 'm68k_bptr_drop']),
         ('thunks.inc', 'm68kemu_thunks.c', ['thunk_dos_Lock', 'thunk_dos_UnLock', 'thunk_dos_CurrentDir', 'anchor_locks_retired']),
         ('gen.inc', 'm68kemu_thunks_gen.c', ['thunk_dos_DupLock', 'thunk_dos_ParentDir', 'thunk_dos_OpenFromLock', 'thunk_dos_GetProgramDir', 'thunk_dos_AssignLock']))
OPTIONAL = {'m68k_lock_out', 'm68k_lock_in', 'm68k_lock_refused', 'm68k_bptr_drop_native', 'anchor_locks_retired'}   # absent before the change: the test then fails


def run(args, output):
    output.mkdir(parents=True, exist_ok=True)
    root = args.source_root / 'rom/m68kemu'
    thunks = (root / 'm68kemu_thunks.c').read_text(encoding='latin-1')
    gen = (root / 'm68kemu_thunks_gen.c').read_text(encoding='latin-1')
    thunkgen = (root / 'm68kemu_thunkgen.py').read_text(encoding='utf-8')
    if 'm68k_lock_in' in thunks:   # the DoPkt route, other assigns and thunk generator, checked in the source
        for text, needle, what in (
                (thunks, 'BPTR l = m68k_lock_in(ctx, a1, &ok);   /* as UnLock */', 'DoPkt ACTION_FREE_LOCK is not gated'),
                (thunks, '        UnLock(l);\n        m68k_bptr_drop(ctx, a1);   /* released as by UnLock */\n        return DOSTRUE;', 'DoPkt ACTION_FREE_LOCK does not release the handle'),
                (gen, 'BOOL _ok = AssignAdd(arg_name, arg_lock);\n    if (_ok && arg_lock)\n        m68k_bptr_drop_native(ctx, arg_lock);', 'AssignAdd keeps the handle'),
                (gen, 'BOOL _ok = AssignAddToList(arg_name, arg_lock, arg_position);\n    if (_ok && arg_lock)\n        m68k_bptr_drop_native(ctx, arg_lock);', 'AssignAddToList keeps the handle'),
                (thunkgen, 'LOCK_RETURN_FUNCTIONS = {', 'm68kemu_thunkgen.py lacks LOCK_RETURN_FUNCTIONS'),
                (thunkgen, 'LOCK_CONSUME_ARGS = {', 'm68kemu_thunkgen.py lacks LOCK_CONSUME_ARGS')):
            if needle not in text:
                raise ValueError(what)
    tasks = (root / 'm68kemu_tasks.c').read_text(encoding='latin-1')
    if 'm68k_bptr_drop_native' in thunks:   # native teardown and process transfer, checked in the source
        for text, needle, n, what in (
                (thunks, 'if ((dp->dvp_Flags & DVPF_UNLOCK) && dp->dvp_Lock)   /* only its own lock goes, never a shared process lock */\n                m68k_bptr_drop_native(ctx, dp->dvp_Lock);\n            FreeDeviceProc(dp);', 1, 'FreeDeviceProc is not bound to DVPF_UNLOCK'),
                (thunks, 'if (prev && (prev->dvp_Flags & DVPF_UNLOCK) && prev->dvp_Lock)   /* GetDeviceProc frees prev\'s own lock */\n        m68k_bptr_drop_native(ctx, prev->dvp_Lock);\n    dp = GetDeviceProc(', 1, 'GetDeviceProc(prev) keeps the freed lock'),
                (thunks, 'anchor_locks_dropped(ctx, ctx->anchors[i].native);\n        MatchEnd(ctx->anchors[i].native);', 2, 'MatchFirst/MatchEnd keep the chain locks'),
                (thunks, 'struct TagItem wrap[2] = { { SYS_CliNumPtr, (IPTR)&witness }, { TAG_MORE, (IPTR)tags } };', 1, 'SystemTagList has no launch witness'),
                (thunks, '    if (witness != -1)   /* the shell ran', 1, 'SystemTagList does not go by the witness'),
                (thunks, 'while (p && items < 256 && guard++ < 2048)', 1, 'the SYS_CliNumPtr scan goes past the converted list'),
                (tasks, 'm68k_bptr_drop_native(ctx, dir_b);', 2, 'CreateNewProc keeps NP_CurrentDir'),
                (tasks, 'm68k_bptr_drop_native(ctx, home_b);', 2, 'CreateNewProc keeps NP_HomeDir'),
                (tasks, 'if (tag == NP_CurrentDir ? !dir_given : !home_given)', 1, 'CreateNewProc does not go by the first tag')):
            if text.count(needle) != n:
                raise ValueError(what)
    have = True
    for inc, filename, names in PARTS:
        source = (root / filename).read_text(encoding='latin-1')
        text = []
        for name in names:
            try:
                text.append(extract_function(source, name, filename))
            except ValueError:
                if name not in OPTIONAL:
                    raise
                have = False
        (output / inc).write_text('\n'.join(text), encoding='latin-1')
    command = shlex.split(args.cxx) + [
        '-std=c++17', '-Wall', '-Wextra', '-Werror', '-Wno-unused-function', '-Wno-unused-parameter',
        '-g', '-O1', '-I' + str(output),
        str(Path(__file__).with_name('test_lock_boundary.cpp')),
        '-o', str(output / 'test_lock_boundary'),
    ]
    if args.sanitize:
        command += ['-fsanitize=address,undefined', '-fno-sanitize-recover=all']
    if not have:
        command += ['-DNO_LOCK_BOUNDARY']
    # Argument lists avoid a shell; the developer selects the compiler.
    subprocess.run(command, check=True)  # nosec B603
    env = os.environ.copy()
    env.setdefault('ASAN_OPTIONS', 'detect_leaks=0')
    # Execute only the test binary built above in the selected build directory.
    subprocess.run([str(output / 'test_lock_boundary')], check=True, env=env)  # nosec B603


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
        with tempfile.TemporaryDirectory(prefix='m68kemu-lock-boundary-') as path:
            run(args, Path(path))


if __name__ == '__main__':
    main()
