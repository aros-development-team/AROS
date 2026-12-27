#!/usr/bin/env python3
# Copyright (C) 2026, The AROS Development Team. All rights reserved.
# Author: Michele Dipace (@kaffeine1)
"""Extract the InitRequester thunks and test manual-first dispatch."""

import argparse
import os
from pathlib import Path
import re
import shlex
import subprocess  # nosec B404 - the developer selects the compiler
import tempfile

from run_bitmap_result import extract_function


def extract_slot(path, kind, output_table):
    source = path.read_text()
    table = source.split(f'm68kemu_thunks_intuition_{kind}[] = {{', 1)[1].split('\n};', 1)[0]
    entry = re.search(r'^\s*(\{\s*138\s*,\s*(\w+)\s*\},)', table, re.M)
    definition = extract_function(path, entry[2]) if entry else ''
    row = f'    {entry[1]}\n' if entry else ''
    table = (f'static const struct M68KThunkEntry {output_table}[] = {{\n'
             f'{row}    {{ 0, NULL }}\n}};\n')
    return definition, table


def prepare(root, output):
    bridge = root / 'rom/m68kemu'
    intern = bridge / 'm68kemu_intern.h'
    manual, manual_table = extract_slot(bridge / 'm68kemu_thunks.c', 'manual', 'manual_thunks')
    generated, generated_table = extract_slot(bridge / 'm68kemu_thunks_gen.c', 'gen', 'generated_thunks')
    handle_base = re.search(r'^[ \t]*(#define M68KEMU_HANDLE_BASE\b[^\n]*)',
                            intern.read_text(), re.M)[1]
    parts = [handle_base + '\n', extract_function(intern, 'm68k_to_host_or_shadow'), generated]

    if manual:
        layout = re.search(r'\{\s*"Requester",\s*(\d+),\s*\d+,\s*shadow_fields_Requester\s*\}',
                           (bridge / 'm68kemu_shadow_layouts.h').read_text())
        parts += [
            'static const struct M68KStructLayout shadow_gen_layouts[] = {\n'
            f'    {{ "Requester", {layout[1]} }},\n    {{ NULL, 0 }}\n}};\n',
            extract_function(bridge / 'm68kemu_shadow.c', 'shadow_find_layout'),
            extract_function(intern, 'm68k_in_mem'),
            manual,
        ]

    output.mkdir(parents=True, exist_ok=True)
    (output / 'initrequester.inc').write_text(''.join(parts + [manual_table, generated_table]))


def run(args, output):
    prepare(args.source_root, output)
    if args.prepare_only:
        return

    executable = output / 'test_initrequester'
    command = shlex.split(args.cc) + [
        '-std=c11', '-Wall', '-Wextra', '-Werror', '-g', '-O1', '-I' + str(output),
        str(Path(__file__).with_name('test_initrequester.c')), '-o', str(executable),
    ]
    if args.sanitize:
        command += ['-fsanitize=address,undefined', '-fno-sanitize-recover=all']
    subprocess.run(command, check=True)  # nosec B603 - developer-selected compiler argv
    subprocess.run([str(executable)], check=True)  # nosec B603 - fixture built above


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--source-root', type=Path, default=Path(__file__).resolve().parents[5])
    parser.add_argument('--build-dir', type=Path)
    parser.add_argument('--cc', default=os.environ.get('CC', 'cc'))
    parser.add_argument('--sanitize', action='store_true')
    parser.add_argument('--prepare-only', action='store_true')
    args = parser.parse_args()
    if args.build_dir:
        mode = 'sanitize' if args.sanitize else 'plain'
        run(args, args.build_dir.resolve() / mode)
    else:
        with tempfile.TemporaryDirectory(prefix='m68kemu-initrequester-') as path:
            run(args, Path(path))


if __name__ == '__main__':
    main()
