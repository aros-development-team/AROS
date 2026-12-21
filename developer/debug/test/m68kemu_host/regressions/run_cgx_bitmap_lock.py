#!/usr/bin/env python3
"""Exercise the registered CyberGraphX bitmap lock and unlock thunks."""
# Copyright (C) 2026, The AROS Development Team. All rights reserved.

import argparse
import os
from pathlib import Path
import re
import shlex
import subprocess  # nosec B404 - this developer test runs a selected compiler
import tempfile

from run_bitmap_result import extract_function


def entries(path, kind):
    body = re.search(r'^const struct M68KThunkEntry m68kemu_thunks_cybergraphics_' +
                     kind + r'\[\] = \{(.*?)^\};', path.read_text(), re.M | re.S)[1]
    return {int(lvo): thunk for lvo, thunk in re.findall(r'\{\s*(\d+),\s*(\w+)\s*\}', body)}


def declaration(path, name):
    return re.search(r'^struct ' + name + r'\s*\{(?:[^{}]|\{[^{}]*\})*\}[^\n;]*;',
                     path.read_text(encoding='latin1'), re.M | re.S)[0]


def constants(root, rom):
    include = root / 'compiler/include'
    headers = [rom / name for name in ('m68kemu_intern.h', 'm68kemu_offsets.h',
                                      'm68kemu_chipset.h', 'm68kemu_thunks.h')]
    headers += [include / name for name in ('exec/memory.h', 'utility/tagitem.h',
                                           'intuition/intuition.h', 'intuition/screens.h',
                                           'graphics/modeid.h', 'libraries/asl.h')]
    headers.append(root / 'workbench/libs/cgfx/include/cybergraphics.h')
    source = '\n'.join(path.read_text(encoding='latin1') for path in headers)
    source = re.sub(r'/\*.*?\*/', '', source, flags=re.S)
    names = ('M68KEMU_HANDLE_BASE', 'M68KEMU_MAX_HANDLES', 'M68KEMU_HEAP_BASE',
             'M68KEMU_CIA_BASE', 'M68KEMU_CIA_END', 'M68KEMU_CUSTOM_BASE', 'M68KEMU_CUSTOM_END',
             'M68K_SCR_BITMAP', 'THUNK_A', 'THUNK_PTR', 'MEMB_CLEAR', 'MEMF_CLEAR',
             'TAG_DONE', 'TAG_MORE', 'TAG_IGNORE', 'TAG_SKIP', 'TAG_USER',
             'WA_Dummy', 'WA_IDCMP', 'WA_Flags', 'SA_Dummy', 'SA_DisplayID', 'SA_Overscan',
             'BIDTAG_SourceID', 'BIDTAG_MonitorID', 'BIDTAG_DIPFMustHave', 'BIDTAG_DIPFMustNotHave',
             'ASL_TB', 'ASLSM_InitialDisplayID', 'ASLSM_PropertyFlags', 'ASLSM_PropertyMask',
             'LBMI_WIDTH', 'LBMI_HEIGHT', 'LBMI_DEPTH', 'LBMI_PIXFMT', 'LBMI_BYTESPERPIX',
             'LBMI_BYTESPERROW', 'LBMI_BASEADDRESS', 'PIXFMT_RGB24', 'UBMI_REALLYUNLOCK')
    definitions = [re.search(r'^[ \t]*#define[ \t]+' + name + r'\b[^\n]*', source, re.M)[0]
                   for name in names]
    bptr = (include / 'dos/bptr.h').read_text(encoding='latin1')
    bptr = bptr.split('#ifdef AROS_FAST_BPTR\n', 1)[1].split('#else\n', 1)[1]
    definitions.append(bptr.split('#endif', 1)[0].rstrip())
    layouts = (rom / 'm68kemu_shadow_layouts.h').read_text()
    screen = re.search(r'\{\s*"Screen",\s*\d+,\s*(\d+),\s*shadow_fields_Screen\s*\}', layouts)
    definitions.append('#define SCREEN_SHADOW_TYPE ' + screen[1])
    return '\n'.join(definitions) + '\n'


