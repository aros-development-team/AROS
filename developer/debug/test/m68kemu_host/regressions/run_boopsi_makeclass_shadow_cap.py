#!/usr/bin/env python3
"""Compile and run the focused m68k_MakeClass / m68k_class_of shadow-cap host regression test."""
# Copyright (C) 2026, The AROS Development Team. All rights reserved.

import argparse
import os
from pathlib import Path
import re
import shlex
import subprocess  # nosec B404
import tempfile


def extract_function(source, name, filename):
    masked = re.sub(
        r'//[^\n]*|/\*[\s\S]*?\*/|"(?:\\.|[^"\\])*"|\'(?:\\.|[^\'\\])*\'',
        lambda m: ''.join('\n' if c == '\n' else ' ' for c in m[0]),
        source,
    )
    match = re.search(
        r'(?m)^[^\s;{}][^\n;{}]*\b' + re.escape(name) + r'\s*\([^;{}]*\)[^;{}]*\{',
        masked,
    )
    if not match:
        raise ValueError(f'definition of {name} not found in {filename}')
    end = masked.index('{', match.start()) + 1
    depth = 1
    while depth:
        depth += (masked[end] == '{') - (masked[end] == '}')
        end += 1
    line = source[:match.start()].count('\n') + 1
    return f'#line {line} "{filename}"\n' + source[match.start():end] + '\n'


def extract_define(source, name, filename):
    match = re.search(r'(?m)^\s*#define\s+' + re.escape(name) + r'\b.*$', source)
    if not match:
        raise ValueError(f'#define {name} not found in {filename}')
    line = source[:match.start()].count('\n') + 1
    return f'#line {line} "{filename}"\n' + match[0].strip() + '\n'


def run(args, output):
    output.mkdir(parents=True, exist_ok=True)
    intern = (args.source_root / 'rom/m68kemu/m68kemu_intern.h').read_text(encoding='latin-1')
    thunks = (args.source_root / 'rom/m68kemu/m68kemu_thunks.c').read_text(encoding='latin-1')
    boopsi = (args.source_root / 'rom/m68kemu/m68kemu_boopsi.c').read_text(encoding='latin-1')

    (output / 'intern.inc').write_text('\n'.join(
        extract_function(intern, n, 'm68kemu_intern.h')
        for n in ('m68k_in_mem', 'm68k_read32', 'm68k_write_allowed', 'm68k_write16', 'm68k_write32')
    ), encoding='latin-1')

    shadow_ops = '\n'.join(
        extract_function(thunks, n, 'm68kemu_thunks.c')
        for n in ('shadow_register', 'shadow_lookup', 'shadow_remove')
    ).replace('void *shadow_lookup(', 'static void *shadow_lookup_raw(', 1)
    shadow_ops += '\nstatic AnyPtr shadow_lookup(struct M68KEmuContext *ctx, ULONG m68k_addr) { return AnyPtr(shadow_lookup_raw(ctx, m68k_addr)); }\n'
    (output / 'shadow_ops.inc').write_text(shadow_ops, encoding='latin-1')

    defs = [extract_define(boopsi, n, 'm68kemu_boopsi.c')
            for n in ('SHADOW_BCLASS', 'O_BODY', 'CL_SIZE', 'CL_ENTRY', 'CL_ID')]
    names = ['native_to_m68k', 'class_slot', 'class_room', 'class_drop', 'class_rec',
             'class_body', 'm68k_class_of', 'm68k_MakeClass', 'm68k_FreeClass']
    if re.search(r'\bmirror_free\s*\(', boopsi):
        names.insert(names.index('class_body'), 'mirror_free')   # class_body calls it where it exists
    fns = [extract_function(boopsi, n, 'm68kemu_boopsi.c') for n in names]
    (output / 'boopsi.inc').write_text('\n'.join(defs + fns), encoding='latin-1')

    binary = output / 'test_boopsi_makeclass_shadow_cap'
    cmd = shlex.split(args.cxx) + [
        '-std=c++17', '-Wall', '-Wextra', '-Werror', '-Wno-unused-function',
        '-Wno-missing-field-initializers', '-g', '-O1',
        '-I' + str(output),
        str(Path(__file__).with_name('test_boopsi_makeclass_shadow_cap.cpp')),
        '-o', str(binary),
    ]
    if args.sanitize:
        cmd += ['-fsanitize=address,undefined', '-fno-sanitize-recover=all']
    subprocess.run(cmd, check=True)  # nosec B603
    env = os.environ.copy()
    env.setdefault('ASAN_OPTIONS', 'detect_leaks=0')
    res = subprocess.run([str(binary)], env=env)  # nosec B603
    return res.returncode


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--source-root', type=Path, default=Path(__file__).resolve().parents[5])
    parser.add_argument('--build-dir', type=Path)
    parser.add_argument('--cxx', default=os.environ.get('CXX', 'c++'))
    parser.add_argument('--sanitize', action='store_true')
    args = parser.parse_args()
    if args.build_dir:
        raise SystemExit(run(args, args.build_dir.resolve()))
    with tempfile.TemporaryDirectory(prefix='m68kemu-makeclass-cap-') as path:
        raise SystemExit(run(args, Path(path)))


if __name__ == '__main__':
    main()
