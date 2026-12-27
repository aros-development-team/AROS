#!/usr/bin/env python3
"""Exercise the image thunks through manual lookup and generated fallback."""
# Copyright (C) 2026, The AROS Development Team. All rights reserved.
# Author: Michele Dipace (@kaffeine1)

import argparse
from pathlib import Path
import re
import shlex
import subprocess  # nosec B404 - the developer selects the host compiler
import tempfile

from run_bitmap_result import extract_function


def fixture_source(source):
    rom = source / 'rom/m68kemu'
    dispatch = (rom / 'm68kemu_moira.cpp').read_text()
    first = dispatch.index('for (ULONG j = 0; j < lib->num_thunks; j++)')
    second = dispatch.index('for (ULONG j = 0; j < lib->num_gen_thunks; j++)')
    assert first < second and 'return;' in dispatch[first:second]
    parts = []
    for kind, filename in (('manual', 'm68kemu_thunks.c'), ('gen', 'm68kemu_thunks_gen.c')):
        path = rom / filename
        table = path.read_text().split(f'm68kemu_thunks_intuition_{kind}[] = {{', 1)[1]
        rows = re.findall(r'\{\s*(624|630),\s*(\w+)\s*\}', table.split('};', 1)[0])
        parts.extend(extract_function(path, name) for _, name in rows)
        parts.append(f'static const struct M68KThunkEntry {kind}_thunks[] = {{\n' +
                     ''.join(f'    {{ {lvo}, {name} }},\n' for lvo, name in rows) +
                     '    { 0, NULL }\n};\n')
    return '\n'.join(parts)


def run(args, output):
    (output / 'image_thunks.inc').write_text(fixture_source(args.source_root))
    binary = output / 'test_image_point_erase'
    flags = ['-fsanitize=address,undefined', '-fno-sanitize-recover=all'] if args.sanitize else []
    subprocess.run(shlex.split(args.cc) + flags + [  # nosec B603
        '-std=c99', '-Wall', '-Wextra', '-Werror', '-Wno-unused-function', '-g', '-O1',
        '-I' + str(output), str(Path(__file__).with_name('test_image_point_erase.c')),
        '-o', str(binary),
    ], check=True)
    subprocess.run([str(binary)], check=True)  # nosec B603 - runs the fixture just built


if __name__ == '__main__':
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--source-root', type=Path, default=Path(__file__).resolve().parents[5])
    parser.add_argument('--cc', default='cc')
    parser.add_argument('--sanitize', action='store_true')
    args = parser.parse_args()
    with tempfile.TemporaryDirectory(prefix='m68kemu-image-point-erase-') as directory:
        run(args, Path(directory))
