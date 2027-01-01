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
from run_bitmap_result import extract_function as extract_c_function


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
    match = re.search(r'(?m)^#define[ \t]+' + re.escape(name) + r'\b.*$', source)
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
    if re.search(r'^(?:static )?(?:BOOL |void |struct TagItem \*)' + re.escape(name) + r'\s*\(', source, re.M):
        return extract_function(source, name, filename)
    return ''  # Allow the same fixture to run on the parent.


def write_guest_new_fields(intern, output):
    match = re.search(r'(?ms)^    UWORD +msgdepth;[^\n]*\n(.*?)^    ULONG +tail_pc;', intern)
    if not match:
        raise ValueError('BOOPSI constructor fields not found in m68kemu_intern.h')
    (output / 'guest_new_fields.inc').write_text(match[1], encoding='latin-1')


def write_previous(root, output):
    headers = root / 'compiler/include'
    emu = root / 'rom/m68kemu'
    parts = []
    for path, names in (
        (headers / 'utility/tagitem.h', ('TAG_USER',)),
        (headers / 'intuition/gadgetclass.h', ('GA_Dummy', 'GA_Previous')),
        (emu / 'm68kemu_intern.h', ('M68KEMU_HEAP_BASE', 'M68KEMU_ROM_BASE',
                                  'M68KEMU_ROM_SIZE', 'M68KEMU_ROM_END')),
        (emu / 'm68kemu_chipset.h', ('M68KEMU_CIA_BASE', 'M68KEMU_CIA_END',
                                   'M68KEMU_CUSTOM_BASE', 'M68KEMU_CUSTOM_END')),
    ):
        source = path.read_text(encoding='latin-1')
        parts.extend(extract_define(source, name, path.name) for name in names)
    for path, name in ((headers / 'intuition/intuition.h', 'ExtGadget'),
                       (emu / 'm68kemu_boopsi.c', 'GadgetHead')):
        parts.append(extract_struct(path.read_text(encoding='latin-1'), name, path.name))
    (output / 'previous.inc').write_text(''.join(parts), encoding='latin-1')


KINDS = {'struct': extract_struct, 'define': extract_define, 'function': extract_function, 'optional': extract_optional_function, 'hook': extract_hook, 'thunk': extract_thunk}

# in source order within each file
PARTS = {
    'intern.inc': ('m68kemu_intern.h', [('define', 'M68KEMU_HEAP_BASE'), ('function', 'm68k_in_mem'), ('function', 'm68k_read32'),
                                        ('function', 'm68k_write_allowed'), ('function', 'm68k_write32'), ('function', 'm68k_to_host_or_shadow')]),
    'shadow.inc': ('m68kemu_shadow.c', [('optional', 'm68k_to_native_taglist_typed'),
                                        ('function', 'm68k_to_native_taglist')]),
    'boopsi.inc': ('m68kemu_boopsi.c', [('define', 'SHADOW_BOBJ'), ('define', 'SHADOW_BCLASS'), ('define', 'O_HEADER'), ('define', 'CL_ENTRY'), ('define', 'CL_SIZE'),
                                        ('function', 'mirror_free'),
                                        ('function', 'gobj_block'), ('function', 'gobj_slot'), ('function', 'gobj_room'), ('function', 'gobj_drop_at'), ('function', 'guest_owned'), ('function', 'guest_own'), ('function', 'guest_disown'),
                                        ('function', 'M68KEmu_GuestObjectsFreed'), ('function', 'guest_class_gone'),
                                        ('function', 'guest_withheld_said'), ('function', 'M68KEmu_GuestValue'), ('function', 'reads_attrs'),
                                        ('optional', 'native_bitmap_tags'),
                                        ('function', 'guest_list_withheld'), ('function', 'native_hook_tags'),
                                        ('function', 'native_super_list'), ('function', 'shadow_typed'), ('function', 'guest_class'),
                                        ('function', 'guest_method'), ('function', 'm68k_tag_item'), ('function', 'tags_in'),
                                        ('optional', 'object_tags_in'),
                                        ('function', 'native_to_m68k'), ('function', 'finish_object_dispose'),
                                        ('function', 'object_dispose_active'),
                                        ('optional', 'guest_in_new'),
                                        ('function', 'head_in_ram'),
                                        ('function', 'previous_in'),
                                        ('function', 'previous_out'),
                                        ('function', 'thunk_boopsi_dispatch'), ('function', 'm68k_NewObjectA'),
                                        ('function', 'm68k_DisposeObject'), ('function', 'm68k_SetAttrsA'), ('function', 'm68k_GetAttr'),
                                        ('function', 'tags_out'), ('hook', 'm68k_class_hook')]),
}

