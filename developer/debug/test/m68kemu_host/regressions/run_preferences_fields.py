#!/usr/bin/env python3
"""Compile the Preferences thunks selected by the Intuition vector tables."""
# Copyright (C) 2026, The AROS Development Team. All rights reserved.
# Author: Michele Dipace (@kaffeine1)

import argparse
import os
from pathlib import Path
import re
import shlex
import subprocess  # nosec B404 - the developer selects the host compiler
import tempfile

from run_lock_boundary import extract_define, extract_function, extract_struct
from run_thunk_tables import tables

VECTORS = (126, 132, 324)


def prepare(root):
    emu = root / 'rom/m68kemu'
    headers = root / 'compiler/include'
    preferences = (headers / 'intuition/preferences.h').read_text(encoding='latin-1')
    preferences = preferences.replace('#define\t', '#define ')
    timer = (headers / 'aros/types/timeval_s.h').read_text()
    timeval = re.search(r'^__extension__ struct timeval\n\{.*?^\};', timer, re.M | re.S)[0]
    native_types = ''.join(extract_define(preferences, name, 'preferences.h')
                           for name in ('FILENAME_SIZE', 'DEVNAME_SIZE', 'POINTERSIZE'))
    native_types += ('#define timeval fixture_timeval\n' + timeval + '\n' +
                     extract_struct(preferences, 'Preferences', 'preferences.h') +
                     '#undef timeval\n')

    thunks_path = emu / 'm68kemu_thunks.c'
    gen_path = emu / 'm68kemu_thunks_gen.c'
    manual = thunks_path.read_text()
    generated = gen_path.read_text()
    vectors = tables({thunks_path: manual, gen_path: generated})
    manual_entries = [(lvo, name) for lvo, name, _ in
                      vectors['m68kemu_thunks_intuition_manual'][1] if lvo in VECTORS]
    gen_entries = [(lvo, name) for lvo, name, _ in
                   vectors['m68kemu_thunks_intuition_gen'][1] if lvo in VECTORS]

    dispatch = (emu / 'm68kemu_moira.cpp').read_text()
    first = dispatch.index('for (ULONG j = 0; j < lib->num_thunks; j++)')
    second = dispatch.index('for (ULONG j = 0; j < lib->num_gen_thunks; j++)')
    assert first < second and 'return;' in dispatch[first:second]
    assert 'manual = m68kemu_thunks_intuition_manual;' in manual

    intern = (emu / 'm68kemu_intern.h').read_text()
    thunk_header = (emu / 'm68kemu_thunks.h').read_text()
    runtime = (emu / 'm68kemu_runtime.c').read_text()
    code = [extract_struct(thunk_header, 'M68KThunkEntry', 'm68kemu_thunks.h')]
    code.extend(extract_define(thunk_header, name, 'm68kemu_thunks.h')
                for name in ('THUNK_A', 'THUNK_D', 'THUNK_PTR'))
    code += [extract_define(intern, 'M68KEMU_HANDLE_BASE', 'm68kemu_intern.h'),
             extract_function(intern, 'm68k_to_host_or_shadow', 'm68kemu_intern.h'),
             extract_function(runtime, 'm68k_native_out', 'm68kemu_runtime.c')]
    code.extend(extract_function(generated, name, gen_path.name) for _, name in gen_entries)

    if manual_entries:
        code.extend(extract_function(intern, name, 'm68kemu_intern.h')
                    for name in ('m68k_in_mem', 'm68k_guest_write_guarded'))
        start = manual.index('#define M68K_PREFS_SIZE ')
        end = manual.index('\n', manual.index('#undef M68K_PREFS_SIZE', start))
        line = manual.count('\n', 0, start) + 1
        code.append(f'#line {line} "{thunks_path.name}"\n{manual[start:end]}\n')

    for kind, entries in (('manual', manual_entries), ('gen', gen_entries)):
        code.append(f'static const struct M68KThunkEntry {kind}_thunks[] = {{\n')
        code.extend(f'    {{ {lvo}, {name} }},\n' for lvo, name in entries)
        code.append('    { 0, NULL }\n};\n')
    return native_types, ''.join(code)


def run(args, output):
    native_types, code = prepare(args.source_root)
    output.mkdir(parents=True, exist_ok=True)
    (output / 'preferences_types.inc').write_text(native_types)
    (output / 'preferences_thunks.inc').write_text(code)
    if args.prepare_only:
        return

    binary = output / 'test_preferences_fields'
    flags = ['-fsanitize=address,undefined', '-fno-sanitize-recover=all'] if args.sanitize else []
    subprocess.run(shlex.split(args.cc) + flags + [  # nosec B603 - developer-selected compiler argv
        '-std=gnu99', '-Wall', '-Wextra', '-Werror', '-O1', '-g', '-I' + str(output),
        str(Path(__file__).with_name('test_preferences_fields.c')), '-o', str(binary),
    ], check=True)
    subprocess.run([str(binary)], check=True)  # nosec B603 - run the fixture just built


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
        with tempfile.TemporaryDirectory(prefix='m68kemu-preferences-fields-') as directory:
            run(args, Path(directory))


if __name__ == '__main__':
    main()
