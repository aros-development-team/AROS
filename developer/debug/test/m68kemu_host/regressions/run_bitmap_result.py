#!/usr/bin/env python3
"""Compile the actual AllocBitMap result functions with a recording C fixture."""
# Copyright (C) 2026, The AROS Development Team. All rights reserved.
# Adapted from the focused memory-bounds and MemHeader regression runners.
# No native SDK, CPU backend or application binary is needed.
import argparse
import hashlib
import json
import os
from pathlib import Path
import re
import shlex
import subprocess  # nosec B404 - this developer test runs a selected compiler
import tempfile

from run_lock_boundary import file_record

from run_process_streams import task_trap_constants


def extract_function(path, name):
    source = path.read_text()
    masked = re.sub(
        r'//[^\n]*|/\*[\s\S]*?\*/|"(?:\\.|[^"\\])*"|\'(?:\\.|[^\'\\])*\'',
        lambda match: ''.join('\n' if c == '\n' else ' ' for c in match[0]),
        source,
    )
    # A definition starts in the first column. A call inside a statement
    # that a brace follows, such as a condition, does not.
    match = re.search(
        r'(?m)^(?=\S)[^\n;{}]*\b' + re.escape(name) +
        r'\s*\([^;{}]*\)[^;{}]*\{', masked)
    if not match:
        raise ValueError(f'{path}: definition of {name} not found')
    end = masked.index('{', match.start()) + 1
    depth = 1
    while depth:
        depth += (masked[end] == '{') - (masked[end] == '}')
        end += 1
    line = source[:match.start()].count('\n') + 1
    return f'#line {line} "{path.name}"\n' + source[match.start():end] + '\n'


def video_fields(headers, layouts, offsets):
    text = '\n'.join(p.read_text(encoding='latin1') for p in headers)
    text = re.sub(r'/\*.*?\*/', '', text, flags=re.S)
    parts = [re.search(r'(?m)^typedef .*\bTag;', text)[0]]
    for name in ('TagItem', 'tPoint', 'Rectangle', 'ExtendedNode', 'ViewPort',
                 'ViewPortExtra', 'ColorMap'):
        parts.append(re.search(r'(?ms)^(?:typedef )?struct ' + name +
                               r'\s*\{.*?^\}[^;\n]*;', text)[0])
    for name in ('TAG_DONE', 'TAG_IGNORE', 'TAG_MORE', 'TAG_SKIP', 'TAG_USER',
                 'WA_Dummy', 'WA_IDCMP', 'WA_Flags', 'SA_Dummy', 'SA_DisplayID', 'SA_Overscan',
                 'BIDTAG_SourceID', 'BIDTAG_MonitorID', 'BIDTAG_DIPFMustHave',
                 'BIDTAG_DIPFMustNotHave', 'ASL_TB', 'ASLSM_InitialDisplayID',
                 'ASLSM_PropertyFlags', 'ASLSM_PropertyMask'):
        parts.append(re.search(r'(?m)^#define[ \t]+' + name + r'\b.*', text)[0])
    parts.extend(re.findall(r'(?m)^#define[ \t]+VTAG_\w+.*', text))
    for field in ('ViewPort', 'MinX', 'MinY', 'MaxX', 'MaxY'):
        offset = re.search(r'(?m)^OFF\|ViewPortExtra\|' + field + r'\|(\d+)\|', offsets)
        parts.append(f'#define VPE_{field} {offset[1]}')
    entries = []
    for name in ('ColorMap', 'ViewPort', 'ViewPortExtra'):
        parts.append(re.search(r'(?ms)^static const struct M68KFieldMap shadow_fields_' +
                               name + r'\[\] = \{.*?^\};', layouts)[0])
        entries.append(re.search(r'(?m)^ +\{ "' + name + r'",.*\},$', layouts)[0])
    parts.extend(['static const struct M68KStructLayout video_layouts[] = {', *entries, '};'])
    return '\n'.join(parts) + '\n'


