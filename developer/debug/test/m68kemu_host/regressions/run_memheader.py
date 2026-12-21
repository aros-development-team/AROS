#!/usr/bin/env python3
"""Build the classic MemHeader handlers or guest heap with a standalone C fixture."""
# Copyright (C) 2026, The AROS Development Team. All rights reserved.
import argparse
import os
from pathlib import Path
import re
import shlex
import subprocess  # nosec B404 - the developer selects a compiler
import tempfile


def function(path, name):
    source = path.read_text()
    masked = re.sub(r'//[^\n]*|/\*[\s\S]*?\*/|"(?:\\.|[^"\\])*"|\'(?:\\.|[^\'\\])*\'',
                    lambda m: ''.join('\n' if c == '\n' else ' ' for c in m[0]), source)
    match = re.search(r'(?m)^[^\n;{}]*\b' + re.escape(name) + r'\s*\([^;{}]*\)[^;{}]*\{', masked)
    if not match:
        raise ValueError(f'{path}: definition of {name} not found')
    end = masked.index('{', match.start()) + 1
    depth = 1
    while depth:
        depth += (masked[end] == '{') - (masked[end] == '}')
        end += 1
    line = source[:match.start()].count('\n') + 1
    return f'#line {line} "{path.name}"\n' + source[match.start():end] + '\n'


def definitions(source, names):
    result = []
    for name in names:
        match = re.search(r'^#define[ \t]+' + name + r'[ \t]+([^\n]+)', source, re.M)
        if not match:
            raise ValueError(f'definition of {name} not found')
        result.append(f'#define {name} {match[1]}\n')
    return ''.join(result)


def prepare_heap(args, output, thunks):
    bridge = args.source_root / 'rom/m68kemu'
    memory = bridge / 'm68kemu_memory.c'
    header = bridge / 'm68kemu_intern.h'
    offsets = bridge / 'm68kemu_offsets.h'
    exec_memory = args.source_root / 'compiler/include/exec/memory.h'
    constants = definitions(header.read_text(), (
        'RGN_CHIP', 'RGN_FAST', 'M68KEMU_CHIP_END', 'FB_NEXT', 'FB_SIZE',
        'M68KEMU_ROM_BASE', 'M68KEMU_ROM_SIZE', 'M68KEMU_ROM_END',
    )) + definitions(offsets.read_text(), ('M68KEMU_HEAP_HDR', 'M68KEMU_HEAP_MIN_SPLIT'))
    constants += definitions(exec_memory.read_text(encoding='latin-1'), (
        'MEM_BLOCKSIZE', 'MEM_BLOCKMASK', 'MEMB_CHIP', 'MEMF_CHIP', 'MEMB_FAST',
        'MEMF_FAST', 'MEMB_CLEAR', 'MEMF_CLEAR', 'MEMB_TOTAL', 'MEMF_TOTAL',
        'MEMB_LARGEST', 'MEMF_LARGEST',
    ))
    (output / 'heap_constants.inc').write_text(constants)
    heap = ('heap_publish', 'M68KEmu_HeapRegion', 'heap_largest', 'M68KEmu_HeapAvail',
            'M68KEmu_HeapAllocAbs', 'heap_alloc_in', 'M68KEmu_HeapAlloc', 'M68KEmu_HeapFree')
    handlers = ('thunk_exec_AllocMem', 'thunk_exec_FreeMem', 'thunk_exec_AllocAbs_m',
                'is_pool', 'thunk_exec_CreatePool', 'thunk_exec_AllocPooled',
                'pool_unlink_free', 'thunk_exec_FreePooled', 'thunk_exec_DeletePool',
                'thunk_exec_AllocVec', 'thunk_exec_FreeVec', 'thunk_exec_AvailMem')
    (output / 'heap.inc').write_text(
        function(header, 'm68k_in_mem') + ''.join(function(memory, name) for name in heap) +
        definitions(thunks.read_text(), ('POOL_MAGIC', 'POOL_HDR')) +
        ''.join(function(thunks, name) for name in handlers))


def run(args, output):
    bridge = args.source_root / 'rom/m68kemu'
    header, offsets = bridge / 'm68kemu_intern.h', bridge / 'm68kemu_offsets.h'
    thunks = args.thunks or bridge / 'm68kemu_thunks.c'
    source = thunks.read_text()
    start = source.index('/* Allocate() and Deallocate() on a ')
    end = source.index('/* -960: GetBitMapAttr', start)
    output.mkdir(parents=True, exist_ok=True)
    line = source[:start].count('\n') + 1
    (output / 'memheader.inc').write_text(f'#line {line} "m68kemu_thunks.c"\n' + source[start:end])
    accessors = ['m68k_read32']
    if re.search(r'^static inline BOOL m68k_write_allowed\s*\(', header.read_text(), re.M):
        accessors.append('m68k_write_allowed')
    accessors.append('m68k_write32')
    (output / 'accessors.inc').write_text('\n'.join(function(header, n) for n in accessors))
    (output / 'constants.inc').write_text(definitions(offsets.read_text(), (
        'M68K_SIZEOF_MEMHEADER', 'M68K_MH_FIRST', 'M68K_MH_FREE',
    )))
    if args.heap_alignment:
        prepare_heap(args, output, thunks)
    if args.prepare_only:
        return
    fixture = 'test_heap_alignment' if args.heap_alignment else 'test_memheader'
    command = shlex.split(args.cc) + ['-std=c99', '-Wall', '-Wextra', '-Werror',
        '-Wno-unused-function', '-O1', '-g', '-I' + str(output),
        str(Path(__file__).with_name(f'{fixture}.c')), '-o', str(output / fixture)]
    if args.heap_alignment:
        command.append('-Wno-unused-parameter')
    if args.sanitize:
        command += ['-fsanitize=address,undefined', '-fno-sanitize-recover=all']
    subprocess.run(command, check=True)  # nosec B603 - explicit compiler argument list
    env = os.environ.copy()
    env.setdefault('ASAN_OPTIONS', 'detect_leaks=0')
    subprocess.run([str(output / fixture)], check=True, env=env)  # nosec B603


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--source-root', type=Path, default=Path(__file__).resolve().parents[5])
    parser.add_argument('--thunks', type=Path, help='test a frozen production source without editing the checkout')
    parser.add_argument('--build-dir', type=Path)
    parser.add_argument('--cc', default=os.environ.get('CC', 'cc'))
    parser.add_argument('--sanitize', action='store_true')
    parser.add_argument('--heap-alignment', action='store_true', help='exercise the heap through Exec thunks')
    parser.add_argument('--prepare-only', action='store_true', help='retain includes for a native C compiler; needs --build-dir')
    args = parser.parse_args()
    if args.prepare_only and not args.build_dir:
        parser.error('--prepare-only requires --build-dir')
    if args.build_dir:
        run(args, args.build_dir.resolve())
    else:
        with tempfile.TemporaryDirectory(prefix='m68kemu-memheader-') as path:
            run(args, Path(path))


if __name__ == '__main__':
    main()
