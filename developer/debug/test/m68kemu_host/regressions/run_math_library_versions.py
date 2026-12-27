#!/usr/bin/env python3
"""Exercise the library header produced by M68KEmu_SetupLibBase."""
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


def run(args, output):
    rom = args.source_root / 'rom/m68kemu'
    offsets = (rom / 'm68kemu_offsets.h').read_text()
    intern = rom / 'm68kemu_intern.h'
    constants = (
        'M68K_SIZEOF_EXECBASE', 'M68K_SIZEOF_LIBRARY', 'M68K_JT_SLOT_SIZE',
        'M68K_OP_ALINE', 'M68K_OP_NOP', 'M68K_LIB_VERSION', 'M68K_LIB_REVISION',
        'M68KEMU_LIBBASE_REGION', 'M68KEMU_LIBBASE_SIZE', 'M68KEMU_MAX_LIBS',
    )
    definitions = '\n'.join(re.search(r'^#define\s+' + name + r'\b.*$',
                                      offsets + '\n' + intern.read_text(), re.M)[0]
                            for name in constants)
    math = (rom / 'm68kemu_math.c').read_text()
    table = math.split('m68kemu_math_libs[] = {', 1)[1].split('};', 1)[0]
    names = re.findall(r'\{\s*("[^"]+")\s*,', table)
    count = re.search(r'm68kemu_math_libs_count\s*=\s*(\d+)\s*;', math)[1]

    output.mkdir(parents=True, exist_ok=True)
    (output / 'constants.inc').write_text(definitions + '\n')
    (output / 'math_names.inc').write_text(
        'static const struct { const char *name; } m68kemu_math_libs[] = {\n' +
        ''.join(f'    {{ {name} }},\n' for name in names) +
        '};\n' + f'static const ULONG m68kemu_math_libs_count = {count};\n' +
        '_Static_assert(sizeof(m68kemu_math_libs) / sizeof(m68kemu_math_libs[0]) == '
        + count + ', "math thunk table count");\n')
    (output / 'setup.inc').write_text(
        extract_function(rom / 'm68kemu_memory.c', 'setup_base') +
        extract_function(rom / 'm68kemu_memory.c', 'M68KEmu_SetupLibBase'))
    if args.prepare_only:
        return

    binary = output / 'test_math_library_versions'
    flags = ['-fsanitize=address,undefined', '-fno-sanitize-recover=all'] if args.sanitize else []
    subprocess.run(shlex.split(args.cc) + flags + [  # nosec B603 - developer-selected compiler argv
        '-std=c11', '-Wall', '-Wextra', '-Werror',
        '-O1', '-g', '-I' + str(output),
        str(Path(__file__).with_name('test_math_library_versions.c')),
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
    if args.build_dir:
        run(args, args.build_dir.resolve())
    else:
        with tempfile.TemporaryDirectory(prefix='m68kemu-math-versions-') as directory:
            run(args, Path(directory))


if __name__ == '__main__':
    main()
