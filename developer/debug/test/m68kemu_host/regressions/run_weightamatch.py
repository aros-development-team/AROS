#!/usr/bin/env python3
"""Exercise the graphics font matcher thunk with a recording native call."""
# Copyright (C) 2026, The AROS Development Team. All rights reserved.
# Author: Michele Dipace (@kaffeine1)

import argparse
import os
from pathlib import Path
import re
import shlex
import subprocess  # nosec B404 - the developer selects the host compiler
import tempfile


def fx_function(source, name):
    match = re.search(r'(?ms)^[^\n;{}]*\b' + re.escape(name) +
                      r'\([^;{}]*\)\s*\{.*?^\}', source)
    if not match:
        raise ValueError(f'Missing definition of {name}')
    return match[0]


def fx_inputs(read):
    bridge = Path('rom/m68kemu')
    intern = read(bridge / 'm68kemu_intern.h')
    offsets = read(bridge / 'm68kemu_offsets.h')
    manual = read(bridge / 'm68kemu_thunks.c')
    generated = read(bridge / 'm68kemu_thunks_gen.c')
    parts = re.findall(r'(?m)^#define M68K_(?:TA_\w+|SIZEOF_TEXTATTR)[^\n]*', offsets)
    parts.extend(fx_function(intern, name) for name in (
        'm68k_to_host', 'm68k_in_mem', 'm68k_read16', 'm68k_read32'))
    if 'weigh_attr_in(' in manual:
        parts.append(fx_function(manual, 'weigh_attr_in'))

    # Follow the manual table first and the generated table second. A missing
    # row still builds the fixture and yields the unimplemented LVO's zero.
    thunk = 'NULL'
    for suffix, source in (('manual', manual), ('gen', generated)):
        table = source.split(f'm68kemu_thunks_graphics_{suffix}[] = {{', 1)[1]
        row = re.search(r'\{\s*804\s*,\s*(\w+)\s*\}', table.split('};', 1)[0])
        if row and row[1] != 'NULL':
            thunk = row[1]
            parts.append(fx_function(source, thunk))
            break
    parts.append(f'#define FX_THUNK {thunk}')
    return '\n\n'.join(parts) + '\n'


def fx_main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--source-root', type=Path,
                        default=Path(__file__).resolve().parents[5])
    parser.add_argument('--cc', default=os.environ.get('CC', 'cc'))
    parser.add_argument('--sanitize', action='store_true')
    args = parser.parse_args()
    with tempfile.TemporaryDirectory(prefix='m68kemu-weightamatch-') as name:
        output = Path(name)
        (output / 'fx_thunks.inc').write_text(fx_inputs(
            lambda path: (args.source_root / path).read_text(encoding='latin-1')))
        exe = output / 'test_weightamatch'
        command = shlex.split(args.cc) + [
            '-std=c99', '-Wall', '-Wextra', '-Werror', '-Wno-unused-function',
            '-O1', '-g', '-I' + name,
            str(Path(__file__).with_name('test_weightamatch.c')), '-o', str(exe),
        ]
        if args.sanitize:
            command += ['-fsanitize=address,undefined', '-fno-sanitize-recover=all',
                        '-fno-omit-frame-pointer']
        subprocess.run(command, check=True)  # nosec B603
        return subprocess.run([str(exe)]).returncode  # nosec B603


if __name__ == '__main__':
    raise SystemExit(fx_main())
