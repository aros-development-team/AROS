#!/usr/bin/env python3
"""Exercise the SetPointer vector with a native sprite reader double."""
# Copyright (C) 2026, The AROS Development Team. All rights reserved.
# Author: Michele Dipace (@kaffeine1)

import argparse
import os
from pathlib import Path
import re
import shlex
import subprocess  # nosec B404 - the developer explicitly selects a compiler
import tempfile

from run_datatypes_rdt1 import vector
from run_lock_boundary import extract_define, extract_function


def extract_definition(source, name, filename):
    """Extract the function defined at column 0, whatever calls come first."""
    match = re.search(r'(?m)^[A-Za-z_][^\n;{}]*\b' + re.escape(name) +
                      r'\s*\([^;{}]*\)\s*\{', source)
    if not match:
        raise ValueError(f'definition of {name} not found in {filename}')
    # Blank everything before the definition but keep its lines, so that
    # extract_function() can only find this one and #line stays right.
    blank = re.sub(r'[^\n]', ' ', source[:match.start()])
    return extract_function(blank + source[match.start():], name, filename)


def build_source(root):
    manual = root / 'm68kemu_thunks.c'
    generated = root / 'm68kemu_thunks_gen.c'
    intern = root / 'm68kemu_intern.h'
    header = intern.read_text()

    # Match the dispatcher's first matching, non-NULL entry: manual table
    # before generated. Extract only the vector the dispatcher would call.
    for path, suffix in ((manual, 'manual'), (generated, 'gen')):
        source = path.read_text()
        table = source.split(f'm68kemu_thunks_intuition_{suffix}[] = {{', 1)[1].split('};', 1)[0]
        entry = vector(table, 270)
        if not entry or entry == 'NULL':
            continue
        if path == manual:
            dependencies = extract_definition(source, 'shadow_lookup', path.name)
            dependencies += ''.join(extract_function(header, name, intern.name)
                                    for name in ('m68k_in_mem', 'm68k_read16'))
        else:
            dependencies = extract_define(header, 'M68KEMU_HANDLE_BASE', intern.name)
            dependencies += extract_function(header, 'm68k_to_host_or_shadow', intern.name)
        return (dependencies + extract_function(source, entry, path.name) +
                f'#define call_setpointer {entry}\n')
    raise ValueError('intuition.library has no SetPointer vector at LVO -270')


def run(args, output):
    output.mkdir(parents=True, exist_ok=True)
    (output / 'setpointer.inc').write_text(build_source(args.source_root / 'rom/m68kemu'))
    if args.prepare_only:
        return

    binary = output / 'test_setpointer'
    command = shlex.split(args.cc) + [
        '-std=c99', '-Wall', '-Wextra', '-Werror', '-g', '-O1', '-I' + str(output),
        str(Path(__file__).with_name('test_setpointer.c')), '-o', str(binary),
    ]
    if args.sanitize:
        command += ['-fsanitize=address,undefined', '-fno-sanitize-recover=all']
    subprocess.run(command, check=True)  # nosec B603 - developer-selected compiler argv
    subprocess.run([str(binary)], check=True)  # nosec B603 - the fixture just built above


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
    else:
        with tempfile.TemporaryDirectory(prefix='m68kemu-setpointer-') as path:
            run(args, Path(path))


if __name__ == '__main__':
    main()
