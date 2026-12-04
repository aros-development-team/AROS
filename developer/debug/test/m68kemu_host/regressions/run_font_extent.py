#!/usr/bin/env python3
"""Exercise the graphics FontExtent vector with a recording native call."""
# Copyright (C) 2026, The AROS Development Team. All rights reserved.
# Author: Michele Dipace (@kaffeine1)

import argparse
import os
from pathlib import Path
import re
import shlex
import subprocess  # nosec B404 - the developer selects the test compiler
import tempfile

from run_bitmap_result import extract_function


def extent_entry(path, kind):
    table = re.search(r'^const struct M68KThunkEntry m68kemu_thunks_graphics_' +
                      kind + r'\[\] = \{(.*?)^\};', path.read_text(), re.M | re.S)
    if not table:
        raise ValueError(f'{path}: missing {kind} graphics table')
    entry = re.search(r'\{\s*762,\s*(\w+)\s*\}', table[1])
    return entry[1] if entry else None


def run(args, output):
    rom = args.source_root / 'rom/m68kemu'
    thunks = rom / 'm68kemu_thunks.c'
    generated = rom / 'm68kemu_thunks_gen.c'
    intern = rom / 'm68kemu_intern.h'
    manual = extent_entry(thunks, 'manual')
    fallback = extent_entry(generated, 'gen')
    if not fallback:
        raise ValueError(f'{generated}: missing FontExtent vector')

    opening = extract_function(thunks, 'M68KEmu_OpenLibrary')
    if not re.search(r'if \(strcmp\(name, "graphics\.library"\) == 0\) \{\s*'
                     r'manual = m68kemu_thunks_graphics_manual;\s*'
                     r'manual_count = m68kemu_thunks_graphics_manual_count;', opening):
        raise ValueError(f'{thunks}: missing manual graphics table registration')
    dispatch = (rom / 'm68kemu_moira.cpp').read_text()
    first = dispatch.index('for (ULONG j = 0; j < lib->num_thunks; j++)')
    second = dispatch.index('for (ULONG j = 0; j < lib->num_gen_thunks; j++)')
    if first >= second or 'return;' not in dispatch[first:second]:
        raise ValueError('manual dispatch must precede generated dispatch')

    handle_base = re.search(r'^[ \t]*#define M68KEMU_HANDLE_BASE\s+\S+',
                            intern.read_text(), re.M)[0]
    body = [handle_base + '\n']
    for name in ('m68k_to_host_or_shadow', 'm68k_read16', 'm68k_in_mem',
                 'm68k_write_allowed', 'm68k_write16'):
        body.append(extract_function(intern, name))
    if manual:
        body.append(extract_function(thunks, 'shadow_lookup'))
        body.append(extract_function(thunks, 'textextent_out'))
        body.append(extract_function(thunks, manual))
    body.append(extract_function(generated, fallback))
    for kind, name in (('manual', manual), ('generated', fallback)):
        body.append(f'static const struct M68KThunkEntry {kind}_extents[] = {{\n')
        if name:
            body.append(f'    {{ 762, {name} }},\n')
        body.append('    { 0, NULL }\n};\n')

    output.mkdir(parents=True, exist_ok=True)
    (output / 'font_extent.inc').write_text(''.join(body))
    if args.prepare_only:
        return

    binary = output / 'test_font_extent'
    flags = ['-fsanitize=address,undefined', '-fno-sanitize-recover=all'] if args.sanitize else []
    subprocess.run(shlex.split(args.cc) + flags + [  # nosec B603 - developer-selected compiler argv
        '-std=c99', '-Wall', '-Wextra', '-Werror', '-Wno-unused-function',
        '-g', '-O1', '-I' + str(output),
        str(Path(__file__).with_name('test_font_extent.c')), '-o', str(binary),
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
        with tempfile.TemporaryDirectory(prefix='m68kemu-font-extent-') as directory:
            run(args, Path(directory))


if __name__ == '__main__':
    main()
