#!/usr/bin/env python3
"""Run the production datatypes.library thunks and BOOPSI stand-in code (RDT1) with ordinary picture datatype calls."""
# Copyright (C) 2026, The AROS Development Team. All rights reserved.
# The thunks, the stand-in code (m68k_object_of and the class helpers it uses, forget_object, value_to_m68k) and
# DTM_PROCLAYOUT come verbatim from m68kemu_boopsi.c, the memory accessors from m68kemu_intern.h; datatypes, the
# shadow table, the heap and the CPU registers are fixture doubles.
import argparse
import os
from pathlib import Path
import re
import shlex
import subprocess  # nosec B404 - the developer explicitly selects a compiler
import tempfile

from run_bitmap_result import extract_function
from run_guest_objects import write_previous

ACCESSORS = ('m68k_in_mem', 'm68k_read16', 'm68k_read32', 'm68k_write_allowed', 'm68k_write16',
             'm68k_write32', 'm68k_to_host', 'm68k_to_host_or_shadow')
DEFINES = ('O_HEADER', 'O_BODY', 'CL_SIZE', 'CL_ENTRY', 'CL_ID', 'SHADOW_BOBJ',
          'SHADOW_BCLASS', 'G_GADGETID')
BOOPSI = ('native_to_m68k', 'bobj_of', 'class_slot', 'class_rec', 'mirror_free', 'native_base',
         'class_body', 'm68k_class_of', 'm68k_object_of', 'sync_gadget', 'dt_slot_release',
         'dt_forget', 'forget_object', 'boopsi_init', 'value_to_m68k', 'dt_palette_out',
         'dt_palette_get', 'get_attr', 'm68k_GetAttr', 'dt_retire', 'dt_proclayout')
VECTORS = ((48, 'NewDTObjectA'), (54, 'DisposeDTObject'), (60, 'SetDTAttrsA'),
           (66, 'GetDTAttrsA'), (90, 'DoDTMethodA'))


def macro(source, name):
    return re.search(r'^#define\s+' + re.escape(name) + r'\b[^\n]*',
                     source, re.M)[0] + '\n'


def vector(table, offset):
    match = re.search(r'\{\s*' + str(offset) + r',\s*(\w+)\s*\}', table)
    return match[1] if match else None


