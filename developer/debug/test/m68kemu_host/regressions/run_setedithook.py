#!/usr/bin/env python3
"""Exercise the production Intuition thunk selected for LVO 492."""
# Copyright (C) 2026, The AROS Development Team. All rights reserved.

import argparse
import os
from pathlib import Path
import re
import shlex
import subprocess  # nosec B404 - the developer explicitly selects a compiler
import tempfile

from run_openlibrary_versions import extract_function


def fx_extract_dispatch(source_root):
    sources = source_root / 'rom/m68kemu'
    thunks = []
    rows = []
    for kind, filename in (('manual', 'm68kemu_thunks.c'),
                           ('gen', 'm68kemu_thunks_gen.c')):
        source = (sources / filename).read_text()
        table_name = f'm68kemu_thunks_intuition_{kind}'
        table = re.search(r'^const struct M68KThunkEntry ' + table_name +
                          r'\[\] = \{(.*?)^\};', source, re.M | re.S)
        if table is None:
            raise ValueError(f'{table_name} not found in {filename}')
        for row in re.finditer(r'^[ \t]*(\{\s*492\s*,\s*(\w+)\s*\})', table[1], re.M):
            if row[2] != 'NULL':
                thunks.append(extract_function(source, row[2], filename))
            rows.append(f'    {row[1]},\n')
    return (''.join(thunks) + '\nstatic const struct fx_thunk_entry fx_dispatch[] = {\n' +
            ''.join(rows) + '    { 0, NULL }\n};\n')


def fx_main():
    fixture = Path(__file__).resolve()
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--source-root', type=Path, default=fixture.parents[5])
    parser.add_argument('--cc', default=os.environ.get('CC', 'cc'))
    parser.add_argument('--sanitize', action='store_true')
    args = parser.parse_args()

    with tempfile.TemporaryDirectory(prefix='m68kemu-setedithook-') as directory:
        output = Path(directory)
        (output / 'setedithook.inc').write_text(fx_extract_dispatch(args.source_root))
        binary = output / 'test_setedithook'
        command = shlex.split(args.cc) + ['-std=c99', '-Wall', '-Wextra', '-Werror', '-g', '-O1']
        if args.sanitize:
            command += ['-fsanitize=address,undefined', '-fno-sanitize-recover=all']
        command += ['-I', str(output), str(fixture.with_name('test_setedithook.c')), '-o', str(binary)]
        subprocess.run(command, check=True)  # nosec B603 - developer-selected compiler argv
        subprocess.run([str(binary)], check=True)  # nosec B603 - binary built above


if __name__ == '__main__':
    fx_main()