def prepare(source, output):
    assert not output.exists(), 'Use a fresh build directory'
    output.mkdir(parents=True)

    def path(name):
        return source / 'rom/m68kemu' / name
    header = path('m68kemu_intern.h')
    offsets = path('m68kemu_offsets.h')
    thunks = path('m68kemu_thunks.c')
    shadow = path('m68kemu_shadow.c')
    runtime = path('m68kemu_runtime.c')
    generated = path('m68kemu_thunks_gen.c')
    layouts = path('m68kemu_shadow_layouts.h')
    bridge = path('m68kemu_moira.cpp')
    boopsi = path('m68kemu_boopsi.c')
    native = source / 'compiler/include/exec/memory.h'
    dos = source / 'compiler/include/dos/dos.h'
    graphics = source / 'compiler/include/graphics/gfx.h'
    tags = path('m68kemu_tags.c')
    abi = path('m68k_offsets.txt')
    video_headers = [source / 'compiler/include' / name for name in (
        'utility/tagitem.h', 'graphics/gfx.h', 'graphics/gfxnodes.h', 'graphics/view.h',
        'graphics/videocontrol.h', 'graphics/modeid.h', 'intuition/intuition.h',
        'intuition/screens.h', 'libraries/asl.h')]
    # The official headers retain Latin-1 bytes. Keep their raw source
    # unchanged; only ASCII macro lines enter the fixture.
    text = '\n'.join((header.read_text(), offsets.read_text(), shadow.read_text(),
                      native.read_text(encoding='latin1'),
                      dos.read_text(encoding='latin1'),
                      graphics.read_text(encoding='latin1')))
    constants = []
    for name in ('M68KEMU_MAX_SHADOWS', 'M68KEMU_MAX_HANDLES',
                 'M68KEMU_HEAP_BASE',
                 'M68KEMU_HANDLE_BASE', 'M68K_SCR_BITMAP', 'M68K_SCR_LAYERINFO',
                 'M68K_WIN_RPORT', 'M68K_WIN_WSCREEN', 'M68KEMU_FAULT_STUB',
                 'MEMB_CLEAR', 'MEMF_CLEAR', 'MEMF_ANY', 'DOS_EXALLCONTROL', 'DOS_FIB',
                 'DOS_RDARGS',
                 'BMF_STANDARD', 'BMF_DISPLAYABLE', 'BMF_INTERLEAVED', 'BMF_SPECIALFMT'):
        found = re.findall(r'^[ \t]*#define\s+' + re.escape(name) +
                           r'\s+([^\n]+)', text, re.M)
        assert len(found) == 1, (name, found)
        constants.append('#define ' + name + ' ' + found[0])
    constants.extend(task_trap_constants(offsets.read_text(), (
        'M68K_TC_TRAPCODE', 'M68K_TC_TRAPALLOC', 'M68K_DEFAULT_TRAPALLOC',
    )))
    bitmap = re.findall(r'\{\s*"BitMap",\s*(\d+),\s*(\d+),\s*'
                        r'shadow_fields_BitMap\s*\}', layouts.read_text())
    assert len(bitmap) == 1, bitmap
    constants += ['#define BITMAP_GUEST_SIZE ' + bitmap[0][0],
                  '#define BITMAP_SHADOW_TYPE ' + bitmap[0][1]]
    screen = re.search(r'\{\s*"Screen",\s*(\d+),\s*(\d+),\s*shadow_fields_Screen\s*\}',
                       layouts.read_text())
    assert screen is not None
    constants += ['#define SCREEN_GUEST_SIZE ' + screen[1],
                  '#define SCREEN_SHADOW_TYPE ' + screen[2]]
    # The tag of an ExAll control's registry entry, as the tree defines it.
    # It is passed on as it is: whether it is the BitMap layout's number is
    # for the fixture's checks to show, not for this runner to refuse.
    exall = re.findall(r'^#define\s+SHADOW_EXALL\s+(\d+)\s*$', thunks.read_text(), re.M)
    assert len(exall) == 1, exall
    constants.append('#define SHADOW_EXALL ' + exall[0])
    # The manual thunk must be the one registered for AllocBitMap, LVO -918.
    table = thunks.read_text().split(
        'const struct M68KThunkEntry m68kemu_thunks_graphics_manual[] = {', 1)[1].split('};', 1)[0]
    assert re.findall(r'\{\s*918,\s*(\w+)\s*\}', table) == ['thunk_gfx_AllocBitMap_m']
    assert re.findall(r'\{\s*708,\s*(\w+)\s*\}', table) == ['thunk_gfx_VideoControl_m']
    # FreeBitMap, LVO -924: the manual thunk when the tree registers one,
    # else the generated thunk that the generated table registers.
    free_manual = re.findall(r'\{\s*924,\s*(\w+)\s*\}', table)
    assert free_manual in ([], ['thunk_gfx_FreeBitMap_m']), free_manual
    assert re.search(r'\{\s*924,\s*thunk_graphics_FreeBitMap\s*\}', generated.read_text())
    free_source, free_name = ((thunks, free_manual[0]) if free_manual
                              else (generated, 'thunk_graphics_FreeBitMap'))
    # A manual thunk is found and returns before the generated table is searched.
    dispatch = bridge.read_text()
    first = dispatch.index('for (ULONG j = 0; j < lib->num_thunks; j++)')
    second = dispatch.index('for (ULONG j = 0; j < lib->num_gen_thunks; j++)')
    assert first < second and 'return;' in dispatch[first:second]
    constants.append('#define API_FREE ' + free_name)
    has_planes = 'static BOOL bitmap_allocate_planes(' in thunks.read_text()
    constants.append('#define HAS_BITMAP_PLANES ' + str(int(has_planes)))
    for name in ('HIDD_BM_PAD_MAGIC', 'BITMAP_PLANE_CAP'):
        value = re.findall(r'^#define\s+' + name + r'\s+([^\n]+)',
                           header.read_text() + '\n' + boopsi.read_text(), re.M)
        if value:
            constants.append('#define ' + name + ' ' + value[0])
        elif name == 'HIDD_BM_PAD_MAGIC':
            constants.append('#define HIDD_BM_PAD_MAGIC 0x6148')
    (output / 'constants.inc').write_text('\n'.join(constants) + '\n')
    (output / 'file-record.inc').write_text(file_record(header))
    layout_source = layouts.read_text()
    field_lines = layout_source.splitlines(keepends=True)
    field_macros = []
    for macro in ('SHADOW_FIELD_TYPE', 'SHADOW_FIELD'):
        index = next(i for i, line in enumerate(field_lines)
                     if line.startswith('#define ' + macro + '('))
        while True:
            line = field_lines[index]
            field_macros.append(line)
            index += 1
            if not line.rstrip().endswith('\\'):
                break
    field_table = re.search(r'(?m)^static const struct M68KFieldMap '
                            r'shadow_fields_BitMap\[\] = \{[\s\S]*?^\};', layout_source)
    assert field_table, 'missing generated bitmap field table'
    (output / 'bitmap-fields.inc').write_text(''.join(field_macros) + field_table[0] + '\n')
    (output / 'video-fields.inc').write_text(
        video_fields(video_headers, layout_source, abi.read_text()))
    groups = {
        'video.inc': [(tags, n) for n in ('item_ok', 'next_item', 'm68k_next_tag')] +
                     [(shadow, n) for n in ('m68k_to_native_taglist_typed',
                                            'm68k_to_native_taglist')] +
                     [(thunks, n) for n in ('video_viewport', 'video_extra', 'video_data',
                                            'thunk_gfx_VideoControl_m')],
        'accessors.inc': [(header, n) for n in (
            'm68k_to_host', 'm68k_to_host_or_shadow', 'm68k_in_mem',
            'm68k_read16', 'm68k_read32', 'm68k_write_allowed',
            'm68k_write16', 'm68k_write32')],
        'registry.inc': [(runtime, n) for n in ('m68k_bptr_out', 'm68k_bptr_in')] +
                        [(thunks, n) for n in ('shadow_register', 'shadow_lookup',
                                               'shadow_remove')],
        'sync-fields.inc': [(shadow, 'sync_fields')],
        'factory.inc': [(shadow, n) for n in ('shadow_create', 'shadow_create_by_name',
                                              'shadow_destroy')],
        'bitmap-consumer.inc': [(thunks, n) for n in (
            'bitmap_view', 'bitmap_native', 'm68k_bitmap_in')],
        'plane-snapshot.inc': [(boopsi, n) for n in (
            'm68k_bitmap_classic_planar', 'm68k_bitmap_snapshot')] if has_planes else [],
        'owned-planes.inc': [(thunks, n) for n in (
            'bitmap_allocate_planes', 'bitmap_restore_planes', 'bitmap_release_planes',
            'm68k_bitmap_cleanup')] if has_planes else [],
        'allocation.inc': [(thunks, 'thunk_gfx_AllocBitMap_m')],
        'free-consumer.inc': [(free_source, free_name)],
        'dos-objects.inc': [(thunks, n) for n in (
            'exall_control_new', 'exall_control', 'dos_native_object',
            'thunk_dos_FreeDosObject')],
    }
    if 'static void bitmap_restore_planes(' not in thunks.read_text():
        groups['owned-planes.inc'] = [
            item for item in groups['owned-planes.inc'] if item[1] != 'bitmap_restore_planes'
        ]
    for name, items in groups.items():
        body = '\n'.join(extract_function(source_file, function)
                         for source_file, function in items)
        if name == 'owned-planes.inc' and has_planes:
            declaration = re.search(r'(?m)^struct M68KBitmapPlanes\s*\{[^}]*\};',
                                    thunks.read_text())
            assert declaration, 'missing plane ownership record'
            body = declaration[0] + '\n' + body
        (output / name).write_text(body)

    window = extract_function(thunks, 'setup_window_shadow')
    screen_projection = re.search(r'^    if \(w->WScreen\)\n.*?^    }', window, re.M | re.S)
    assert screen_projection, 'setup_window_shadow must project WScreen'
    (output / 'window-screen.inc').write_text(screen_projection[0] + '\n')

    def sha(p):
        return hashlib.sha256(p.read_bytes()).hexdigest()
    record = dict(
        source_inputs={str(p): sha(p) for p in (header, offsets, thunks, shadow,
                                                 runtime, generated, layouts, bridge,
                                                 native, dos, boopsi, tags, abi, *video_headers)},
        functions={name: [function for _, function in items]
                   for name, items in groups.items()},
        manual_918_registered=True,
        manual_924_registered=bool(free_manual),
        free_thunk=free_name,
        bitmap_shadow_type=int(bitmap[0][1]),
        exall_shadow_type=int(exall[0]),
        manual_dispatch_precedes_generated=True,
        generated={p.name: sha(p) for p in output.glob('*.inc')},
        scope='Actual production function bodies; controlled native allocation '
              'and recording guest heap fixture, no native SDK/ABI, '
              'graphics.library or CPU')
    (output / 'source-record.local.json').write_text(json.dumps(record, indent=2) + '\n')


