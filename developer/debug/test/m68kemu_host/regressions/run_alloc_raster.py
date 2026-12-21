#!/usr/bin/env python3
"""Exercise the raster LVOs over extracted guest heap code and recording stubs."""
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
    m68k = source / 'rom/m68kemu'
    intern = m68k / 'm68kemu_intern.h'
    memory = m68k / 'm68kemu_memory.c'
    thunks = m68k / 'm68kemu_thunks.c'
    generated = m68k / 'm68kemu_thunks_gen.c'
    public = source / 'compiler/include'
    headers = (intern, m68k / 'm68kemu_offsets.h', m68k / 'm68kemu_thunks.h',
               public / 'graphics/gfx.h', public / 'exec/memory.h')
    definitions = '\n'.join(path.read_text(encoding='latin1') for path in headers)
    constants = (
        'RASSIZE', 'MEM_BLOCKSIZE', 'MEM_BLOCKMASK', 'MEMB_CHIP', 'MEMF_CHIP',
        'MEMB_FAST', 'MEMF_FAST', 'MEMB_CLEAR', 'MEMF_CLEAR', 'MEMB_LARGEST',
        'MEMF_LARGEST', 'MEMB_TOTAL', 'MEMF_TOTAL', 'M68KEMU_HANDLE_BASE',
        'M68KEMU_HEAP_BASE', 'M68KEMU_HEAP_HDR', 'M68KEMU_HEAP_MIN_SPLIT',
        'M68KEMU_CHIP_END', 'M68KEMU_ROM_BASE', 'M68KEMU_ROM_END', 'M68KEMU_ROM_SIZE',
        'M68K_MH_FIRST', 'M68K_MH_FREE', 'RGN_CHIP', 'RGN_FAST', 'FB_NEXT', 'FB_SIZE',
        'THUNK_A', 'THUNK_D', 'THUNK_PTR',
    )
    macros = [re.search(r'(?m)^[ \t]*(#define[ \t]+' + name + r'\b[^\n]*)',
                        definitions)[1] for name in constants]
    region = re.search(r'(?m)^struct M68KHeapRegion\n\{.*?^\};', definitions, re.S)[0]
    initializer = re.search(r'(?m)^    ctx->rgn\[RGN_CHIP\]\.start\s*=.*?'
                            r'^    m68k_write32\(ctx, ctx->heap_start \+ FB_SIZE, [^\n]*;',
                            memory.read_text(), re.S)[0]

    opening = extract_function(thunks, 'M68KEmu_OpenLibrary')
    assert re.search(r'if \(strcmp\(name, "graphics.library"\) == 0\) \{\s*'
                     r'manual = m68kemu_thunks_graphics_manual;\s*'
                     r'manual_count = m68kemu_thunks_graphics_manual_count;', opening)
    dispatch = (m68k / 'm68kemu_moira.cpp').read_text()
    first = dispatch.index('for (ULONG j = 0; j < lib->num_thunks; j++)')
    second = dispatch.index('for (ULONG j = 0; j < lib->num_gen_thunks; j++)')
    assert first < second and 'return;' in dispatch[first:second]

    raster = []
    for path, kind in ((thunks, 'manual'), (generated, 'gen')):
        entries = graphics_table(path.read_text(), kind)
        rows = []
        for lvo in ('492', '498'):
            if kind == 'manual' and lvo not in entries:
                continue
            name = entries[lvo]
            raster.append(extract_function(path, name))
            rows.append(f'    {{ {lvo}, {name} }},')
        raster += [f'static const struct M68KThunkEntry raster_{kind}[] = {{',
                   *rows, '    { 0, NULL }', '};']

    output.mkdir(parents=True)
    parts = {
        'constants.inc': macros + [region],
        'chip-init.inc': [initializer],
        'accessors.inc': [extract_function(intern, name) for name in (
            'm68k_in_mem', 'm68k_read16', 'm68k_read32', 'm68k_write_allowed',
            'm68k_write16', 'm68k_write32')],
        'heap.inc': [extract_function(memory, name) for name in (
            'heap_publish', 'M68KEmu_HeapRegion', 'heap_largest', 'M68KEmu_HeapAvail',
            'heap_alloc_in', 'M68KEmu_HeapAlloc', 'M68KEmu_HeapFree')],
        'raster.inc': raster,
    }
    for filename, lines in parts.items():
        (output / filename).write_text('\n'.join(lines) + '\n')


def run(args, output):
    prepare(args.source_root.resolve(), output)
    if args.prepare_only:
        return 0
    binary = output / 'test_alloc_raster'
    command = shlex.split(args.cc) + [
        '-std=c99', '-Wall', '-Wextra', '-Werror', '-O1', '-g', '-I' + str(output),
        str(Path(__file__).with_name('test_alloc_raster.c')), '-o', str(binary),
    ]
    if args.sanitize:
        command += ['-fsanitize=address,undefined', '-fno-sanitize-recover=all',
                    '-fno-omit-frame-pointer']
    subprocess.run(command, check=True)  # nosec B603 - developer-selected compiler argv
    return subprocess.run([str(binary)]).returncode  # nosec B603


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--source-root', type=Path, default=Path(__file__).resolve().parents[5])
    parser.add_argument('--build-dir', type=Path)
    parser.add_argument('--cc', default=os.environ.get('CC', 'cc'))
    parser.add_argument('--sanitize', action='store_true')
    parser.add_argument('--prepare-only', action='store_true')
    args = parser.parse_args()
    if args.prepare_only and args.build_dir is None:
        parser.error('--prepare-only requires --build-dir')
    if args.build_dir:
        return run(args, args.build_dir.resolve())
    with tempfile.TemporaryDirectory(prefix='m68kemu-alloc-raster-') as name:
        return run(args, Path(name) / 'case')


if __name__ == '__main__':
    raise SystemExit(main())
