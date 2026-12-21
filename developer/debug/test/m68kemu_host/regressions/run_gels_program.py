#!/usr/bin/env python3
"""Exercise the graphics GELS vectors with recording native calls."""
# Copyright (C) 2026, The AROS Development Team. All rights reserved.

import argparse
import os
from pathlib import Path
import shlex
import subprocess  # nosec B404 - the developer selects the host compiler
import sys
import tempfile

sys.dont_write_bytecode = True
from run_rastport_area_pattern import (
    extract_function as fx_extract_function,
    graphics_table as fx_graphics_table,
)


def fx_extract(source):
    m68k = source / 'rom/m68kemu'
    header = m68k / 'm68kemu_intern.h'
    parts = [fx_extract_function(header, name) for name in (
        'm68k_in_mem', 'm68k_read32', 'm68k_write_allowed',
        'm68k_write16', 'm68k_write32',
    )]

    vectors = set(range(96, 175, 6)) | {600}
    for suffix, filename in (('manual', 'm68kemu_thunks.c'),
                             ('gen', 'm68kemu_thunks_gen.c')):
        path = m68k / filename
        table = fx_graphics_table(path.read_text(), suffix)
        rows = [(int(lvo), name) for lvo, name in table.items() if int(lvo) in vectors]
        for name in dict.fromkeys(name for _, name in rows):
            parts.append(fx_extract_function(path, name))
        # An empty manual selection on the base still forms a valid C array.
        parts.append(f'static const struct fx_thunk_entry fx_{suffix}[] = {{')
        parts.extend(f'    {{ {lvo}, {name} }},' for lvo, name in rows)
        parts.append('    { 0, NULL }\n};')

    return '\n'.join(parts) + '\n'


def fx_run(args, output):
    (output / 'gels_thunks.inc').write_text(fx_extract(args.source_root.resolve()))
    executable = output / 'test_gels_program'
    command = shlex.split(args.cc) + [
        '-std=c99', '-Wall', '-Wextra', '-Werror', '-Wno-unused-function',
        '-O1', '-g', '-I' + str(output),
        str(Path(__file__).with_name('test_gels_program.c')), '-o', str(executable),
    ]
    if args.sanitize:
        command += ['-fsanitize=address,undefined', '-fno-sanitize-recover=all',
                    '-fno-omit-frame-pointer']
    subprocess.run(command, check=True)  # nosec B603
    return subprocess.run([str(executable)]).returncode  # nosec B603


def fx_main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--source-root', type=Path,
                        default=Path(__file__).resolve().parents[5])
    parser.add_argument('--cc', default=os.environ.get('CC', 'cc'))
    parser.add_argument('--sanitize', action='store_true')
    with tempfile.TemporaryDirectory(prefix='m68kemu-gels-program-') as name:
        return fx_run(parser.parse_args(), Path(name))


if __name__ == '__main__':
    raise SystemExit(fx_main())
