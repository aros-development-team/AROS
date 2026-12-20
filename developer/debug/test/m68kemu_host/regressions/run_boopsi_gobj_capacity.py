#!/usr/bin/env python3
"""Compile and run the focused BOOPSI guest-owned object capacity host regression test."""
# Copyright (C) 2026, The AROS Development Team. All rights reserved.

import argparse
import os
from pathlib import Path
import re
import shlex
import subprocess  # nosec B404 - developer selects compiler
import tempfile

from run_guest_objects import extract_struct
from run_guest_objects import write_guest_new_fields, write_previous


def _mask_c(source):
    return re.sub(
        r'//[^\n]*|/\*[\s\S]*?\*/|"(?:\\.|[^"\\])*"|\'(?:\\.|[^\'\\])*\'',
        lambda m: ''.join('\n' if c == '\n' else ' ' for c in m[0]),
        source,
    )


def extract_function(source, name, filename):
    masked = _mask_c(source)
    matches = [
        m for m in re.finditer(
            r'(?m)^(?=[A-Za-z_])[^\n;{}]*\b' + re.escape(name) + r'\s*\([^;{}]*\)[^;{}]*\{',
            masked,
        )
        if masked[:m.start()].count('{') == masked[:m.start()].count('}')
    ]
    if len(matches) != 1:
        raise ValueError(f'expected one top-level definition of {name} in {filename}, got {len(matches)}')
    match = matches[0]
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


def extract_hook(source, name, filename):
    masked = _mask_c(source)
    matches = [
        m for m in re.finditer(r'(?m)^AROS_UFH3\(static IPTR, ' + re.escape(name) + r',$', masked)
        if masked[:m.start()].count('{') == masked[:m.start()].count('}')
    ]
    if len(matches) != 1:
        raise ValueError(f'expected one top-level hook {name} in {filename}, got {len(matches)}')
    match = matches[0]
    end = masked.index('{', match.start()) + 1
    depth = 1
    while depth:
        depth += (masked[end] == '{') - (masked[end] == '}')
        end += 1
    line = source[:match.start()].count('\n') + 1
    return f'#line {line} "{filename}"\n' + source[match.start():end] + '\n'


