#!/usr/bin/env python3
"""Exercise the graphics BitMapScale vector with a recording native call."""
# Copyright (C) 2026, The AROS Development Team. All rights reserved.
# Author: Michele Dipace (@kaffeine1)

import argparse
import os
from pathlib import Path
import re
import shlex
import subprocess  # nosec B404 - the developer selects the host compiler
import tempfile

from run_rastport_area_pattern import extract_function, graphics_table


def run(args, output):
    root = args.source_root.resolve()
    rom = root / 'rom/m68kemu'
    header = rom / 'm68kemu_intern.h'
    thunks, generated = rom / 'm68kemu_thunks.c', rom / 'm68kemu_thunks_gen.c'
    manual = graphics_table(thunks.read_text(), 'manual')
    fallback = graphics_table(generated.read_text(), 'gen')
    dispatch = (rom / 'm68kemu_moira.cpp').read_text()
    first = dispatch.index('for (ULONG j = 0; j < lib->num_thunks; j++)')
    second = dispatch.index('for (ULONG j = 0; j < lib->num_gen_thunks; j++)')
    assert first < second and 'return;' in dispatch[first:second]
    path, name = (thunks, manual['678']) if '678' in manual else (generated, fallback['678'])

    scale = (root / 'compiler/include/graphics/scale.h').read_text(encoding='latin-1')
    (output / 'args.inc').write_text(re.search(r'struct BitScaleArgs \{[^}]*\};', scale)[0] + '\n')
    parts = [extract_function(header, name) for name in (
        'host_to_m68k', 'm68k_in_mem', 'm68k_read16', 'm68k_read32', 'm68k_write_allowed',
        'm68k_write16')]
    parts.append(extract_function(thunks, 'bitmap_native'))
    if 'scale_bitmap_ok(' in path.read_text():
        parts.append(extract_function(path, 'scale_bitmap_ok'))
    (output / 'thunk.inc').write_text(''.join(parts) + extract_function(path, name) +
                                     f'#define CALL_BITMAP_SCALE {name}\n')
    exe = output / 'test_bitmap_scale'
    flags = ['-fsanitize=address,undefined', '-fno-sanitize-recover=all'] if args.sanitize else []
    subprocess.run(shlex.split(args.cc) + flags + [  # nosec B603
        '-std=c99', '-Wall', '-Wextra', '-Werror', '-Wno-unused-function', '-O1', '-g',
        '-I' + str(output), str(Path(__file__).with_name('test_bitmap_scale.c')), '-o', str(exe),
    ], check=True)
    return subprocess.run([str(exe)]).returncode  # nosec B603


if __name__ == '__main__':
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--source-root', type=Path, default=Path(__file__).resolve().parents[5])
    parser.add_argument('--cc', default=os.environ.get('CC', 'cc'))
    parser.add_argument('--sanitize', action='store_true')
    args = parser.parse_args()
    with tempfile.TemporaryDirectory(prefix='m68kemu-bitmap-scale-') as name:
        raise SystemExit(run(args, Path(name)))
