#!/usr/bin/env python3
"""Compile and run the Intuition Remember regression against a source tree."""
# Copyright (C) 2026, The AROS Development Team. All rights reserved.
# Author: Michele Dipace (@kaffeine1)

import argparse
import os
from pathlib import Path
import re
import shlex
import subprocess  # nosec B404 - the developer selects the compiler
import tempfile

from run_openlibrary_versions import extract_function


def extract_include(root):
    bridge = root / 'rom/m68kemu'
    header = bridge / 'm68kemu_intern.h'
    source = header.read_text()
    parts = [extract_function(source, name, header.name) for name in (
        'm68k_in_mem', 'm68k_read32', 'm68k_write_allowed', 'm68k_write32',
    )]

    tables = []
    for suffix, filename in (('manual', 'm68kemu_thunks.c'),
                             ('gen', 'm68kemu_thunks_gen.c')):
        source = (bridge / filename).read_text()
        table_name = f'm68kemu_thunks_intuition_{suffix}'
        table = source.split(f'{table_name}[] = {{', 1)[1].split('};', 1)[0]
        rows = [f'static const struct M68KThunkEntry fixture_{suffix}[] = {{']
        for lvo, name in re.findall(r'\{\s*(396|408)\s*,\s*(\w+)\s*\}', table):
            if name != 'NULL':
                parts.append(extract_function(source, name, filename))
                rows.append(f'    {{ {lvo}, {name} }},')
        # A sentinel also makes the filtered table valid when both rows are missing.
        rows.extend(('    { 0, NULL },', '};\n'))
        tables.append('\n'.join(rows))
    return '\n'.join(parts + tables)


def run(args, output):
    output.mkdir(parents=True, exist_ok=True)
    (output / 'remember_guest.inc').write_text(extract_include(args.source_root))
    if args.prepare_only:
        return
    exe = output / 'test_remember_guest'
    fixture = Path(__file__).with_name('test_remember_guest.c')
    command = shlex.split(args.cc) + [
        '-std=c99', '-Wall', '-Wextra', '-Werror', '-g', '-O1',
        '-I' + str(output), str(fixture), '-o', str(exe),
    ]
    if args.sanitize:
        command += ['-fsanitize=address,undefined', '-fno-sanitize-recover=all']
    subprocess.run(command, check=True)  # nosec B603 - developer-selected compiler
    subprocess.run([str(exe)], check=True, timeout=30)  # nosec B603 - binary built above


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
    elif args.prepare_only:
        parser.error('--prepare-only requires --build-dir')
    else:
        with tempfile.TemporaryDirectory(prefix='m68kemu-remember-guest-') as path:
            run(args, Path(path))


if __name__ == '__main__':
    main()