def prepare(args, output):
    output.mkdir(parents=True, exist_ok=True)
    intern = (args.source_root / 'rom/m68kemu/m68kemu_intern.h').read_text(encoding='latin-1')
    boopsi = (args.source_root / 'rom/m68kemu/m68kemu_boopsi.c').read_text(encoding='latin-1')

    blocked = bool(re.search(r'^\s*#define\s+M68KEMU_GOBJ_BLOCK\b', intern, re.M))

    consts = []
    if blocked:
        for name in ('M68KEMU_GOBJ_BLOCK', 'M68KEMU_GOBJ_BLOCKS', 'M68KEMU_MAX_GOBJS'):
            consts.append(extract_define(intern, name, 'm68kemu_intern.h'))
    else:
        consts.append(extract_define(intern, 'M68KEMU_MAX_GOBJS', 'm68kemu_intern.h'))
    if re.search(r'^\s*#define\s+M68KEMU_CLASS_BLOCKS\b', intern, re.M):
        # m68k_boopsi_cleanup also gives back the class record blocks
        consts.append(extract_define(intern, 'M68KEMU_CLASS_BLOCKS', 'm68kemu_intern.h'))
    (output / 'gobj_constants.inc').write_text('\n'.join(consts), encoding='latin-1')

    intern_parts = [extract_function(intern, n, 'm68kemu_intern.h')
                    for n in ('m68k_in_mem', 'm68k_read32', 'm68k_write_allowed', 'm68k_write32')]
    (output / 'intern.inc').write_text('\n'.join(intern_parts), encoding='latin-1')
    write_previous(args.source_root, output)
    write_guest_new_fields(intern, output)

    boopsi_defs = ['SHADOW_BOBJ', 'SHADOW_BCLASS', 'O_HEADER', 'CL_ENTRY', 'CL_SIZE']
    boopsi_fns = ['mirror_free']
    if blocked:
        boopsi_fns += ['gobj_block', 'gobj_slot', 'gobj_room', 'gobj_drop_at']
    boopsi_fns += [
        'guest_owned', 'guest_own', 'guest_disown', 'M68KEmu_GuestObjectsFreed', 'guest_class_gone',
        'guest_withheld_said', 'M68KEmu_GuestValue', 'reads_attrs', 'guest_list_withheld',
        'native_super_list', 'shadow_typed', 'guest_class', 'guest_method',
        'thunk_boopsi_dispatch', 'm68k_NewObjectA', 'm68k_DisposeObject',
        'm68k_SetAttrsA', 'm68k_GetAttr', 'm68k_boopsi_cleanup', 'tags_out',
    ]
    boopsi_parts = [extract_define(boopsi, n, 'm68kemu_boopsi.c') for n in boopsi_defs]
    dispatch = boopsi_fns.index('thunk_boopsi_dispatch')
    boopsi_fns[dispatch:dispatch] = [
        name for name in ('native_to_m68k', 'finish_object_dispose', 'object_dispose_active',
                         'guest_in_new', 'object_tags_in')
        if re.search(r'^static [^\n]*\b' + name + r'\s*\(', boopsi, re.M)
    ]
    dispatch = boopsi_fns.index('thunk_boopsi_dispatch')
    boopsi_fns[dispatch:dispatch] = ['m68k_tag_item', 'head_in_ram', 'previous_in', 'previous_out']
    boopsi_parts += [extract_function(boopsi, n, 'm68kemu_boopsi.c') for n in boopsi_fns]
    boopsi_parts.append(extract_struct(boopsi, 'MethodShadows', 'm68kemu_boopsi.c'))
    boopsi_parts.append(extract_hook(boopsi, 'm68k_class_hook', 'm68kemu_boopsi.c'))
    boopsi_parts.append(extract_function(boopsi, 'm68k_NextObject', 'm68kemu_boopsi.c'))
    (output / 'boopsi.inc').write_text('\n'.join(boopsi_parts), encoding='latin-1')


def run(args, output):
    prepare(args, output)
    if args.prepare_only:
        return 0
    binary = output / 'test_boopsi_gobj_capacity'
    cmd = shlex.split(args.cxx) + [
        '-std=c++17', '-Wall', '-Wextra', '-Werror', '-Wno-unused-function',
        '-Wno-missing-field-initializers', '-g', '-O1',
        '-I' + str(output),
        str(Path(__file__).with_name('test_boopsi_gobj_capacity.cpp')),
        '-o', str(binary),
    ]
    if args.sanitize:
        cmd += ['-fsanitize=address,undefined', '-fno-sanitize-recover=all']
    subprocess.run(cmd, check=True)  # nosec B603 - developer-selected compiler argv
    env = os.environ.copy()
    env.setdefault('ASAN_OPTIONS', 'detect_leaks=0')
    res = subprocess.run([str(binary)], env=env)  # nosec B603 - binary built above
    return res.returncode


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--source-root', type=Path, default=Path(__file__).resolve().parents[5])
    parser.add_argument('--build-dir', type=Path)
    parser.add_argument('--cxx', default=os.environ.get('CXX', 'c++'))
    parser.add_argument('--sanitize', action='store_true')
    parser.add_argument('--prepare-only', action='store_true',
                        help='write the extracted sources and stop: no compiler, no run')
    args = parser.parse_args()
    if args.build_dir:
        raise SystemExit(run(args, args.build_dir.resolve()))
    with tempfile.TemporaryDirectory(prefix='m68kemu-gobj-cap-') as path:
        raise SystemExit(run(args, Path(path)))


if __name__ == '__main__':
    main()
