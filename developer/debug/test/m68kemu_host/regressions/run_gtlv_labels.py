#!/usr/bin/env python3
"""Exercise GadTools vectors with 68k listview and numeric tags."""
# Copyright (C) 2026, The AROS Development Team. All rights reserved.
# Author: Michele Dipace (@kaffeine1)

import argparse
import os
from pathlib import Path
import re
import shlex
import subprocess  # nosec B404 - the developer explicitly selects a compiler
import tempfile

from run_bitmap_result import extract_function

DEFINES = {
    'compiler/include/utility/tagitem.h': ('TAG_DONE', 'TAG_IGNORE', 'TAG_MORE', 'TAG_SKIP', 'TAG_USER'),
    'compiler/include/exec/memory.h': ('MEMB_CLEAR', 'MEMF_CLEAR'),
    'compiler/include/intuition/gadgetclass.h': ('STRINGA_Dummy', 'STRINGA_EditHook'),
    'compiler/include/intuition/intuition.h': ('WA_Dummy', 'WA_IDCMP', 'WA_Flags',
                                              'GFLG_EXTENDED', 'GFLG_STRINGEXTEND', 'GFLG_TABCYCLE'),
    'compiler/include/intuition/screens.h': ('SA_Dummy', 'SA_DisplayID', 'SA_Overscan'),
    'compiler/include/graphics/modeid.h': ('BIDTAG_SourceID', 'BIDTAG_MonitorID',
                                          'BIDTAG_DIPFMustHave', 'BIDTAG_DIPFMustNotHave'),
    'compiler/include/libraries/asl.h': ('ASL_TB', 'ASLFR_InitialPattern', 'ASLSM_InitialDisplayID',
                                        'ASLSM_PropertyFlags', 'ASLSM_PropertyMask'),
    'compiler/include/libraries/gadtools.h': ('LISTVIEW_KIND', 'INTEGER_KIND', 'GT_TagBase', 'GTLV_Labels',
                                             'GTLV_ShowSelected', 'GTLV_Selected', 'GTLV_CallBack',
                                             'GTST_EditHook', 'GTIN_EditHook',
                                             'GTCY_Labels', 'GTMX_Labels', 'GTIN_Number', 'GTST_String',
                                             'GTIN_MaxChars', 'GTST_MaxChars', 'GTNM_Number',
                                             'GTSL_Min', 'GTSL_Max', 'GTSL_Level', 'GTSL_MaxPixelLen',
                                             'SLIDER_KIND', 'GTSL_DispFunc', 'GTSL_LevelFormat',
                                             'GTSC_Top', 'GTSC_Total', 'GTSC_Visible', 'GTLV_Top',
                                             'GTLV_MakeVisible', 'GTCY_Active', 'GTMX_Active',
                                             'GTPA_Color', 'GTPA_ColorOffset', 'GTPA_NumColors',
                                             'STRING_KIND', 'GENERIC_KIND'),
    'rom/m68kemu/m68kemu_offsets.h': ('M68K_SIZEOF_NODE', 'M68K_SIZEOF_STRINGINFO'),
    'rom/m68kemu/m68kemu_intern.h': ('M68KEMU_HANDLE_BASE', 'M68KEMU_HEAP_BASE'),
    'rom/m68kemu/m68kemu_thunks.c': ('M68K_GAD_FLAGS', 'GT_MIRROR_FLAGS', 'M68K_SIZEOF_GADGET'),
}
LISTVIEW = ('gt_labels_walk', 'gt_labels_in', 'gt_labels_slot', 'gt_labels_drop',
            'gt_tags_done', 'gt_show_selected')
ACCESSORS = ('m68k_to_host', 'm68k_to_host_or_shadow', 'host_to_m68k', 'm68k_in_mem',
             'm68k_read16', 'm68k_read32', 'm68k_write_allowed', 'm68k_write16', 'm68k_write32')


def vector(path, table, offset):
    source = path.read_text()
    entries = source.split(f'const struct M68KThunkEntry {table}[] = {{', 1)[1].split('};', 1)[0]
    match = re.search(r'\{\s*' + str(offset) + r',\s*(\w+)\s*\}', entries)
    return match[1] if match else None


