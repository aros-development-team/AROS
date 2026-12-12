#!/usr/bin/env python3
"""Exercise the graphics area-pattern thunks with recording native calls."""
# Copyright (C) 2026, The AROS Development Team. All rights reserved.
# Author: Michele Dipace (@kaffeine1)

import argparse
import os
from pathlib import Path
import re
import shlex
import subprocess  # nosec B404 - the developer selects the host compiler
import tempfile


def extract_function(path, name):
    source = path.read_text()
    masked = re.sub(
        r'//[^\n]*|/\*[\s\S]*?\*/|"(?:\\.|[^"\\])*"|\'(?:\\.|[^\'\\])*\'',
        lambda match: ''.join('\n' if c == '\n' else ' ' for c in match[0]),
        source,
    )
    match = re.search(
        r'(?m)^(?=\S)[^\n;{}]*\b' + re.escape(name) +
        r'\s*\([^;{}]*\)[^;{}]*\{', masked)
    if not match:
        raise ValueError(f'{path}: definition of {name} not found')
    end = masked.index('{', match.start()) + 1
    depth = 1
    while depth:
        depth += (masked[end] == '{') - (masked[end] == '}')
        end += 1
    line = source[:match.start()].count('\n') + 1
    return f'#line {line} "{path.name}"\n' + source[match.start():end] + '\n'


def graphics_table(source, suffix):
    table = source.split(f'm68kemu_thunks_graphics_{suffix}[] = {{', 1)[1]
    return dict(re.findall(r'\{\s*(\d+)\s*,\s*(\w+)\s*\}', table.split('};', 1)[0]))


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
    # An older tree has neither the pattern offsets nor the RastPort field state.
    optional = ('M68K_RP_AREAPTRN', 'M68K_RP_AREAPTSZ', 'SHADOW_NATIVE_RP',
                'M68KEMU_RP_SEEN_SIZE', 'M68KEMU_RP_SEEN_MAX', 'M68K_RP_FLAGS_PUBLIC')
    for name in ('M68KEMU_MAX_SHADOWS', 'M68KEMU_HANDLE_BASE', 'SHADOW_OWNRP',
                 'M68K_SIZEOF_RASTPORT', 'M68K_RP_TMPRAS', 'M68K_RP_AREAINFO') + optional:
        match = re.search(r'(?m)^[ \t]*#define[ \t]+' + name + r'\b[^\n]*', defines)
        if match:
            constants.append(match[0].lstrip())
        elif name not in optional:
            raise ValueError(f'Missing constant {name}')

    parts = [extract_function(header, name) for name in (
        'm68k_in_mem', 'm68k_read16', 'm68k_read32', 'm68k_to_host_or_shadow')]
    parts.append(re.search(r'(?m)^struct M68KOwnRP\b[^\n]*', thunk_text)[0])
    fields = ('rp_seen', 'rp_fields_in') if 'rp_fields_in(' in thunk_text else ()
    parts.extend(extract_function(thunks, name) for name in (
        'shadow_lookup',) + fields + ('own_rp_in', 'resolve_rp', 'area_rp'))
    pattern_state = re.search(r'(?m)^struct M68KRPAreaPtrn\b[^}]*\};', thunk_text)
    if pattern_state:
        parts.append(pattern_state[0])
        parts.extend(extract_function(thunks, name) for name in (
            'rp_areaptrn_in', 'rp_areaptrn_out'))

    manual = graphics_table(thunk_text, 'manual')
    fallback = graphics_table(generated.read_text(), 'gen')
    # Dispatch returns from a manual match before searching generated thunks.
    dispatch = (m68k / 'm68kemu_moira.cpp').read_text()
    first = dispatch.index('for (ULONG j = 0; j < lib->num_thunks; j++)')
    second = dispatch.index('for (ULONG j = 0; j < lib->num_gen_thunks; j++)')
    assert first < second and 'return;' in dispatch[first:second]
    for api, vector in (('RECTFILL', '306'), ('BLTPATTERN', '312'),
                        ('AREAEND', '264'), ('FLOOD', '330')):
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
    exe = output / 'test_rastport_area_pattern'
    command = shlex.split(args.cc) + [
        '-std=c99', '-Wall', '-Wextra', '-Werror', '-Wno-unused-function',
        '-O1', '-g', '-I' + str(output),
        str(Path(__file__).with_name('test_rastport_area_pattern.c')), '-o', str(exe),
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
    with tempfile.TemporaryDirectory(prefix='m68kemu-rastport-area-pattern-') as name:
        return run(args, Path(name) / 'case')


if __name__ == '__main__':
    raise SystemExit(main())
