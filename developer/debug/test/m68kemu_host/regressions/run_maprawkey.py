#!/usr/bin/env python3
"""Exercise the MapRawKey thunk selected by the library's vector tables."""
# Copyright (C) 2026, The AROS Development Team. All rights reserved.
# Author: Michele Dipace (@kaffeine1)

import argparse
import os
from pathlib import Path
import re
import shlex
import subprocess  # nosec B404 - the developer selects the compiler
import tempfile

from run_bitmap_result import extract_function


def table_entry(path, kind):
    table = re.search(r'^const struct M68KThunkEntry m68kemu_thunks_keymap_' +
                      kind + r'\[\] = \{(.*?)^\};', path.read_text(), re.M | re.S)
    if table is None:
        return None
    entries = re.findall(r'\{\s*42,\s*(\w+)\s*\}', table[1])
    if len(entries) != 1:
        raise ValueError(f'{path}: expected one MapRawKey entry in the {kind} table')
    return entries[0]


def extract(source_root):
    rom = source_root / 'rom/m68kemu'
    thunks = rom / 'm68kemu_thunks.c'
    generated = rom / 'm68kemu_thunks_gen.c'
    intern = rom / 'm68kemu_intern.h'
    manual = table_entry(thunks, 'manual')
    fallback = table_entry(generated, 'gen')
    if fallback is None:
        raise ValueError('keymap.library generated table is missing')
    if manual:
        opening = extract_function(thunks, 'M68KEmu_OpenLibrary')
        assert re.search(r'if \(strcmp\(name, "keymap.library"\) == 0\) \{\s*'
                         r'manual = m68kemu_thunks_keymap_manual;\s*'
                         r'manual_count = m68kemu_thunks_keymap_manual_count;', opening)
        assert re.search(r'^const ULONG m68kemu_thunks_keymap_manual_count = 1;$',
                         thunks.read_text(), re.M)
    dispatch = (rom / 'm68kemu_moira.cpp').read_text()
    first = dispatch.index('for (ULONG j = 0; j < lib->num_thunks; j++)')
    second = dispatch.index('for (ULONG j = 0; j < lib->num_gen_thunks; j++)')
    assert first < second and 'return;' in dispatch[first:second]

    handle_base = re.search(r'^[ \t]*#define M68KEMU_HANDLE_BASE\b.*$', intern.read_text(), re.M)
    parts = [handle_base[0] + '\n']
    parts.extend(extract_function(intern, name) for name in (
        'm68k_to_host', 'm68k_to_host_or_shadow', 'm68k_in_mem', 'm68k_read16', 'm68k_read32'))
    parts.append(extract_function(generated, fallback))
    if manual:
        parts.append(extract_function(thunks, manual))

    for kind, name in (('manual', manual), ('generated', fallback)):
        parts.append(f'static const struct M68KThunkEntry {kind}_thunks[] = {{\n')
        if name:
            parts.append(f'    {{ 42, {name} }},\n')
        parts.append('    { 0, NULL }\n};\n')
    return ''.join(parts)


def run(args, output):
    output.mkdir(parents=True, exist_ok=True)
    (output / 'maprawkey.inc').write_text(extract(args.source_root))
    if args.prepare_only:
        return

    binary = output / 'test_maprawkey'
    flags = ['-fsanitize=address,undefined', '-fno-sanitize-recover=all'] if args.sanitize else []
    subprocess.run(shlex.split(args.cc) + flags + [  # nosec B603 - developer-selected compiler argv
        '-std=c99', '-Wall', '-Wextra', '-Werror', '-Wno-unused-function',
        '-O1', '-g', '-I' + str(output),
        str(Path(__file__).with_name('test_maprawkey.c')), '-o', str(binary),
    ], check=True)
    subprocess.run([str(binary)], check=True)  # nosec B603 - the fixture built above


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
        with tempfile.TemporaryDirectory(prefix='m68kemu-maprawkey-') as directory:
            run(args, Path(directory))


if __name__ == '__main__':
    main()
