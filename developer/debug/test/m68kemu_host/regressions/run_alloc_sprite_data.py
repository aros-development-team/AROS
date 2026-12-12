#!/usr/bin/env python3
"""Exercise the graphics AllocSpriteDataA vector with a recording native call."""
# Copyright (C) 2026, The AROS Development Team. All rights reserved.

import argparse
import os
from pathlib import Path
import re
import shlex
import subprocess  # nosec B404 - the developer selects the host compiler
import sys
import tempfile

sys.dont_write_bytecode = True
from run_rastport_area_pattern import extract_function, graphics_table


def run(args, output):
    root = args.source_root.resolve()
    rom = root / 'rom/m68kemu'
    header = rom / 'm68kemu_intern.h'
    offsets = rom / 'm68kemu_offsets.h'
    shadow = rom / 'm68kemu_shadow.c'
    tags = rom / 'm68kemu_tags.c'
    thunks, generated = rom / 'm68kemu_thunks.c', rom / 'm68kemu_thunks_gen.c'
    thunk_text = thunks.read_text()
    manual = graphics_table(thunk_text, 'manual')
    fallback = graphics_table(generated.read_text(), 'gen')
    dispatch = (rom / 'm68kemu_moira.cpp').read_text()
    first = dispatch.index('for (ULONG j = 0; j < lib->num_thunks; j++)')
    second = dispatch.index('for (ULONG j = 0; j < lib->num_gen_thunks; j++)')
    assert first < second and 'return;' in dispatch[first:second]
    path, name = (thunks, manual['1020']) if '1020' in manual else (generated, fallback['1020'])

    sprite_h = (root / 'compiler/include/graphics/sprite.h').read_text(encoding='latin-1')
    sprite_defs = re.findall(r'(?m)^[ \t]*#define[ \t]+SPRITEA_\w+[^\n]*', sprite_h)
    defines = '\n'.join((header.read_text(), offsets.read_text()))
    constants = list(sprite_defs)
    for cname in ('M68KEMU_HEAP_BASE', 'M68KEMU_HANDLE_BASE', 'M68KEMU_MAX_SHADOWS', 'M68K_SCR_BITMAP'):
        m = re.search(r'(?m)^[ \t]*#define[ \t]+' + cname + r'\b[^\n]*', defines)
        if not m:
            raise ValueError(f'Missing constant {cname}')
        constants.append(m[0].lstrip())
    (output / 'constants.inc').write_text('\n'.join(constants) + '\n')

    parts = [extract_function(header, fn) for fn in (
        'host_to_m68k', 'm68k_in_mem', 'm68k_read16', 'm68k_read32', 'm68k_to_host_or_shadow')]
    parts.extend(extract_function(tags, fn) for fn in ('item_ok', 'next_item', 'm68k_next_tag'))
    typed = 'm68k_to_native_taglist_typed'
    if re.search(r'(?m)^struct TagItem \*' + typed + r'\s*\(', shadow.read_text(encoding='latin-1')):
        parts.append(extract_function(shadow, typed))
    parts.append(extract_function(shadow, 'm68k_to_native_taglist'))
    parts.append(re.search(r'(?m)^struct M68KBitMapView\b[^\n]*', thunk_text)[0] + '\n')
    parts.extend(extract_function(thunks, fn) for fn in (
        'shadow_lookup', 'bitmap_view', 'bitmap_native', 'm68k_bitmap_in'))
    parts.append(extract_function(path, name))
    parts.append(f'#define CALL_ALLOC_SPRITE_DATA {name}\n')
    (output / 'thunk.inc').write_text(''.join(parts))

    exe = output / 'test_alloc_sprite_data'
    flags = ['-fsanitize=address,undefined', '-fno-sanitize-recover=all'] if args.sanitize else []
    subprocess.run(shlex.split(args.cc) + flags + [  # nosec B603
        '-std=c99', '-Wall', '-Wextra', '-Werror', '-Wno-unused-function', '-O1', '-g',
        '-I' + str(output), str(Path(__file__).with_name('test_alloc_sprite_data.c')), '-o', str(exe),
    ], check=True)
    return subprocess.run([str(exe)]).returncode  # nosec B603


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--source-root', type=Path, default=Path(__file__).resolve().parents[5])
    parser.add_argument('--build-dir', type=Path)
    parser.add_argument('--cc', default=os.environ.get('CC', 'cc'))
    parser.add_argument('--sanitize', action='store_true')
    args = parser.parse_args()
    if args.build_dir:
        args.build_dir.mkdir(parents=True, exist_ok=True)
        return run(args, args.build_dir.resolve())
    with tempfile.TemporaryDirectory(prefix='m68kemu-alloc-sprite-data-') as path:
        return run(args, Path(path))


if __name__ == '__main__':
    raise SystemExit(main())
