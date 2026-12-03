#!/usr/bin/env python3
"""Compile the handling of objects 68k classes make themselves, wired through NewObjectA and the class hook."""
# Copyright (C) 2026, The AROS Development Team. All rights reserved.
# NewObjectA, DisposeObject, SetAttrsA, GetAttr, the class hook, tags_out,
# the guest object helpers and the readers they use come verbatim from
# m68kemu_boopsi.c and m68kemu_intern.h. No AROS SDK,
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


def extract_hook(source, name, filename):
    match = re.search(r'(?m)^AROS_UFH3\(static IPTR, ' + re.escape(name) + r',$', source)
    if not match:
        raise ValueError(f'hook {name} not found in {filename}')
    return extract_body(source, match.start(), name, filename)


def extract_thunk(source, name, filename):
    match = re.search(r'(?m)^T\(' + re.escape(name) + r'\)$', source)
    if not match:
        raise ValueError(f'thunk {name} not found in {filename}')
    return extract_body(source, match.start(), name, filename)


def extract_optional_function(source, name, filename):
    if re.search(r'^static BOOL ' + re.escape(name) + r'\s*\(', source, re.M):
        return extract_function(source, name, filename)
    return ''  # Allow the same fixture to run on the parent.


def write_guest_new_fields(intern, output):
    match = re.search(r'(?ms)^    UWORD +msgdepth;[^\n]*\n(.*?)^    ULONG +tail_pc;', intern)
    if not match:
        raise ValueError('BOOPSI constructor fields not found in m68kemu_intern.h')
    (output / 'guest_new_fields.inc').write_text(match[1], encoding='latin-1')


KINDS = {'struct': extract_struct, 'define': extract_define, 'function': extract_function, 'optional': extract_optional_function, 'hook': extract_hook, 'thunk': extract_thunk}

# in source order within each file
PARTS = {
    'intern.inc': ('m68kemu_intern.h', [('define', 'M68KEMU_HEAP_BASE'), ('function', 'm68k_in_mem'), ('function', 'm68k_read32'),
                                        ('function', 'm68k_write_allowed'), ('function', 'm68k_write32'), ('function', 'm68k_to_host_or_shadow')]),
    'shadow.inc': ('m68kemu_shadow.c', [('function', 'm68k_to_native_taglist')]),
    'boopsi.inc': ('m68kemu_boopsi.c', [('define', 'SHADOW_BOBJ'), ('define', 'SHADOW_BCLASS'), ('define', 'O_HEADER'), ('define', 'CL_ENTRY'), ('define', 'CL_SIZE'),
                                        ('function', 'mirror_free'),
                                        ('function', 'gobj_block'), ('function', 'gobj_slot'), ('function', 'gobj_room'), ('function', 'gobj_drop_at'), ('function', 'guest_owned'), ('function', 'guest_own'), ('function', 'guest_disown'),
                                        ('function', 'M68KEmu_GuestObjectsFreed'), ('function', 'guest_class_gone'),
                                        ('function', 'guest_withheld_said'), ('function', 'M68KEmu_GuestValue'), ('function', 'reads_attrs'),
                                        ('function', 'guest_list_withheld'), ('function', 'native_super_list'), ('function', 'shadow_typed'), ('function', 'guest_class'),
                                        ('function', 'guest_method'), ('function', 'm68k_tag_item'), ('function', 'tags_in'),
                                        ('function', 'native_to_m68k'), ('function', 'finish_object_dispose'),
                                        ('function', 'object_dispose_active'),
                                        ('optional', 'guest_in_new'),
                                        ('function', 'thunk_boopsi_dispatch'), ('function', 'm68k_NewObjectA'),
                                        ('function', 'm68k_DisposeObject'), ('function', 'm68k_SetAttrsA'), ('function', 'm68k_GetAttr'),
                                        ('function', 'tags_out'), ('hook', 'm68k_class_hook')]),
}


def run(args, output):
    output.mkdir(parents=True, exist_ok=True)
    boopsi = (args.source_root / 'rom/m68kemu/m68kemu_boopsi.c').read_text(encoding='latin-1')
    thunks = (args.source_root / 'rom/m68kemu/m68kemu_thunks.c').read_text(encoding='latin-1')
    for text, needle, what in (
            (thunks, '        case WA_CustomScreen: case WA_PubScreen: case WA_Pointer:\n            d = M68KEmu_GuestValue(ctx, v, (IPTR)m68k_to_host_or_shadow(ctx, v));\n',
             'window_tags_from_m68k no longer withholds objects made by 68k classes'),
            (boopsi, '        native_super_list(ctx, super, nmsg);\n        r = CoerceMethodA(super, no, nmsg);\n',
             'the forward to a native superclass no longer withholds objects made by 68k classes'),
            (boopsi, '    ctx->tags_keep_guest = rec != NULL;', 'NewObjectA no longer keeps the list for a 68k class')):
        if needle not in text:
            raise ValueError(what)
    memory = (args.source_root / 'rom/m68kemu/m68kemu_memory.c').read_text(encoding='latin-1')
    if '    if (ctx->num_gobjs)\n        M68KEmu_GuestObjectsFreed(ctx, blk, blk + blk_size);' not in memory:
        raise ValueError('M68KEmu_HeapFree no longer forgets objects in a freed block')
    if '        return FALSE;\n    guest_class_gone(ctx, mc);\n' not in boopsi:
        raise ValueError('m68k_FreeClass no longer forgets the objects of the class')
    write_guest_new_fields((args.source_root / 'rom/m68kemu/m68kemu_intern.h').read_text(encoding='latin-1'), output)
    for inc, (filename, parts) in PARTS.items():
        source = (args.source_root / 'rom/m68kemu' / filename).read_text(encoding='latin-1')
        text = [KINDS[kind](source, name, filename) for kind, name in parts]
        (output / inc).write_text('\n'.join(text), encoding='latin-1')
    if args.prepare_only:
        return
    command = shlex.split(args.cxx) + [
        '-std=c++17', '-Wall', '-Wextra', '-Werror', '-Wno-unused-function',
        '-Wno-missing-field-initializers',   # C's { 0 } for a struct, compiled as C++
        '-g', '-O1', '-I' + str(output),
        str(Path(__file__).with_name('test_guest_objects.cpp')),
        '-o', str(output / 'test_guest_objects'),
    ]
    if args.sanitize:
        command += ['-fsanitize=address,undefined', '-fno-sanitize-recover=all']
    # Argument lists avoid a shell; the developer selects the compiler.
    subprocess.run(command, check=True)  # nosec B603
    env = os.environ.copy()
    env.setdefault('ASAN_OPTIONS', 'detect_leaks=0')
    # Execute only the test binary built above in the selected build directory.
    subprocess.run([str(output / 'test_guest_objects')], check=True, env=env)  # nosec B603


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
        with tempfile.TemporaryDirectory(prefix='m68kemu-guest-objects-') as path:
            run(args, Path(path))


if __name__ == '__main__':
    main()
