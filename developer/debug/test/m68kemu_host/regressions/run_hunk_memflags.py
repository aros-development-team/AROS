#!/usr/bin/env python3
"""Exercise hunk placement in the production seglist copy and guest heap."""
# Copyright (C) 2026, The AROS Development Team. All rights reserved.
# Author: Michele Dipace (@kaffeine1)
import argparse
import os
from pathlib import Path
import shlex
import subprocess  # nosec B404 - the developer selects a compiler
import tempfile

from run_child_projection import extract_function, extract_struct
from run_memheader import definitions


def prepare(source, output):
    bridge = source / 'rom/m68kemu'
    memory = bridge / 'm68kemu_memory.c'
    header = bridge / 'm68kemu_intern.h'
    offsets = bridge / 'm68kemu_offsets.h'
    include = source / 'compiler/include'
    constants = definitions(header.read_text(), (
        'M68KEMU_CHIP_END', 'M68KEMU_ROM_BASE', 'M68KEMU_ROM_SIZE', 'M68KEMU_ROM_END',
        'RGN_CHIP', 'RGN_FAST', 'FB_NEXT', 'FB_SIZE',
    ))
    constants += definitions(offsets.read_text(), (
        'M68KEMU_HEAP_HDR', 'M68KEMU_HEAP_MIN_SPLIT', 'M68K_MH_FIRST', 'M68K_MH_FREE',
    ))
    constants += definitions((include / 'exec/memory.h').read_text(encoding='latin-1'), (
        'MEM_BLOCKSIZE', 'MEM_BLOCKMASK', 'MEMB_CHIP', 'MEMF_CHIP', 'MEMB_FAST',
        'MEMF_FAST', 'MEMB_CLEAR', 'MEMF_CLEAR',
    ))
    bptr = (include / 'dos/bptr.h').read_text(encoding='latin-1')
    start = bptr.index('struct AROSSegment\n')
    output.mkdir(parents=True, exist_ok=True)
    (output / 'hunk_constants.inc').write_text(
        constants + bptr[start:bptr.index('/* BCPL strings', start)] +
        extract_struct(header, 'M68KHeapRegion'))
    accessors = ('m68k_to_host', 'm68k_in_mem', 'm68k_read32', 'm68k_write_allowed', 'm68k_write32')
    heap = ('heap_publish', 'M68KEmu_HeapRegion', 'heap_largest', 'heap_alloc_in',
            'M68KEmu_HeapAlloc', 'M68KEmu_HeapFree')
    seglist = ('M68KEmu_LoadHunks', 'M68KEmu_ImageHunk', 'M68KEmu_FreeHunks')
    (output / 'hunk_placement.inc').write_text(
        ''.join(extract_function(header, name) for name in accessors) +
        ''.join(extract_function(memory, name) for name in heap + seglist))


def run(args, output):
    prepare(args.source_root, output)
    if args.prepare_only:
        return
    here = Path(__file__).resolve().parent
    binary = output / 'test_hunk_memflags'
    command = shlex.split(args.cc) + [
        '-std=c99', '-Wall', '-Wextra', '-Werror', '-Wno-unused-parameter', '-g', '-O1',
        '-I' + str(output), '-I' + str(here.parent / 'stubs'),
        str(here / 'test_hunk_memflags.c'), '-o', str(binary)]
    if args.sanitize:
        command += ['-fsanitize=address,undefined', '-fno-sanitize-recover=all']
    subprocess.run(command, check=True)  # nosec B603 - developer-selected compiler argv
    subprocess.run([str(binary)], check=True)  # nosec B603 - binary built above


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--source-root', type=Path, default=Path(__file__).resolve().parents[5])
    parser.add_argument('--build-dir', type=Path)
    parser.add_argument('--cc', default=os.environ.get('CC', 'cc'))
    parser.add_argument('--sanitize', action='store_true')
    parser.add_argument('--prepare-only', action='store_true', help='extract sources without compiling')
    args = parser.parse_args()
    if args.prepare_only and not args.build_dir:
        parser.error('--prepare-only requires --build-dir')
    if args.build_dir:
        run(args, args.build_dir.resolve())
    else:
        with tempfile.TemporaryDirectory(prefix='m68kemu-hunk-memflags-') as path:
            run(args, Path(path))


if __name__ == '__main__':
    main()
