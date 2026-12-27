#!/usr/bin/env python3
"""Exercise the diskfont AvailFonts thunk with a native-layout stand-in."""
# Copyright (C) 2026, The AROS Development Team. All rights reserved.

import argparse
import os
from pathlib import Path
import re
import shlex
import subprocess  # nosec B404 - the developer selects the compiler
import tempfile

from run_bitmap_result import extract_function


def availfonts_entry(path, suffix):
    source = path.read_text()
    table = re.search(r'const struct M68KThunkEntry m68kemu_thunks_diskfont_' +
                      suffix + r'\[\] = \{(.*?)\};', source, re.S)[1]
    count = int(re.search(r'const ULONG m68kemu_thunks_diskfont_' + suffix +
                          r'_count = (\d+);', source)[1])
    rows = re.findall(r'\{\s*(\d+),\s*(\w+)\s*\}', table)
    return dict(rows[:count]).get('36')


def run(args, output):
    rom = args.source_root / 'rom/m68kemu'
    manual = rom / 'm68kemu_thunks.c'
    generated = rom / 'm68kemu_thunks_gen.c'
    intern = rom / 'm68kemu_intern.h'
    opening = extract_function(manual, 'M68KEmu_OpenLibrary')
    assert re.search(r'if \(strcmp\(name, "diskfont.library"\) == 0\) \{\s*'
                     r'manual = m68kemu_thunks_diskfont_manual;\s*'
                     r'manual_count = m68kemu_thunks_diskfont_manual_count;', opening)
    dispatch = (rom / 'm68kemu_moira.cpp').read_text()
    first = dispatch.index('for (ULONG j = 0; j < lib->num_thunks; j++)')
    second = dispatch.index('for (ULONG j = 0; j < lib->num_gen_thunks; j++)')
    assert first < second and 'return;' in dispatch[first:second]

    parts = []
    manual_entry = availfonts_entry(manual, 'manual')
    if manual_entry:
        parts.extend(extract_function(intern, name) for name in (
            'm68k_in_mem', 'm68k_write_allowed', 'm68k_write16', 'm68k_write32'))
        parts.append(extract_function(manual, 'availfonts_out'))
        parts.append(extract_function(manual, manual_entry))
    gen_entry = availfonts_entry(generated, 'gen')
    parts.append(extract_function(generated, gen_entry))
    for kind, entry in (('manual', manual_entry), ('generated', gen_entry)):
        row = f'    {{ 36, {entry} }},\n' if entry else ''
        parts.append(f'static const struct M68KThunkEntry {kind}_table[] = {{\n'
                     f'{row}    {{ 0, NULL }}\n}};\n')

    output.mkdir(parents=True, exist_ok=True)
    (output / 'availfonts.inc').write_text(''.join(parts))
    if args.prepare_only:
        return

    binary = output / 'test_availfonts'
    flags = ['-fsanitize=address,undefined', '-fno-sanitize-recover=all'] if args.sanitize else []
    subprocess.run(shlex.split(args.cc) + flags + [  # nosec B603 - developer-selected compiler argv
        '-std=c99', '-Wall', '-Wextra', '-Werror', '-Wno-unused-function',
        '-O1', '-g', '-I' + str(output),
        str(Path(__file__).with_name('test_availfonts.c')), '-o', str(binary),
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
        with tempfile.TemporaryDirectory(prefix='m68kemu-availfonts-') as directory:
            run(args, Path(directory))


if __name__ == '__main__':
    main()
