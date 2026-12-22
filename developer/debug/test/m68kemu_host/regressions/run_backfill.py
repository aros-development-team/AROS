#!/usr/bin/env python3
"""Exercise the selected window and screen thunks with recording native calls."""
# Copyright (C) 2026, The AROS Development Team. All rights reserved.
# Author: Michele Dipace (@kaffeine1)

import argparse
import os
from pathlib import Path
import re
import shlex
import subprocess  # nosec B404 - the developer selects the host compiler
import tempfile

from run_bitmap_result import extract_function


def prepare(root, output):
    output.mkdir(parents=True, exist_ok=True)
    emu = root / 'rom/m68kemu'
    native = root / 'compiler/include'
    thunks = emu / 'm68kemu_thunks.c'
    source = thunks.read_text()
    defines = []
    for path, names in (
        (native / 'utility/tagitem.h', r'TAG_(DONE|IGNORE|MORE|SKIP|USER)'),
        (native / 'exec/memory.h', r'MEMF_(ANY|CLEAR)|MEMB_CLEAR'),
        (native / 'exec/nodes.h', r'NT_MSGPORT'),
        (native / 'intuition/intuition.h', r'WA_\w+|IDCMP_\w+'),
        (native / 'intuition/screens.h', r'SA_\w+|CUSTOMSCREEN|CUSTOMBITMAP'),
        (native / 'graphics/layers.h', r'LAYERS_(NO)?BACKFILL'),
        (native / 'graphics/gfx.h', r'BMA_DEPTH'),
        (native / 'graphics/modeid.h', r'INVALID_ID'),
        (native / 'graphics/text.h', r'FS_NORMAL|FP[BF]_(ROMFONT|DESIGNED)'),
        (emu / 'm68kemu_offsets.h', r'M68K_(NW|NS|SCR)_\w+|M68K_SIZEOF_(NEWSCREEN|SCREEN|RASTPORT)'),
        (emu / 'm68kemu_offsets.h', r'M68K_(WIN|LAYER)_\w+|M68K_RP_LAYER|'
                                    r'M68K_SIZEOF_(WINDOW_SHADOW|LAYER_SHADOW|MSGPORT)'),
        (emu / 'm68kemu_intern.h', r'M68KEMU_(HANDLE_BASE|MAX_SHADOWS|MAX_GROWN)'),
        (emu / 'm68kemu_shadow.h', r'M68K_SHADOW_(SCREEN|WINDOW|LAYER)'),
    ):
        for line in path.read_text(encoding='latin-1').splitlines():
            if re.match(r'^[ \t]*#define[ \t]+(?:' + names + r')\b', line):
                # Only the definition belongs in the fixture, including when
                # its trailing comment continues to the next line.
                defines.append(line.split('/*', 1)[0].strip())
    offsets = (emu / 'm68k_offsets.txt').read_text()
    for kind, field in (('Window', 'UserData'), ('Window', 'MinWidth'), ('Window', 'XOffset'),
                        ('Window', 'MoreFlags'), ('MsgPort', 'mp_SigBit')):
        offset = re.search(rf'^OFF\|{kind}\|{field}\|(\d+)\|', offsets, re.M)[1]
        defines.append(f'#define {kind}_{field} {offset}')
    (output / 'backfill_constants.inc').write_text('\n'.join(defines) + '\n')

    accessors = ('m68k_in_mem', 'm68k_read16', 'm68k_read32', 'm68k_write_allowed',
                 'm68k_write16', 'm68k_write32', 'm68k_to_host',
                 'm68k_to_host_or_shadow', 'host_to_m68k')
    (output / 'backfill_access.inc').write_text(''.join(
        extract_function(emu / 'm68kemu_intern.h', name) for name in accessors))

    parts = [extract_function(emu / 'm68kemu_tags.c', name)
             for name in ('item_ok', 'next_item', 'm68k_next_tag')]
    parts.append(re.search(r'^struct screen_req\b[^}]*\};', source, re.M)[0] + '\n')
    parts.extend(extract_function(thunks, name) for name in (
        'shadow_register', 'shadow_lookup', 'shadow_remove', 'grow_of',
        'newwindow_tags', 'window_tags_from_m68k', 'window_userport_in',
        'window_userport_sync', 'setup_window_shadow', 'm68k_window_shadow', 'program_window_shadow',
        'newscreen_in', 'open_screen'))

    # The library installs this manual table. Dispatch checks it before
    # generated entries and returns on a match.
    assert 'manual = m68kemu_thunks_intuition_manual;' in source
    dispatch = (emu / 'm68kemu_moira.cpp').read_text()
    manual = dispatch.index('for (ULONG j = 0; j < lib->num_thunks; j++)')
    generated = dispatch.index('for (ULONG j = 0; j < lib->num_gen_thunks; j++)')
    assert manual < generated and 'return;' in dispatch[manual:generated]
    table = source.split('m68kemu_thunks_intuition_manual[] = {', 1)[1].split('};', 1)[0]
    entries = dict(re.findall(r'\{\s*(\d+)\s*,\s*(\w+)\s*\}', table))
    for offset, api in (('204', 'OpenWindow'), ('606', 'OpenWindowTagList'), ('612', 'OpenScreenTagList'),
                        ('198', 'OpenScreen'), ('150', 'ModifyIDCMP')):
        name = entries[offset]
        parts.append(extract_function(thunks, name))
        parts.append(f'#define CALL_{api} {name}\n')
    (output / 'backfill_thunks.inc').write_text(''.join(parts))


def run(args, output):
    prepare(args.source_root, output)
    if args.prepare_only:
        return
    here = Path(__file__).resolve().parent
    exe = output / 'test_backfill'
    sanitizer = ['-fsanitize=address,undefined', '-fno-sanitize-recover=all'] if args.sanitize else []
    command = shlex.split(args.cc) + [
        '-std=c99', '-Wall', '-Wextra', '-Werror', '-Wno-unused-parameter',
        '-g', '-O1', '-I' + str(output), str(here / 'test_backfill.c'), '-o', str(exe),
    ] + sanitizer
    subprocess.run(command, check=True)  # nosec B603 - developer-selected compiler argv
    subprocess.run([str(exe)], check=True)  # nosec B603 - local fixture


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
        with tempfile.TemporaryDirectory(prefix='m68kemu-backfill-') as tmp:
            run(args, Path(tmp))


if __name__ == '__main__':
    main()
