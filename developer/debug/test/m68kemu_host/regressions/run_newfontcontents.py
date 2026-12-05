#!/usr/bin/env python3
"""Compile and run the diskfont contents regression against a source tree."""
# Copyright (C) 2026, The AROS Development Team. All rights reserved.

import argparse
import os
from pathlib import Path
import re
import shlex
import subprocess  # nosec B404 - the developer selects the compiler
import tempfile

from run_bitmap_result import extract_function


def fixture_source(emu):
    accessors = emu / 'm68kemu_intern.h'
    intern_text = accessors.read_text()
    m = re.search(r'^[ \t]*#define[ \t]+M68KEMU_MAX_FONTCONTENTS\b[^\n]*', intern_text, re.M)
    parts = [(m[0] + '\n') if m else '#define M68KEMU_MAX_FONTCONTENTS 64\n']
    parts.extend(extract_function(accessors, name) for name in (
        'm68k_in_mem', 'm68k_to_host', 'm68k_read16', 'm68k_read32',
        'm68k_write_allowed', 'm68k_write16', 'm68k_write32',
    ))
    for kind, filename in (('manual', 'm68kemu_thunks.c'), ('gen', 'm68kemu_thunks_gen.c')):
        path = emu / filename
        source = path.read_text()
        table_name = 'm68kemu_thunks_diskfont_' + kind
        table = re.search(r'^const struct M68KThunkEntry ' + table_name +
                          r'\[\] = \{.*?^\};\nconst ULONG ' + table_name +
                          r'_count = [^;]+;', source, re.M | re.S)[0]
        if kind == 'manual' and 'fontcontents_tags_out(' in source:
            parts.append(extract_function(path, 'fontcontents_tags_out'))
        # Only the two calls under test are compiled; the other rows stay empty.
        others = []
        for lvo, name in re.findall(r'\{\s*(\d+),\s*(\w+)\s*\}', table):
            if lvo in ('42', '48'):
                parts.append(extract_function(path, name))
            elif name != 'NULL':
                others.append(name)
        parts.append(''.join(f'#define {name} NULL\n' for name in others) + table + '\n' +
                     ''.join(f'#undef {name}\n' for name in others))

    # Keep the actual lookup order and predicates, omitting CPU bookkeeping.
    dispatch = (emu / 'm68kemu_moira.cpp').read_text()
    loops = list(re.finditer(
        r'(for \(ULONG j = 0; j < lib->num_((?:gen_)?thunks); j\+\+\))\s*'
        r'\{\s*(if \(lib->\2\[j\]\.lvo == lvo_offset && lib->\2\[j\]\.thunk\))',
        dispatch))
    if len(loops) != 2:
        raise ValueError('Expected two library thunk lookup loops')
    parts.append('static IPTR dispatch(struct M68KEmuContext *ctx, void *cpu,\n'
                 '                     const struct M68KFakeLibBase *lib, ULONG lvo_offset)\n{\n')
    for loop in loops:
        parts.append(f'    {loop[1]}\n    {{\n        {loop[3]}\n'
                     f'            return lib->{loop[2]}[j].thunk(ctx, cpu);\n'
                     '    }\n')
    parts.append('    return 0;\n}\n')
    return ''.join(parts)


def run(args, output):
    output.mkdir(parents=True, exist_ok=True)
    (output / 'newfontcontents.inc').write_text(fixture_source(args.source_root / 'rom/m68kemu'))
    if args.prepare_only:
        return 0

    binary = output / 'test_newfontcontents'
    command = shlex.split(args.cc) + [
        '-std=c99', '-Wall', '-Wextra', '-Werror', '-Wno-unused-function', '-g', '-O1',
        '-I' + str(output), str(Path(__file__).with_name('test_newfontcontents.c')),
        '-o', str(binary),
    ]
    if args.sanitize:
        command += ['-fsanitize=address,undefined', '-fno-sanitize-recover=all']
    subprocess.run(command, check=True)  # nosec B603 - developer-selected compiler argv
    return subprocess.run([str(binary)]).returncode  # nosec B603 - the local fixture just built


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--source-root', type=Path, default=Path(__file__).resolve().parents[5])
    parser.add_argument('--build-dir', type=Path)
    parser.add_argument('--cc', default=os.environ.get('CC', 'cc'))
    parser.add_argument('--sanitize', action='store_true')
    parser.add_argument('--prepare-only', action='store_true')
    args = parser.parse_args()
    if args.build_dir:
        return run(args, args.build_dir.resolve())
    with tempfile.TemporaryDirectory(prefix='m68kemu-newfontcontents-') as path:
        return run(args, Path(path))


if __name__ == '__main__':
    raise SystemExit(main())