def write_class_methods(root, output):
    emu = root / 'rom/m68kemu'
    native = root / 'compiler/include'
    thunks = emu / 'm68kemu_thunks.c'
    boopsi = emu / 'm68kemu_boopsi.c'
    types = []
    for path, macros, structs in (
        (emu / 'm68kemu_intern.h', ('M68KEMU_RP_SEEN_SIZE', 'M68KEMU_RP_SEEN_MAX'), ()),
        (emu / 'm68kemu_offsets.h', ('M68K_SIZEOF_RASTPORT', 'M68K_RP_LAYER'), ()),
        (emu / 'm68kemu_shadow.h', ('M68K_SHADOW_WINDOW', 'M68K_SHADOW_LAYER'),
         ('M68KStructLayout',)),
        (thunks, ('SHADOW_NATIVE_RP', 'SHADOW_OWNRP', 'M68K_RP_FLAGS_PUBLIC'), ()),
        (boopsi, (), ('MethodShadows',)),
        (native / 'graphics/rastport.h', (), ('RastPort',)),
        (native / 'intuition/intuition.h', (), ('IBox',)),
        (native / 'intuition/screens.h', (), ('DrawInfo',)),
        (native / 'intuition/cghooks.h', (), ('GadgetInfo',)),
        (native / 'intuition/imageclass.h',
         ('IM_DRAW', 'IM_DRAWFRAME', 'IM_ERASE', 'IM_ERASEFRAME', 'IM_HITTEST', 'IM_HITFRAME'),
         ('impPos', 'impSize', 'impDraw', 'impErase', 'impHitTest')),
        (native / 'intuition/gadgetclass.h',
         ('GM_RENDER', 'GM_GOACTIVE', 'GM_HANDLEINPUT', 'GM_GOINACTIVE', 'GM_LAYOUT'),
         ('gpRender', 'gpInput', 'gpGoInactive', 'gpLayout')),
    ):
        source = path.read_text(encoding='latin-1')
        types.extend(extract_define(source, n, path.name) for n in macros)
        for name in structs:
            start = re.search(r'(?m)^struct ' + name + r'\s*\{', source).start()
            types.append(extract_body(source, start, name, path.name).rstrip() + ';\n')
    (output / 'method-types.inc').write_text(''.join(types), encoding='latin-1')

    layouts = (emu / 'm68kemu_shadow_layouts.h').read_text()
    rows = [re.search(r'(?m)^ +\{ "' + name + r'",.*\},$', layouts)[0]
            for name in ('GadgetInfo', 'DrawInfo')]
    (output / 'method-layouts.inc').write_text('\n'.join(rows) + '\n')
    source = thunks.read_text()
    parts = [re.search(r'(?m)^struct M68KOwnRP\b[^\n]*', source)[0]]
    parts.extend(extract_c_function(thunks, n) for n in (
        'rp_seen', 'rp_fields_in', 'own_rp_in', 'resolve_rp', 'rp_state_out',
        'm68k_method_rp', 'thunk_gfx_SetAPen'))
    parts.extend(extract_c_function(boopsi, n) for n in (
        'method_port_free', 'method_done', 'method_port', 'method_drawinfo',
        'method_ginfo', 'method_size',
        'image_method_out', 'method_out'))
    (output / 'method-functions.inc').write_text('\n'.join(parts))