def run(args, output):
    prepare(args.source_root.resolve(), output)
    if args.prepare_only:
        return 0
    command = shlex.split(args.cc) + [
        '-std=c99', '-Wall', '-Wextra', '-Werror', '-Wno-unused-function',
        '-O1', '-g', '-I' + str(output),
        str(Path(__file__).with_name('test_bitmap_result.c')),
        '-o', str(output / 'test_bitmap_result'),
    ]
    if args.sanitize:
        command += ['-fsanitize=address,undefined', '-fno-sanitize-recover=all',
                    '-fno-omit-frame-pointer']
    # Argument vectors avoid a shell; the developer selects the compiler.
    subprocess.run(command, check=True)  # nosec B603
    env = os.environ.copy()
    env.setdefault('ASAN_OPTIONS', 'detect_leaks=0')
    # Preserve the fixture's failure code; compiler failures raise above.
    return subprocess.run([str(output / 'test_bitmap_result')],
                          env=env).returncode  # nosec B603


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--source-root', type=Path,
                        default=Path(__file__).resolve().parents[5])
    parser.add_argument('--build-dir', type=Path)
    parser.add_argument('--cc', default=os.environ.get('CC', 'cc'))
    parser.add_argument('--sanitize', action='store_true')
    parser.add_argument('--prepare-only', action='store_true')
    args = parser.parse_args()
    if args.prepare_only and args.build_dir is None:
        parser.error('--prepare-only requires --build-dir')
    if args.build_dir:
        return run(args, args.build_dir.resolve())
    with tempfile.TemporaryDirectory(prefix='m68kemu-bitmap-result-') as name:
        return run(args, Path(name) / 'case')


if __name__ == '__main__':
    raise SystemExit(main())
