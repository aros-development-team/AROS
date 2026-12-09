#!/usr/bin/env python3
"""Exercise the CyberGraphX RastPort thunk dispatch."""
# Copyright (C) 2026, The AROS Development Team. All rights reserved.
# Author: Michele Dipace (@kaffeine1)

import argparse
import os
from pathlib import Path
import re
import shlex
import subprocess  # nosec B404 - this developer test runs a selected compiler
import tempfile

from run_bitmap_result import extract_function


LVOS = (90, 108, 114, 120, 126, 132, 144, 150, 186, 198, 216, 222, 228)


def table_entries(path, kind):
    match = re.search(r'^const struct M68KThunkEntry m68kemu_thunks_cybergraphics_' +
                      kind + r'\[\] = \{(.*?)(?=^\};)', path.read_text(), re.M | re.S)
    if not match:
        return {}
    entries = re.findall(r'\{\s*(\d+),\s*(\w+)\s*\}', match[1])
    assert len({lvo for lvo, _ in entries}) == len(entries), 'duplicate CyberGraphX LVO'
    return {int(lvo): thunk for lvo, thunk in entries}


def run(args, output):
    rom = args.source_root / 'rom/m68kemu'
    thunks = rom / 'm68kemu_thunks.c'
    generated = rom / 'm68kemu_thunks_gen.c'
    intern = rom / 'm68kemu_intern.h'
    manual = table_entries(thunks, 'manual')
    fallback = table_entries(generated, 'gen')
    if any(lvo in manual for lvo in LVOS):
        assert manual.get(96) == 'thunk_cybergraphics_GetCyberMapAttr_m'
        assert len(set(LVOS) & manual.keys()) == len(LVOS)
    if manual:
        opening = extract_function(thunks, 'M68KEmu_OpenLibrary')
        assert re.search(r'if \(strcmp\(name, "cybergraphics.library"\) == 0\) \{\s*'
                         r'manual = m68kemu_thunks_cybergraphics_manual;\s*'
                         r'manual_count = m68kemu_thunks_cybergraphics_manual_count;', opening)
    dispatch = (rom / 'm68kemu_moira.cpp').read_text()
    first = dispatch.index('for (ULONG j = 0; j < lib->num_thunks; j++)')
    second = dispatch.index('for (ULONG j = 0; j < lib->num_gen_thunks; j++)')
    assert first < second and 'return;' in dispatch[first:second]

    headers = [intern,
               args.source_root / 'workbench/libs/cgfx/include/cybergraphics.h']
    constants = ('M68KEMU_HANDLE_BASE', 'CTABFMT_XRGB8')
    definitions = '\n'.join(path.read_text(encoding='latin1') for path in headers)
    macros = [re.search(r'^[ 	]*#define[ 	]+' + name + r'\b.*$', definitions, re.M)[0]
              for name in constants]
    # A tree from before the resolver copied RastPort fields in has none of these.
    optional = '\n'.join((definitions, (rom / 'm68kemu_offsets.h').read_text(),
                          thunks.read_text()))
    for name in ('M68KEMU_RP_SEEN_SIZE', 'M68KEMU_RP_SEEN_MAX', 'M68K_SIZEOF_RASTPORT',
                 'SHADOW_NATIVE_RP', 'M68K_RP_FLAGS_PUBLIC'):
        match = re.search(r'^[ 	]*#define[ 	]+' + name + r'\b.*$', optional, re.M)
        if match:
            macros.append(match[0])
    support = [(intern, name) for name in ('m68k_in_mem', 'm68k_read16',
                                           'm68k_read32', 'm68k_to_host_or_shadow')]
    functions = [extract_function(path, name) for path, name in support]
    if any(lvo in manual for lvo in LVOS):
        text = thunks.read_text()
        functions.append(re.search(r'^#define SHADOW_OWNRP .*$', text, re.M)[0])
        functions.append(re.search(r'^struct M68KOwnRP \{.*?\};$', text, re.M)[0])
        fields = ['rp_seen', 'rp_fields_in'] if 'rp_fields_in(' in text else []
        functions += [extract_function(thunks, name)
                      for name in fields + ['own_rp_in', 'resolve_rp', 'cgx_rastport_in']]
    entries = []
    for lvo in LVOS:
        path, name = (thunks, manual[lvo]) if lvo in manual else (generated, fallback[lvo])
        functions.append(extract_function(path, name))
        entries.append(f'    {{ {lvo}, {name} }},')

    output.mkdir(parents=True, exist_ok=True)
    (output / 'constants.inc').write_text('\n'.join(macros) + '\n')
    (output / 'thunks.inc').write_text('\n'.join(functions) +
        '\nstatic const struct M68KThunkEntry tested_thunks[] = {\n' +
        '\n'.join(entries) + '\n};\n')
    if args.prepare_only:
        return

    binary = output / 'test_cgx_rastport'
    flags = ['-fsanitize=address,undefined', '-fno-sanitize-recover=all'] if args.sanitize else []
    subprocess.run(shlex.split(args.cc) + flags + [  # nosec B603 - developer-selected compiler argv
        '-std=c99', '-Wall', '-Wextra', '-Werror', '-Wno-unused-function',
        '-O1', '-g', '-I' + str(output),
        str(Path(__file__).with_name('test_cgx_rastport.c')),
        '-o', str(binary),
    ], check=True)
    subprocess.run([str(binary)], check=True)  # nosec B603 - the fixture this runner just built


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
        with tempfile.TemporaryDirectory(prefix='m68kemu-cgx-rastport-') as directory:
            run(args, Path(directory))


if __name__ == '__main__':
    main()
