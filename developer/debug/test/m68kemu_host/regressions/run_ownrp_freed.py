#!/usr/bin/env python3
"""Run the SHADOW_OWNRP eviction and teardown regression."""
# Copyright (C) 2026, The AROS Development Team. All rights reserved.
# Author: Michele Dipace (@kaffeine1)

import argparse
import os
from pathlib import Path
import re
import shlex
import subprocess  # nosec B404 - invokes the developer-selected compiler and test
import tempfile


def function(path, name):
    """Extract one top-level C function definition, preserving line numbers."""
    source = path.read_text()
    masked = re.sub(r'//[^\n]*|/\*[\s\S]*?\*/|"(?:\\.|[^"\\])*"|\'(?:\\.|[^\'\\])*\'',
                    lambda m: ''.join('\n' if c == '\n' else ' ' for c in m[0]), source)
    match = re.search(r'(?m)^\w[^\n;{}]*\b' + re.escape(name) + r'\s*\([^;{}]*\)[^;{}]*\{', masked)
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
        match = re.search(r'^[ \t]*#define[ \t]+' + name + r'[ \t]+([^\n]+)', source, re.M)
        if not match:
            raise ValueError(f'definition of {name} not found')
        result.append(f'#define {name} {match[1]}\n')
    return ''.join(result)


def prepare(root, output):
    bridge = root / 'rom/m68kemu'
    header = bridge / 'm68kemu_intern.h'
    offsets = bridge / 'm68kemu_offsets.h'
    memory = bridge / 'm68kemu_memory.c'
    thunks = bridge / 'm68kemu_thunks.c'

    header_text = header.read_text()
    offsets_text = offsets.read_text()
    thunks_text = thunks.read_text()

    constants = (
        definitions(header_text, (
            'M68KEMU_MAX_SHADOWS', 'M68KEMU_MAX_TASKS', 'M68KEMU_HANDLE_BASE',
            'M68KEMU_HEAP_BASE', 'M68KEMU_CHIP_END',
            'M68KEMU_ROM_BASE', 'M68KEMU_ROM_SIZE', 'M68KEMU_ROM_END',
            'RGN_CHIP', 'RGN_FAST', 'FB_NEXT', 'FB_SIZE',
        )) +
        definitions(offsets_text, ('M68KEMU_HEAP_HDR', 'M68KEMU_HEAP_MIN_SPLIT')) +
        definitions(thunks_text, ('SHADOW_OWNRP',))
    )
    # A tree from before the resolver copied RastPort fields in has none of these.
    optional = '\n'.join((header_text, offsets_text, thunks_text))
    for name in ('M68KEMU_RP_SEEN_SIZE', 'M68KEMU_RP_SEEN_MAX', 'M68K_SIZEOF_RASTPORT',
                 'SHADOW_NATIVE_RP', 'M68K_RP_FLAGS_PUBLIC'):
        match = re.search(r'^[ \t]*#define[ \t]+' + name + r'[ \t]+([^\n]+)', optional, re.M)
        if match:
            constants += f'#define {name} {match[1]}\n'
    (output / 'constants.inc').write_text(constants)

    m = re.search(r'(?m)^struct M68KOwnRP\s*\{[^}]+\};', thunks_text)
    if not m:
        raise ValueError('struct M68KOwnRP not found')
    ownrp_struct = m.group(0) + '\n'

    prod = ownrp_struct
    prod += function(thunks, 'shadow_register')
    prod += function(thunks, 'shadow_lookup')
    if 'rp_fields_in(' in thunks_text:
        prod += function(thunks, 'rp_seen')
        prod += function(thunks, 'rp_fields_in')
    prod += function(thunks, 'own_rp_in')
    prod += function(thunks, 'resolve_rp')
    for fn in ('own_rp_free', 'm68k_own_rps_freed', 'm68k_own_rps_cleanup'):
        if re.search(r'(?m)^(?:static\s+)?void\s+' + fn + r'\s*\(', thunks_text):
            prod += function(thunks, fn)
    prod += function(memory, 'M68KEmu_DestroyContext')
    prod += function(memory, 'M68KEmu_HeapRegion')
    prod += function(memory, 'heap_largest')
    prod += function(memory, 'heap_alloc_in')
    prod += function(memory, 'M68KEmu_HeapAlloc')
    prod += function(memory, 'M68KEmu_HeapFree')
    prod += function(header, 'm68k_to_host_or_shadow')

    (output / 'production.inc').write_text(prod)


def run(args, output):
    output.mkdir(parents=True, exist_ok=True)
    prepare(args.source_root, output)
    if args.prepare_only:
        return 0
    exe = output / 'test_ownrp_freed'
    command = shlex.split(args.cc) + [
        '-std=c99', '-Wall', '-Wextra', '-Werror', '-Wno-unused-parameter',
        '-Wno-unused-function', '-g', '-O1', '-I' + str(output),
        str(Path(__file__).with_name('test_ownrp_freed.c')), '-o', str(exe),
    ]
    if args.sanitize:
        command += ['-fsanitize=address,undefined', '-fno-sanitize-recover=all']
    subprocess.run(command, check=True)  # nosec B603 - developer-selected compiler or fixture
    return subprocess.run([exe]).returncode  # nosec B603 - developer-selected compiler or fixture


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--source-root', type=Path,
                        default=Path(__file__).resolve().parents[5])
    parser.add_argument('--build-dir', type=Path)
    parser.add_argument('--cc', default=os.environ.get('CC', 'cc'))
    parser.add_argument('--sanitize', action='store_true')
    parser.add_argument('--prepare-only', action='store_true')
    args = parser.parse_args()
    if args.build_dir:
        return run(args, args.build_dir.resolve())
    if args.prepare_only:
        parser.error('--prepare-only requires --build-dir')
    with tempfile.TemporaryDirectory(prefix='m68kemu-test_ownrp_freed-') as path:
        return run(args, Path(path))


if __name__ == '__main__':
    raise SystemExit(main())
