#!/usr/bin/env python3
"""Exercise string extension flags in gadget conversion and writeback."""
# Copyright (C) 2026, The AROS Development Team. All rights reserved.
# Author: Michele Dipace (@kaffeine1)

import argparse
import os
from pathlib import Path
import re
import shlex
import subprocess  # nosec B404 - the developer selects the host compiler
import tempfile

FIXTURE_ROOT = Path(__file__).resolve().parents[5]


def function(source, name):
    match = re.search(
        rf'^static [^\n;]*\b{re.escape(name)}\([^;{{}}]*\)\n\{{.*?^\}}',
        source, re.MULTILINE | re.DOTALL,
    )
    if not match:
        raise ValueError(f'Missing function {name}')
    return match


def prepare(root, output):
    m68k = root / 'rom/m68kemu'
    layout_m68k = FIXTURE_ROOT / 'rom/m68kemu'
    include = FIXTURE_ROOT / 'compiler/include'
    thunks = (m68k / 'm68kemu_thunks.c').read_text()
    intern = (m68k / 'm68kemu_intern.h').read_text()
    offsets = (layout_m68k / 'm68kemu_offsets.h').read_text()
    intuition = (include / 'intuition/intuition.h').read_text(encoding='latin1')
    memory = (include / 'exec/memory.h').read_text(encoding='latin1')
    constants = re.findall(
        r'(?m)^[ \t]*(#define[ \t]+(?:M68K_GAD_\w+|M68K_SI_\w+|'
        r'GFLG_\w+|GACT_\w+|GTYP_\w+|AUTOKNOB|MEM[BF]_CLEAR|'
        r'M68KEMU_MAX_GADGETS)\b[^\n]*)',
        '\n'.join(((layout_m68k / 'm68kemu_thunks.c').read_text(),
                   (layout_m68k / 'm68kemu_intern.h').read_text(),
                   offsets, intuition, memory)),
    )
    layouts = (layout_m68k / 'm68k_offsets.txt').read_text()
    for struct, field in (('StringInfo', 'Extension'), ('StringExtend', 'WorkBuffer')):
        offset = re.search(rf'(?m)^OFF\|{struct}\|{field}\|(\d+)\|', layouts)
        if not offset:
            raise ValueError(f'Missing guest offset for {struct}.{field}')
        constants.append(f'#define GUEST_{struct.upper()}_{field.upper()} {offset[1]}')

    structs = [re.search(rf'(?ms)^struct {name}\n\{{.*?^\}};', intuition)[0]
               for name in ('Gadget', 'IntuiText', 'Image', 'PropInfo', 'StringInfo')]
    (output / 'gadget_layout.inc').write_text('\n'.join(constants + structs) + '\n')

    accessors = [function(intern, name)[0] for name in (
        'm68k_in_mem', 'm68k_read16', 'm68k_read32', 'm68k_write_allowed',
        'm68k_write16', 'm68k_write32',
    )]
    parts = [function(thunks, name)[0] for name in ('gadget_native', 'gadget_index', 'gadgets_from_m68k')]
    # gadgets_sync_back() skips the gadgets of ended requesters and ends by
    # dropping their twins, which are not under test here.
    parts.append('static BOOL requester_gadget_ended(struct M68KEmuContext *ctx, struct Gadget *g)'
                 ' { (void)ctx; (void)g; return 0; }\n'
                 'static void requesters_drop_ended(struct M68KEmuContext *ctx) { (void)ctx; }')
    parts.append(function(thunks, 'gadgets_sync_back')[0])
    (output / 'gadget_thunks.inc').write_text('\n\n'.join(accessors + parts) + '\n')


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--source-root', type=Path, default=FIXTURE_ROOT)
    parser.add_argument('--cc', default=os.environ.get('CC', 'cc'))
    parser.add_argument('--sanitize', action='store_true')
    args = parser.parse_args()

    with tempfile.TemporaryDirectory(prefix='m68kemu-string-extend-flag-') as name:
        output = Path(name)
        prepare(args.source_root, output)
        exe = output / 'test_string_extend_flag'
        command = shlex.split(args.cc) + [
            '-std=c99', '-Wall', '-Wextra', '-Werror', '-O1', '-g',
            '-I' + str(output), str(Path(__file__).with_name('test_string_extend_flag.c')),
            '-o', str(exe),
        ]
        if args.sanitize:
            command += ['-fsanitize=address,undefined', '-fno-sanitize-recover=all',
                        '-fno-omit-frame-pointer']
        subprocess.run(command, check=True)  # nosec B603
        return subprocess.run([str(exe)]).returncode  # nosec B603


if __name__ == '__main__':
    raise SystemExit(main())
