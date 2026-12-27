#!/usr/bin/env python3
"""Compile the 68k class layout of m68kemu_boopsi.c, wired through NewObjectA, SetAttrsA and DisposeObject."""
# Copyright (C) 2026, The AROS Development Team. All rights reserved.
# class_body, mirror_free, native_base, sync_gadget, m68k_object_of,
# forget_object, NewObjectA, SetAttrsA and DisposeObject come verbatim from
# m68kemu_boopsi.c (the readers from m68kemu_intern.h); the test checks that m68k_MakeClass still derives a
# class's instance offset and body from class_body as the fixture does.
# No AROS SDK, Moira checkout or emulated machine is needed.

import argparse
import os
from pathlib import Path
import re
import shlex
import subprocess  # nosec B404 - this developer test must run a compiler
import tempfile

from run_guest_objects import write_guest_new_fields, write_previous


def extract_function(source, name, filename='m68kemu_boopsi.c'):
    masked = re.sub(
        r'//[^\n]*|/\*[\s\S]*?\*/|"(?:\\.|[^"\\])*"|\'(?:\\.|[^\'\\])*\'',
        lambda match: ''.join('\n' if c == '\n' else ' ' for c in match[0]),
        source,
    )
    match = re.search(
        r'(?m)^[^\n;{}]*\b' + re.escape(name) +
        r'\s*\([^;{}]*\)[^;{}]*\{', masked)
    if not match:
        raise ValueError(f'definition of {name} not found')
    end = masked.index('{', match.start()) + 1
    depth = 1
    while depth:
        depth += (masked[end] == '{') - (masked[end] == '}')
        end += 1
    line = source[:match.start()].count('\n') + 1
    return f'#line {line} "{filename}"\n' + source[match.start():end] + '\n'


def extract_define(source, name):
    match = re.search(r'(?m)^#define ' + re.escape(name) + r'\b.*$', source)
    if not match:
        raise ValueError(f'#define {name} not found')
    return match[0] + '\n'


def run(args, output):
    source = (args.source_root / 'rom/m68kemu/m68kemu_boopsi.c').read_text(encoding='latin-1')
    for needle in ('    off = class_body(ctx, cl->cl_Super);', '    m68k_write16(ctx, mc + 32, off);',
                   '    rec->body = (off + size + 3) & ~3;'):
        if needle not in source:
            raise ValueError(f'm68k_MakeClass no longer has: {needle.strip()}')
    intern = (args.source_root / 'rom/m68kemu/m68kemu_intern.h').read_text(encoding='latin-1')
    text = [extract_function(intern, name, 'm68kemu_intern.h') for name in ('m68k_in_mem', 'm68k_read32', 'm68k_write_allowed', 'm68k_write16', 'm68k_write32')]
    tags = (args.source_root / 'compiler/include/utility/tagitem.h').read_text(encoding='latin-1')
    tags = re.sub(r'/\*.*?\*/', '', tags, flags=re.S)
    text += [extract_define(tags, name) for name in ('TAG_MORE', 'TAG_SKIP', 'TAG_IGNORE')]
    text += [extract_define(source, name) for name in ('SHADOW_BOBJ', 'O_HEADER', 'O_BODY', 'G_GADGETID')]
    if re.search(r'^static BOOL guest_owned\s*\(', source, re.M):   # when guest-owned BOOPSI helpers are also present
        text += [extract_define(source, name) for name in ('SHADOW_BCLASS', 'CL_ENTRY', 'CL_SIZE')]
        text += [extract_function(source, name) for name in ('gobj_block', 'gobj_slot', 'gobj_room', 'gobj_drop_at', 'guest_owned', 'guest_own', 'guest_disown', 'shadow_typed',
                                                             'guest_class', 'guest_method')]
        if re.search(r'^static BOOL guest_in_new\s*\(', source, re.M):   # objects still inside OM_NEW
            text.append(extract_function(source, 'guest_in_new'))
    if re.search(r'^static void dt_forget\s*\(', source, re.M):   # RDT1: forget_object drops a datatype object's copies too
        text += [extract_define(source, 'SHADOW_DTBITMAP')]
        if re.search(r'^static void dt_slot_release\s*\(', source, re.M):   # RDT2: dt_forget lets go of the BitMap slots through it
            text += [extract_function(source, 'dt_slot_release')]
        text += [extract_function(source, 'dt_forget')]
    if re.search(r'^static struct TagItem \*object_tags_in\s*\(', source, re.M):
        text += [extract_function(source, name) for name in ('reads_attrs', 'object_tags_in')]
    text += [extract_function(source, name) for name in ('native_to_m68k', 'bobj_of', 'mirror_free', 'native_base', 'class_body',
                                                         'm68k_object_of', 'sync_gadget', 'forget_object', 'finish_object_dispose',
                                                         'm68k_tag_item', 'head_in_ram',
                                                         'previous_in', 'previous_out',
                                                         'm68k_NewObjectA',
                                                         'm68k_DisposeObject', 'm68k_SetAttrsA')]
    output.mkdir(parents=True, exist_ok=True)
    write_previous(args.source_root, output)
    write_guest_new_fields(intern, output)
    (output / 'functions.inc').write_text('\n'.join(text), encoding='latin-1')
    if args.prepare_only:
        return
    command = shlex.split(args.cxx) + [
        '-std=c++17', '-Wall', '-Wextra', '-Werror', '-Wno-unused-function',
        '-g', '-O1', '-I' + str(output),
        str(Path(__file__).with_name('test_class_layout.cpp')),
        '-o', str(output / 'test_class_layout'),
    ]
    if args.sanitize:
        command += ['-fsanitize=address,undefined', '-fno-sanitize-recover=all']
    # Argument lists avoid a shell; the developer selects the compiler.
    subprocess.run(command, check=True)  # nosec B603
    env = os.environ.copy()
    env.setdefault('ASAN_OPTIONS', 'detect_leaks=0')
    # Execute only the test binary built above in the selected build directory.
    subprocess.run([str(output / 'test_class_layout')], check=True, env=env)  # nosec B603


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--source-root', type=Path,
                        default=Path(__file__).resolve().parents[5])
    parser.add_argument('--build-dir', type=Path)
    parser.add_argument('--cxx', default=os.environ.get('CXX', 'c++'))
    parser.add_argument('--sanitize', action='store_true')
    parser.add_argument('--prepare-only', action='store_true',
                        help='extract the sources without running the compiler')
    args = parser.parse_args()
    if args.build_dir:
        run(args, args.build_dir.resolve())
    else:
        with tempfile.TemporaryDirectory(prefix='m68kemu-class-layout-') as path:
            run(args, Path(path))


if __name__ == '__main__':
    main()
