#!/usr/bin/env python3
"""Exercise the guest SetFunction thunk and execute its patched vectors in Moira."""
# Copyright (C) 2026, The AROS Development Team. All rights reserved.
# Author: Michele Dipace (@kaffeine1)

import argparse
import os
from pathlib import Path
import re
import shlex
import subprocess  # nosec B404 - the developer selects the host compiler
import tempfile

from run_math_order import prepare as prepare_math
from run_openlibrary_versions import extract_function


def run(args, output):
    here = Path(__file__).resolve().parent
    bridge = args.source_root / 'rom/m68kemu'
    moira = args.moira_root or bridge / 'Moira'
    core = moira / 'Moira'
    if not (core / 'Moira.cpp').is_file():
        raise ValueError('Provide the checked-out Moira core with --moira-root')

    lib = (bridge / 'm68kemu_m68klib.c').read_text()
    thunks = (bridge / 'm68kemu_thunks.c').read_text()
    engine = (bridge / 'm68kemu_engine.c').read_text()
    exec_table = thunks.split('m68kemu_thunks_exec[]', 1)[1].split('};', 1)[0]
    entry = re.search(r'\{\s*420\s*,\s*(\w+)\s*\}', exec_table)
    functions = [extract_function(lib, name, 'm68kemu_m68klib.c') for name in
                 ('m68k_count_vectors', 'm68k_put_vectors', 'M68KEmu_MakeFunctions')]
    if entry:
        functions += [extract_function(engine, 'm68k_engine_invalidate_range', 'm68kemu_engine.c')]
        functions += [extract_function(lib, name, 'm68kemu_m68klib.c') for name in
                      ('m68k_library_base_valid', 'm68k_sum_changed_library',
                       'm68k_keep_original_thunks', 'M68KEmu_SetFunction')]
        functions += [extract_function(thunks, entry[1])]
    # On master, leave the fixture's Exec slot empty. The production dispatcher
    # will take its usual unsupported-LVO path.
    output.mkdir(parents=True, exist_ok=True)
    (output / 'functions.inc').write_text('\n'.join(functions))
    (output / 'exec_vector.inc').write_text(entry[0] + ',\n' if entry else '')

    headers = (args.source_root / 'compiler/include/exec/libraries.h').read_text(encoding='latin1')
    flags = re.findall(r'^#define LIBF_(?:SUMUSED|SUMMING|CHANGED|DELEXP)\b[^\n]*',
                       headers, re.M)
    layout = (bridge / 'm68k_offsets.txt').read_text()
    for field in ('Flags', 'Sum'):
        offset = re.search(rf'^OFF\|Library\|lib_{field}\|(\d+)\|', layout, re.M)
        if not offset:
            raise ValueError(f'No m68k Library.lib_{field} offset')
        macro = f'M68K_LIB_{field.upper()}'
        flags.append(f'#ifndef {macro}\n#define {macro} {offset[1]}\n#endif')
    if len(flags) != 6:
        raise ValueError('Missing AROS library flags')
    (output / 'library_fields.inc').write_text('\n'.join(flags) + '\n')
    prepare_math(bridge / 'm68kemu_math.c', output)
    if args.prepare_only:
        return

    compiler = shlex.split(args.cxx)
    sanitizer = ['-fsanitize=address,undefined', '-fno-sanitize-recover=all'] if args.sanitize else []
    common = compiler + ['-std=c++20', '-g'] + sanitizer
    objects = []
    for name in ('Moira', 'MoiraDebugger'):
        obj = output / (name + '.o')
        subprocess.run(common + ['-O0', '-c', str(core / (name + '.cpp')),
                                 '-o', str(obj)], check=True)  # nosec B603
        objects.append(str(obj))
    binary = output / 'test_setfunction'
    stubs = args.source_root / 'developer/debug/test/m68kemu_host/stubs'
    subprocess.run(common + ['-O1', '-Wall', '-Wextra', '-Wno-unused-parameter',
                             '-I' + str(output), '-I' + str(stubs), '-I' + str(bridge),
                             '-idirafter', str(args.source_root / 'compiler/include'),
                             '-isystem', str(moira), str(here / 'test_setfunction.cpp'),
                             *objects, '-o', str(binary)], check=True)  # nosec B603
    subprocess.run([str(binary)], check=True)  # nosec B603 - runs the fixture built above


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--source-root', type=Path, default=Path(__file__).resolve().parents[5])
    parser.add_argument('--moira-root', type=Path)
    parser.add_argument('--build-dir', type=Path)
    parser.add_argument('--cxx', default=os.environ.get('CXX', 'c++'))
    parser.add_argument('--prepare-only', action='store_true')
    parser.add_argument('--sanitize', action='store_true')
    args = parser.parse_args()
    if args.build_dir:
        run(args, args.build_dir.resolve())
    else:
        with tempfile.TemporaryDirectory(prefix='m68kemu-setfunction-') as path:
            run(args, Path(path))


if __name__ == '__main__':
    main()