def read_defines(root, names_by_path):
    definitions = []
    for path, names in names_by_path.items():
        source = (root / path).read_text(encoding='latin-1')
        for name in names:
            match = re.search(r'^\s*#define[ \t]+' + name + r'\b[^\n]*', source, re.M)
            if not match:
                raise ValueError(f'{path}: definition of {name} not found')
            definitions.append(match[0].strip().split('/*', 1)[0].rstrip())
    return definitions


def listview_types(root):
    headers = root / 'compiler/include/exec'
    nodes = (headers / 'nodes.h').read_text(encoding='latin-1')
    lists = (headers / 'lists.h').read_text(encoding='latin-1')
    system = (root / 'compiler/arossupport/include/system.h').read_text(encoding='latin-1')
    thunks = (root / 'rom/m68kemu/m68kemu_thunks.c').read_text()
    # Use the plain List and matching NEWLIST, without the GNU anonymous union.
    parts = [re.search(r'^#\s*define __mayalias[ \t]+\S.*', system, re.M)[0],
             re.search(r'^struct __mayalias Node\s*\{[^}]+\};', nodes, re.M)[0],
             re.search(r'^struct List\s*\{[^}]+\};', lists, re.M)[0],
             re.search(r'^struct GTLabels\s*\{[^}]+\};', thunks, re.M)[0]]
    end = '\n} while (0)'
    for name in ('NEWLIST', 'ADDTAIL'):
        start = lists.index('#define ' + name + '(')
        parts.append(lists[start:lists.index(end, start) + len(end)])
    return '\n'.join(parts) + '\n'


def prepare(root, output):
    emu = root / 'rom/m68kemu'
    thunks = emu / 'm68kemu_thunks.c'
    dispatch = (emu / 'm68kemu_moira.cpp').read_text()
    first = dispatch.index('for (ULONG j = 0; j < lib->num_thunks; j++)')
    second = dispatch.index('for (ULONG j = 0; j < lib->num_gen_thunks; j++)')
    if ('manual = m68kemu_thunks_gadtools_manual;' not in thunks.read_text()
            or first >= second or 'return;' not in dispatch[first:second]):
        raise ValueError('GadTools thunk table selection changed')

    definitions = read_defines(root, DEFINES)
    definitions.extend(read_defines(root, {'rom/m68kemu/m68kemu_intern.h': ('M68KEMU_MAX_GADGETS',)}))
    selected = []
    for offset, alias in ((30, 'call_create'), (36, 'call_free'), (42, 'call_set'),
                          (174, 'call_get')):
        name = vector(thunks, 'm68kemu_thunks_gadtools_manual', offset)
        if not name:
            raise ValueError(f'GadTools vector -{offset} is missing')
        selected.append(extract_function(thunks, name) + f'#define {alias} {name}\n')

    body = [extract_function(emu / 'm68kemu_intern.h', name) for name in ACCESSORS]
    shadow = emu / 'm68kemu_shadow.c'
    body.append(extract_function(shadow, 'm68k_to_native_taglist_typed'))
    body.append(extract_function(shadow, 'm68k_to_native_taglist'))
    body.append(listview_types(root))
    body.extend(extract_function(thunks, name) for name in (
        'shadow_lookup', 'gadget_native', 'gt_gadget_native', 'gt_strinfo_stride',
        'gadget_index', 'gadget_first', 'gt_numeric_tag', *LISTVIEW, 'gt_level_needs_string', 'gt_tags_in'))
    body.extend(selected)
    output.mkdir(parents=True, exist_ok=True)
    (output / 'gtlv_defines.inc').write_text('\n'.join(definitions) + '\n')
    (output / 'gtlv_thunks.inc').write_text(''.join(body))


def run(args, output):
    prepare(args.source_root, output)
    if args.prepare_only:
        return
    binary = output / 'test_gtlv_labels'
    command = shlex.split(args.cc) + [
        '-std=c99', '-Wall', '-Wextra', '-Werror', '-g', '-O1', '-I' + str(output),
        str(Path(__file__).with_name('test_gtlv_labels.c')), '-o', str(binary),
    ]
    if args.sanitize:
        command += ['-fsanitize=address,undefined', '-fno-sanitize-recover=all']
    subprocess.run(command, check=True)  # nosec B603 - developer-selected compiler argv
    subprocess.run([str(binary)], check=True)  # nosec B603 - binary built above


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
        with tempfile.TemporaryDirectory(prefix='m68kemu-gtlv-labels-') as path:
            run(args, Path(path))


if __name__ == '__main__':
    main()