def prepare(root, output):
    rom = root / 'rom/m68kemu'
    thunks, generated = rom / 'm68kemu_thunks.c', rom / 'm68kemu_thunks_gen.c'
    intern, runtime = rom / 'm68kemu_intern.h', rom / 'm68kemu_runtime.c'
    shadow = rom / 'm68kemu_shadow.c'
    manual = entries(thunks, 'manual')
    auto = entries(generated, 'gen')
    slots = [(thunks, 168, manual[168]), (generated, 174, auto[174]), (generated, 180, auto[180])]
    assert 168 not in auto and 174 not in manual and 180 not in manual

    tag_header = root / 'compiler/include/utility/tagitem.h'
    tag_type = re.search(r'^typedef .*\bTag;', tag_header.read_text(encoding='latin1'), re.M)[0]
    types = ['struct M68KEmuContext;', tag_type, declaration(tag_header, 'TagItem'),
             declaration(intern, 'M68KFileHandle'), declaration(thunks, 'M68KBitMapView'),
             declaration(thunks, 'CgxLockCell'),
             declaration(rom / 'm68kemu_thunks.h', 'M68KThunkEntry')]
    support = ((intern, ('m68k_to_host', 'm68k_to_host_or_shadow', 'm68k_in_mem',
                         'm68k_read32', 'm68k_write_allowed', 'm68k_guest_write_guarded',
                         'm68k_write32')),
               (rom / 'm68kemu_chipset.h', ('m68k_chipset_mapped',)),
               (runtime, ('m68k_bptr_out', 'm68k_native_out', 'm68k_bptr_in')),
               (shadow, ('m68k_to_native_taglist_typed', 'm68k_to_native_taglist')),
               (thunks, ('m68k_bitmap_in', 'cgx_lock_result_tag', 'cgx_lock_cells_in',
                         'cgx_lock_cells_resolve')))
    body = [extract_function(path, name) for path, names in support for name in names]
    body += [extract_function(path, name) for path, _, name in slots]
    body += ['static const struct M68KThunkEntry tested_thunks[] = {']
    body += [f'    {{ {lvo}, {name} }},' for _, lvo, name in slots]
    body += ['};']

    output.mkdir(parents=True, exist_ok=True)
    (output / 'constants.inc').write_text(constants(root, rom))
    (output / 'types.inc').write_text('\n'.join(types) + '\n')
    (output / 'thunks.inc').write_text('\n'.join(body) + '\n')


def run(args, output):
    prepare(args.source_root, output)
    if args.prepare_only:
        return
    binary = output / 'test_cgx_bitmap_lock'
    flags = ['-fsanitize=address,undefined', '-fno-sanitize-recover=all'] if args.sanitize else []
    subprocess.run(shlex.split(args.cc) + flags + [  # nosec B603 - developer-selected compiler
        '-std=c99', '-Wall', '-Wextra', '-Werror', '-O1', '-g', '-I' + str(output),
        str(Path(__file__).with_name('test_cgx_bitmap_lock.c')), '-o', str(binary),
    ], check=True)
    subprocess.run([str(binary)], check=True)  # nosec B603 - fixture built by this runner


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--source-root', type=Path, default=Path(__file__).resolve().parents[5])
    parser.add_argument('--build-dir', type=Path)
    parser.add_argument('--cc', default=os.environ.get('CC', 'cc'))
    parser.add_argument('--prepare-only', action='store_true')
    parser.add_argument('--sanitize', action='store_true')
    args = parser.parse_args()
    if args.build_dir:
        run(args, args.build_dir.resolve())
    else:
        with tempfile.TemporaryDirectory(prefix='m68kemu-cgx-bitmap-lock-') as directory:
            run(args, Path(directory))


if __name__ == '__main__':
    main()
