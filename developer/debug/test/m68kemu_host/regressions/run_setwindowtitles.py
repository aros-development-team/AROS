#!/usr/bin/env python3
"""Exercise the thunk dispatched for Intuition SetWindowTitles."""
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


def title_vector(path, table):
    body = re.search(r'^const struct M68KThunkEntry ' + table +
                     r'\[\] = \{\n(.*?)^\};', path.read_text(), re.M | re.S)
    assert body, f'missing thunk table {table}'
    entries = re.findall(r'^[ \t]*\{\s*276,\s*(\w+)\s*\},', body[1], re.M)
    assert len(entries) <= 1, f'duplicate LVO -276 in {table}'
    return entries[0] if entries else None


def prepare(source_root, output):
    rom = source_root / 'rom/m68kemu'
    manual = rom / 'm68kemu_thunks.c'
    generated = rom / 'm68kemu_thunks_gen.c'
    intern = rom / 'm68kemu_intern.h'
    manual_vector = title_vector(manual, 'm68kemu_thunks_intuition_manual')
    generated_vector = title_vector(generated, 'm68kemu_thunks_intuition_gen')
    assert generated_vector, 'missing generated SetWindowTitles vector'

    opening = extract_function(manual, 'M68KEmu_OpenLibrary')
    assert re.search(r'if \(strcmp\(name, "intuition.library"\) == 0\) \{\s*'
                     r'manual = m68kemu_thunks_intuition_manual;\s*'
                     r'manual_count = m68kemu_thunks_intuition_manual_count;', opening)
    assert '{ "intuition.library", m68kemu_thunks_intuition_gen,' in generated.read_text()
    dispatch = (rom / 'm68kemu_moira.cpp').read_text()
    first = dispatch.index('for (ULONG j = 0; j < lib->num_thunks; j++)')
    fallback = dispatch.index('for (ULONG j = 0; j < lib->num_gen_thunks; j++)')
    assert first < fallback and re.search(r'setPC\(ret_addr \+ 2\);\s*return;',
                                          dispatch[first:fallback])
    path, entry = (manual, manual_vector) if manual_vector else (generated, generated_vector)

    handle_base = re.search(r'^\s*#define M68KEMU_HANDLE_BASE [^\n]+', intern.read_text(), re.M)
    thunk_a = re.search(r'^#define THUNK_A\(n\)[^\n]+',
                        (rom / 'm68kemu_thunks.h').read_text(), re.M)
    assert handle_base and thunk_a, 'missing pointer or register constants'
    parts = [handle_base[0].strip(), thunk_a[0]]
    parts += [extract_function(intern, name) for name in ('m68k_to_host', 'm68k_to_host_or_shadow')]
    if manual_vector:
        parts.append(extract_function(manual, 'window_title_in'))
    parts.append(extract_function(path, entry))
    parts.append(f'#define CALL_SET_WINDOW_TITLES {entry}')
    output.mkdir(parents=True, exist_ok=True)
    (output / 'setwindowtitles.inc').write_text('\n'.join(parts) + '\n')


def run(args, output):
    prepare(args.source_root, output)
    if args.prepare_only:
        return

    binary = output / 'test_setwindowtitles'
    flags = ['-std=c99', '-Wall', '-Wextra', '-Werror', '-O1', '-g']
    if args.sanitize:
        flags += ['-fsanitize=address,undefined', '-fno-sanitize-recover=all',
                  '-fno-omit-frame-pointer']
    subprocess.run(shlex.split(args.cc) + flags + [  # nosec B603 - developer-selected compiler argv
        '-I' + str(output), str(Path(__file__).with_name('test_setwindowtitles.c')),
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
    if args.prepare_only and args.build_dir is None:
        parser.error('--prepare-only requires --build-dir')
    if args.build_dir:
        run(args, args.build_dir.resolve())
    else:
        with tempfile.TemporaryDirectory(prefix='m68kemu-setwindowtitles-') as directory:
            run(args, Path(directory))


if __name__ == '__main__':
    main()
