#!/usr/bin/env python3
"""Exercise the CyberGraphX bitmap attribute thunk dispatch."""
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


LVOS = (96,)


def table_entries(path, kind):
    match = re.search(r'^const struct M68KThunkEntry m68kemu_thunks_cybergraphics_' +
                      kind + r'\[\] = \{(.*?)(?=^\};)', path.read_text(), re.M | re.S)
    if not match:
        return {}
    return {int(lvo): thunk for lvo, thunk in
            re.findall(r'\{\s*(\d+),\s*(\w+)\s*\}', match[1])}


def run(args, output):
    rom = args.source_root / 'rom/m68kemu'
    thunks = rom / 'm68kemu_thunks.c'
    generated = rom / 'm68kemu_thunks_gen.c'
    intern = rom / 'm68kemu_intern.h'
    manual = table_entries(thunks, 'manual')
    fallback = table_entries(generated, 'gen')
    if manual:
        opening = extract_function(thunks, 'M68KEmu_OpenLibrary')
        assert re.search(r'if \(strcmp\(name, "cybergraphics.library"\) == 0\) \{\s*'
                         r'manual = m68kemu_thunks_cybergraphics_manual;\s*'
                         r'manual_count = m68kemu_thunks_cybergraphics_manual_count;', opening)
    dispatch = (rom / 'm68kemu_moira.cpp').read_text()
    first = dispatch.index('for (ULONG j = 0; j < lib->num_thunks; j++)')
    second = dispatch.index('for (ULONG j = 0; j < lib->num_gen_thunks; j++)')
    assert first < second and 'return;' in dispatch[first:second]

    headers = [intern, rom / 'm68kemu_offsets.h',
               args.source_root / 'workbench/libs/cgfx/include/cybergraphics.h']
    constants = ('M68KEMU_HANDLE_BASE', 'M68K_SCR_BITMAP', 'CYBRMATTR_ISCYBERGFX', 'CYBRMATTR_ISLINEARMEM', 'CYBRMATTR_WIDTH')
    definitions = '\n'.join(path.read_text(encoding='latin1') for path in headers)
    macros = [re.search(r'^[ 	]*#define[ 	]+' + name + r'\b.*$', definitions, re.M)[0]
              for name in constants]
    support = [(intern, 'm68k_to_host_or_shadow'), (thunks, 'm68k_bitmap_in')]
    functions = [extract_function(path, name) for path, name in support]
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

    binary = output / 'test_cgx_bitmap_attr'
    flags = ['-fsanitize=address,undefined', '-fno-sanitize-recover=all'] if args.sanitize else []
    subprocess.run(shlex.split(args.cc) + flags + [  # nosec B603 - developer-selected compiler argv
        '-std=c99', '-Wall', '-Wextra', '-Werror', '-Wno-unused-function',
        '-O1', '-g', '-I' + str(output),
        str(Path(__file__).with_name('test_cgx_bitmap_attr.c')),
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
        with tempfile.TemporaryDirectory(prefix='m68kemu-cgx-bitmap-attr-') as directory:
            run(args, Path(directory))


if __name__ == '__main__':
    main()
