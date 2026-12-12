#!/usr/bin/env python3
"""Check that the fields a program writes into a RastPort reach native calls."""
# Copyright (C) 2026, The AROS Development Team. All rights reserved.
# Author: Michele Dipace (@kaffeine1)

import argparse
import os
from pathlib import Path
import re
import shlex
import subprocess  # nosec B404 - the developer selects the host compiler
import tempfile

from run_rastport_area_pattern import extract_function, graphics_table


def prepare(source, output):
    output.mkdir(parents=True)
    m68k = source / 'rom/m68kemu'
    header = m68k / 'm68kemu_intern.h'
    thunks = m68k / 'm68kemu_thunks.c'
    generated = m68k / 'm68kemu_thunks_gen.c'
    thunk_text = thunks.read_text()
    defines = '\n'.join((header.read_text(), (m68k / 'm68kemu_offsets.h').read_text(),
                         thunk_text))
    constants = []
    # A tree from before the resolver copied RastPort fields in has none of these.
    optional = ('SHADOW_NATIVE_RP', 'M68KEMU_RP_SEEN_SIZE', 'M68KEMU_RP_SEEN_MAX',
                'M68K_RP_FLAGS_PUBLIC')
    for name in ('M68KEMU_MAX_SHADOWS', 'M68KEMU_HANDLE_BASE', 'SHADOW_OWNRP',
                 'M68K_SIZEOF_RASTPORT') + optional:
        match = re.search(r'(?m)^[ \t]*#define[ \t]+' + name + r'\b[^\n]*', defines)
        if match:
            constants.append(match[0].lstrip())
        elif name not in optional:
            raise ValueError(f'Missing constant {name}')
    # What open_screen() needs, as backfill's fixture takes them
    native = source / 'compiler/include'
    for path, names in (
        (native / 'utility/tagitem.h', r'TAG_(DONE|IGNORE|MORE|USER)'),
        (native / 'intuition/screens.h', r'SA_\w+|CUSTOMBITMAP'),
        (native / 'graphics/gfx.h', r'BMA_DEPTH'),
        (native / 'graphics/modeid.h', r'INVALID_ID'),
        (native / 'graphics/text.h', r'FS_NORMAL|FP[BF]_(ROMFONT|DESIGNED)'),
        (m68k / 'm68kemu_offsets.h', r'M68K_SCR_\w+|M68K_SIZEOF_SCREEN'),
        (m68k / 'm68kemu_shadow.h', r'M68K_SHADOW_SCREEN'),
    ):
        for line in path.read_text(encoding='latin-1').splitlines():
            if re.match(r'^[ \t]*#define[ \t]+(?:' + names + r')\b', line):
                constants.append(line.split('/*', 1)[0].strip())

    parts = [extract_function(header, name) for name in (
        'm68k_in_mem', 'm68k_read16', 'm68k_read32', 'm68k_write_allowed',
        'm68k_write16', 'm68k_write32')]
    parts.append(re.search(r'(?m)^struct M68KOwnRP\b[^\n]*', thunk_text)[0])
    fields = ('rp_seen', 'rp_fields_in') if 'rp_fields_in(' in thunk_text else ()
    parts.extend(extract_function(thunks, name) for name in
                 fields + ('own_rp_in', 'resolve_rp', 'rp_state_out'))
    parts.append(re.search(r'(?m)^struct screen_req\b[^}]*\};', thunk_text)[0])
    parts.append(extract_function(thunks, 'open_screen'))

    manual = graphics_table(thunk_text, 'manual')
    fallback = graphics_table(generated.read_text(), 'gen')
    for api, vector in (('DRAW', '246'), ('SETOUTLINEPEN', '978'),
                        ('SETWRITEMASK', '984')):
        path, name = (thunks, manual[vector]) if vector in manual else (
            generated, fallback[vector])
        parts.append(extract_function(path, name))
        parts.append(f'#define CALL_{api} {name}')

    (output / 'constants.inc').write_text('\n'.join(constants) + '\n')
    (output / 'thunks.inc').write_text('\n'.join(parts) + '\n')


def run(args, output):
    prepare(args.source_root.resolve(), output)
    if args.prepare_only:
        return 0
    exe = output / 'test_rastport_fields_in'
    command = shlex.split(args.cc) + [
        '-std=c99', '-Wall', '-Wextra', '-Werror', '-Wno-unused-function',
        '-O1', '-g', '-I' + str(output),
        str(Path(__file__).with_name('test_rastport_fields_in.c')), '-o', str(exe),
    ]
    if args.sanitize:
        command += ['-fsanitize=address,undefined', '-fno-sanitize-recover=all',
                    '-fno-omit-frame-pointer']
    subprocess.run(command, check=True)  # nosec B603
    return subprocess.run([str(exe)]).returncode  # nosec B603


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--source-root', type=Path,
                        default=Path(__file__).resolve().parents[5])
    parser.add_argument('--build-dir', type=Path)
    parser.add_argument('--cc', default=os.environ.get('CC', 'cc'))
    parser.add_argument('--sanitize', action='store_true')
    parser.add_argument('--prepare-only', action='store_true')
    args = parser.parse_args()
    if args.prepare_only and args.build_dir is None:
        parser.error('--prepare-only requires --build-dir')
    if args.build_dir:
        return run(args, args.build_dir.resolve())
    with tempfile.TemporaryDirectory(prefix='m68kemu-rastport-fields-in-') as name:
        return run(args, Path(name) / 'case')


if __name__ == '__main__':
    raise SystemExit(main())