def write_bitmap_handoff(args, output):
    emu = args.source_root / 'rom/m68kemu'
    boopsi = emu / 'm68kemu_boopsi.c'
    thunks = emu / 'm68kemu_thunks.c'
    intern = emu / 'm68kemu_intern.h'
    headers = args.source_root / 'compiler/include'
    if 'void m68k_bitmap_detach(' not in thunks.read_text(encoding='latin-1'):
        (output / 'bitmap-defines.inc').write_text('')
        (output / 'bitmap-methods.inc').write_text('')
        (output / 'bitmap-planes.inc').write_text('')
        return
    defines = ['#define HAS_BITMAP_HANDOFF 1\n']
    for path, names in (
        (headers / 'utility/tagitem.h', ('TAG_USER',)),
        (headers / 'datatypes/datatypesclass.h', ('DTA_Dummy',)),
        (headers / 'datatypes/pictureclass.h', ('PDTA_BitMap', 'PDTA_DestBitMap', 'PDTA_ClassBitMap')),
        (headers / 'graphics/gfx.h', ('BMF_CLEAR', 'BMF_STANDARD', 'BMF_DISPLAYABLE', 'BMF_SPECIALFMT', 'BMF_INTERLEAVED')),
        (intern, ('HIDD_BM_PAD_MAGIC',)),
        (boopsi, ('BITMAP_PLANE_CAP',)),
    ):
        defines.extend(extract_define(path.read_text(encoding='latin-1'), name, path.name) for name in names)
    (output / 'bitmap-defines.inc').write_text(''.join(defines), encoding='latin-1')

    # Keep the actual OM_SET/OM_UPDATE arm without pulling in unrelated
    # native window, listbrowser and drawing APIs from the same switch.
    method = extract_c_function(boopsi, 'do_method')
    start = method.index('    case OM_SET:\n')
    end = method.index('    case OM_GET:\n', start)
    tail = method.rindex('    if (gadget)\n')
    (output / 'bitmap-methods.inc').write_text(
        method[:start] + method[start:end] + '    default: std::abort();\n    }\n' + method[tail:])

    planes = [extract_struct(thunks.read_text(encoding='latin-1'), 'M68KBitmapPlanes', thunks.name)]
    for path, names in (
        (intern, ('m68k_write16',)),
        (boopsi, ('m68k_bitmap_classic_planar', 'm68k_bitmap_snapshot', 'm68k_SetGadgetAttrsA')),
        (thunks, ('bitmap_allocate_planes', 'bitmap_restore_planes', 'bitmap_release_planes',
                  'm68k_bitmap_detach', 'm68k_bitmap_cleanup')),
    ):
        planes.extend(extract_c_function(path, name) for name in names)
    # The C thunk uses a local named friend, which is a keyword in this C++ fixture.
    planes.append(re.sub(r'\bfriend\b', 'friend_bitmap',
                         extract_c_function(thunks, 'thunk_gfx_AllocBitMap_m')))
    (output / 'bitmap-planes.inc').write_text(''.join(planes))


def run(args, output):
    output.mkdir(parents=True, exist_ok=True)
    boopsi = (args.source_root / 'rom/m68kemu/m68kemu_boopsi.c').read_text(encoding='latin-1')
    thunks = (args.source_root / 'rom/m68kemu/m68kemu_thunks.c').read_text(encoding='latin-1')
    for text, needle, what in (
            (thunks, '        case WA_CustomScreen: case WA_PubScreen: case WA_Pointer:\n            d = M68KEmu_GuestValue(ctx, v, (IPTR)m68k_to_host_or_shadow(ctx, v));\n',
             'window_tags_from_m68k no longer withholds objects made by 68k classes'),
            (boopsi, '        native_super_list(ctx, super, nmsg);\n        r = CoerceMethodA(super, no, nmsg);\n',
             'the forward to a native superclass no longer withholds objects made by 68k classes')):
        if needle not in text:
            raise ValueError(what)
    memory = (args.source_root / 'rom/m68kemu/m68kemu_memory.c').read_text(encoding='latin-1')
    if '    if (ctx->num_gobjs)\n        M68KEmu_GuestObjectsFreed(ctx, blk, blk + blk_size);' not in memory:
        raise ValueError('M68KEmu_HeapFree no longer forgets objects in a freed block')
    if '        return FALSE;\n    guest_class_gone(ctx, mc);\n' not in boopsi:
        raise ValueError('m68k_FreeClass no longer forgets the objects of the class')
    write_guest_new_fields((args.source_root / 'rom/m68kemu/m68kemu_intern.h').read_text(encoding='latin-1'), output)
    write_previous(args.source_root, output)
    headers = args.source_root / 'compiler/include'
    defines = []
    for path, names in (
        ('intuition/gadgetclass.h', ('GA_Dummy', 'GA_BackFill', 'STRINGA_Dummy', 'STRINGA_EditHook',
                                     'STRINGA_MaxChars', 'STRINGA_TextVal', 'PGA_Dummy', 'PGA_DisplayHook')),
        ('intuition/screens.h', ('SA_Dummy', 'SA_AlphaPreCompositingHook')),
        ('intuition/intuition.h', ('WA_Dummy', 'WA_BackFill')),
        ('graphics/layers.h', ('LAYERS_BACKFILL', 'LAYERS_NOBACKFILL')),
        ('reaction/reaction.h', ('REACTION_Dummy',)),
        ('classes/window.h', ('WINDOW_Dummy', 'WINDOW_IDCMPHook')),
    ):
        source = (headers / path).read_text(encoding='latin-1')
        defines.extend(extract_define(source, name, path) for name in names)
    (output / 'hook-tags.inc').write_text(''.join(defines), encoding='latin-1')
    write_bitmap_handoff(args, output)
    write_class_methods(args.source_root, output)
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