def run(args, output):
    here = Path(__file__).resolve().parent
    emu = args.source_root / 'rom/m68kemu'
    boopsi = emu / 'm68kemu_boopsi.c'
    source = boopsi.read_text()
    thunks = emu / 'm68kemu_thunks.c'
    thunk_source = thunks.read_text()
    intern = emu / 'm68kemu_intern.h'
    generated = emu / 'm68kemu_thunks_gen.c'
    generated_table = generated.read_text().split(
        'const struct M68KThunkEntry m68kemu_thunks_datatypes_gen[] = {', 1)[1].split('};', 1)[0]
    manual_table = ''
    if 'manual = m68kemu_datatypes_manual;' in thunk_source:
        manual_table = source.split(
            'const struct M68KThunkEntry m68kemu_datatypes_manual[] = {', 1)[1].split('};', 1)[0]

    output.mkdir(parents=True, exist_ok=True)
    write_previous(args.source_root, output)
    headers = args.source_root / 'compiler/include'
    picture = (headers / 'datatypes/pictureclass.h').read_text(encoding='latin-1')
    dt_class = (headers / 'datatypes/datatypesclass.h').read_text(encoding='latin-1')
    tagitem = (headers / 'utility/tagitem.h').read_text(encoding='latin-1')
    (output / 'rdt1_palette.inc').write_text(
        macro(tagitem, 'TAG_USER') + macro(dt_class, 'DTA_Dummy') +
        macro(picture, 'PDTA_CRegs') + macro(picture, 'PDTA_ColorRegisters') +
        re.search(r'^struct ColorRegister\s*\{[^}]*\};', picture, re.M)[0] + '\n')
    (output / 'rdt1_access.inc').write_text(''.join(
        extract_function(intern, name) for name in ACCESSORS))
    body = [macro(source, name) for name in DEFINES]

    table = re.search(r'^static const struct M68KThunkEntry boopsi_tab\[\] = \{.*?^\};',
                      source, re.M | re.S)
    body.append(table[0] + '\n')

    body.append(macro((emu / 'm68kemu_shadow.c').read_text(), 'SHADOW_FONTNAME'))
    layout = re.search(r'^    case DTM_PROCLAYOUT:\n(.*?;)\n', source, re.M | re.S)
    if layout:
        body.append(macro(source, 'SHADOW_DTBITMAP'))
    hidd_src = intern.read_text() + '\n' + source
    body.extend(macro(hidd_src, name) for name in ('HIDD_BM_PAD_MAGIC', 'BITMAP_PLANE_CAP')
                if re.search(r'^#define ' + name + r'\b', hidd_src, re.M))

    # Compile the same assertions against the previous source, where
    # DTM_PROCLAYOUT goes through do_method's unsupported-method path.
    method = extract_function(boopsi, 'do_method')
    get_dispatch = re.search(r'case OM_GET:\n\s*r = ([^\n;]+);', method)[1]
    body.extend(extract_function(boopsi, name) for name in BOOPSI
                if (layout or name not in ('dt_forget', 'dt_retire', 'dt_proclayout')) and
                (name not in ('dt_palette_out', 'dt_palette_get') or
                 re.search(r'^static BOOL ' + name + r'\(', source, re.M)))
    body.append('static IPTR dispatch_get(struct M68KEmuContext *ctx, ULONG mo,'
                ' Object *o, ULONG mmsg)\n{\n    return ' + get_dispatch + ';\n}\n')
    if layout:
        dispatch = layout[1]
    else:
        dispatch = ('    ULONG id = m68k_read32(ctx, mmsg);\n' +
                    method.split('    default:\n', 1)[1].split('        return 0;', 1)[0] +
                    '        return 0;')
    body.append('static IPTR dispatch_layout(struct M68KEmuContext *ctx, ULONG mo,'
                ' Object *o, ULONG mmsg)\n{\n' + dispatch + '\n}\n')

    body.extend(extract_function(boopsi, name) for name in (
        'shadow_typed', 'm68k_tag_item', 'head_in_ram', 'previous_in', 'previous_out'))
    if manual_table:
        body.append(extract_function(boopsi, 'dt_native'))
    if vector(manual_table, 66):
        body.extend(extract_function(boopsi, name) for name in ('dt_log', 'm68k_bitmap_classic_planar', 'm68k_bitmap_snapshot', 'dt_project', 'dt_bitmap_out', 'dt_bmh_out', 'dt_pens_out', 'dt_raw_userdata'))

    planes = re.search(r'^struct M68KBitmapPlanes\s*\{[^}]*\};', thunk_source, re.M)
    if planes:
        body.append('#define HAS_RDT_BITMAP_ALLOC 1\n' + planes[0] + '\n')
        body.extend(extract_function(thunks, name) for name in (
            'bitmap_allocate_planes', 'bitmap_restore_planes', 'bitmap_release_planes',
            'm68k_bitmap_detach', 'm68k_bitmap_cleanup', 'thunk_gfx_AllocBitMap_m',
            'thunk_gfx_FreeBitMap_m'
        ) if name + '(' in thunk_source)
    if 'static void dt_detach_bitmaps(' in source:
        body.append(extract_function(boopsi, 'dt_detach_bitmaps'))
    if 'static void native_bitmap_tags(' in source:
        body.append(extract_function(boopsi, 'native_bitmap_tags'))

    if not vector(manual_table, 48):
        body.append(extract_function(emu / 'm68kemu_runtime.c', 'm68k_native_out'))
    for offset, entry in VECTORS:
        name = vector(manual_table, offset)
        body.append(extract_function(boopsi if name else generated,
                                     name or vector(generated_table, offset)))
        if not name:
            body.append(f'#define thunk_dt_{entry} thunk_datatypes_{entry}\n')
    (output / 'rdt1.inc').write_text(''.join(body))
    if args.prepare_only:
        return
    sanitizer = ['-fsanitize=address,undefined', '-fno-sanitize-recover=all'] if args.sanitize else []
    command = shlex.split(args.cc) + [
        '-std=c99', '-Wall', '-Wextra', '-Werror', '-Wno-unused-function',
        '-Wno-unused-parameter', '-g', '-O1', '-I' + str(output),
        str(here / 'test_datatypes_rdt1.c'), '-o', str(output / 'test_datatypes_rdt1')
    ] + sanitizer
    subprocess.run(command, check=True)  # nosec B603 - developer-selected compiler argv
    env = os.environ.copy()
    env.setdefault('ASAN_OPTIONS', 'detect_leaks=0')
    subprocess.run([str(output / 'test_datatypes_rdt1')], check=True, env=env)  # nosec B603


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
        with tempfile.TemporaryDirectory(prefix='m68kemu-datatypes-rdt1-') as path:
            run(args, Path(path))


if __name__ == '__main__':
    main()
