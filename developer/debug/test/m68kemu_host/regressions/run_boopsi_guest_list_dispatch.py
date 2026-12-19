#!/usr/bin/env python3
"""Compile and run the focused BOOPSI guest-object OM_ADDTAIL/OM_REMOVE dispatch host test."""
# Copyright (C) 2026, The AROS Development Team. All rights reserved.

import argparse
import os
from pathlib import Path
import re
import shlex
import subprocess  # nosec B404 - developer selects compiler
import tempfile

from run_guest_objects import extract_struct
from run_guest_objects import extract_optional_function, write_guest_new_fields, write_previous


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
    match = re.search(r'(?m)^#define ' + re.escape(name) + r'\b.*$', source)
    if not match:
        raise ValueError(f'#define {name} not found in {filename}')
    line = source[:match.start()].count('\n') + 1
    return f'#line {line} "{filename}"\n' + source[match.start():match.end()] + '\n'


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


KINDS = {'struct': extract_struct,
         'define': extract_define, 'function': extract_function,
         'optional': extract_optional_function, 'hook': extract_hook}

PARTS = {
    'intern.inc': ('m68kemu_intern.h', [
        ('function', 'm68k_in_mem'),
        ('function', 'm68k_read32'),
        ('function', 'm68k_write_allowed'),
        ('function', 'm68k_write32'),
    ]),
    'boopsi.inc': ('m68kemu_boopsi.c', [
        ('define', 'SHADOW_BOBJ'),
        ('define', 'SHADOW_BCLASS'),
        ('define', 'O_HEADER'),
        ('define', 'CL_ENTRY'),
        ('define', 'CL_SIZE'),
        ('function', 'mirror_free'),
        ('function', 'gobj_block'),
        ('function', 'gobj_slot'),
        ('function', 'gobj_room'),
        ('function', 'gobj_drop_at'),
        ('function', 'guest_owned'),
        ('function', 'guest_own'),
        ('function', 'guest_disown'),
        ('function', 'guest_withheld_said'),
        ('function', 'reads_attrs'),
        ('function', 'guest_list_withheld'),
        ('function', 'native_super_list'),
        ('function', 'shadow_typed'),
        ('function', 'guest_class'),
        ('function', 'guest_method'),
        ('optional', 'object_tags_in'),
        ('function', 'native_to_m68k'),
        ('function', 'finish_object_dispose'),
        ('function', 'object_dispose_active'),
        ('function', 'm68k_tag_item'),
        ('function', 'head_in_ram'),
        ('function', 'previous_in'),
        ('function', 'previous_out'),
        ('function', 'thunk_boopsi_dispatch'),
        ('function', 'm68k_NewObjectA'),
        ('function', 'tags_out'),
        ('struct', 'MethodShadows'),
        ('hook', 'm68k_class_hook'),
        ('function', 'm68k_NextObject'),
    ]),
}


def prepare(args, output):
    output.mkdir(parents=True, exist_ok=True)
    write_previous(args.source_root, output)
    write_guest_new_fields((args.source_root / 'rom/m68kemu/m68kemu_intern.h').read_text(encoding='latin-1'), output)
    for inc, (filename, parts) in PARTS.items():
        source = (args.source_root / 'rom/m68kemu' / filename).read_text(encoding='latin-1')
        if inc == 'boopsi.inc' and re.search(r'^static BOOL guest_in_new\s*\(', source, re.M):
            dispatch = parts.index(('function', 'thunk_boopsi_dispatch'))
            parts = parts[:dispatch] + [('function', 'guest_in_new')] + parts[dispatch:]
        text = [KINDS[kind](source, name, filename) for kind, name in parts]
        (output / inc).write_text('\n'.join(text), encoding='latin-1')


def run(args, output):
    prepare(args, output)
    if args.prepare_only:
        return 0
    binary = output / 'test_boopsi_guest_list_dispatch'
    cmd = shlex.split(args.cxx) + [
        '-std=c++17', '-Wall', '-Wextra', '-Werror', '-Wno-unused-function',
        '-Wno-missing-field-initializers', '-g', '-O1',
        '-I' + str(output),
        str(Path(__file__).with_name('test_boopsi_guest_list_dispatch.cpp')),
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
    with tempfile.TemporaryDirectory(prefix='m68kemu-boopsi-guest-list-') as path:
        raise SystemExit(run(args, Path(path)))


if __name__ == '__main__':
    main()
