#!/usr/bin/env python3
"""Exercise the public-screen-list vectors through the bridge's table lookup."""
# Copyright (C) 2026, The AROS Development Team. All rights reserved.
# Author: Michele Dipace (@kaffeine1)

import argparse
import os
from pathlib import Path
import re
import shlex
import subprocess  # nosec B404 - the developer selects the compiler
import tempfile

from run_bitmap_result import extract_function


def run(args, output):
    rom = args.source_root / 'rom/m68kemu'
    intern = rom / 'm68kemu_intern.h'
    accessors = ('m68k_read16', 'm68k_read32', 'm68k_write_allowed', 'm68k_write16', 'm68k_write32')
    parts = [extract_function(intern, name) for name in accessors]
    bound = re.search(r'#define\s+M68KEMU_MAX_PUBSCREEN_LOCKS\s+\d+', intern.read_text())
    parts.append(bound[0] if bound else '#define M68KEMU_MAX_PUBSCREEN_LOCKS 16')
    # The release is a function of its own; a source without it gets an
    # empty one, so the fixture builds and its checks say what is missing.
    thunks = (rom / 'm68kemu_thunks.c').read_text()
    if re.search(r'(?m)^void m68k_pubscreen_list_release\(', thunks):
        release = extract_function(rom / 'm68kemu_thunks.c', 'm68k_pubscreen_list_release')
        parts.append(release.replace('void m68k_pubscreen_list_release', 'static void m68k_pubscreen_list_release', 1))
    else:
        parts.append('static void m68k_pubscreen_list_release(struct M68KEmuContext *ctx) {}')
    teardown = extract_function(rom / 'm68kemu_memory.c', 'M68KEmu_DestroyContext')
    parts.append('#define TEARDOWN_RELEASES %d' % ('m68k_pubscreen_list_release(ctx);' in teardown))

    for kind, filename in (('manual', 'm68kemu_thunks.c'), ('gen', 'm68kemu_thunks_gen.c')):
        path = rom / filename
        table = path.read_text().split(f'm68kemu_thunks_intuition_{kind}[] = {{', 1)[1].split('};', 1)[0]
        rows = re.findall(r'\{\s*(522|528)\s*,\s*(\w+)\s*\}', table)
        parts.extend(extract_function(path, name) for _, name in rows)
        parts.append(f'static const struct M68KThunkEntry fixture_{kind}[] = {{\n' +
                     ''.join(f'    {{ {lvo}, {name} }},\n' for lvo, name in rows) + '    { 0, NULL }\n};\n')

    source = (rom / 'm68kemu_moira.cpp').read_text()
    loops = list(re.finditer(
        r'(for \(ULONG j = 0; j < lib->num_(?:gen_)?thunks; j\+\+\))\s*\{\s*'
        r'(if \(lib->(?P<table>(?:gen_)?thunks)\[j\]\.lvo == lvo_offset && lib->(?P=table)\[j\]\.thunk\))', source))
    if [match['table'] for match in loops] != ['thunks', 'gen_thunks']:
        raise ValueError('Intuition vector lookup order changed')
    parts.append('static IPTR dispatch(struct M68KEmuContext *ctx, ULONG lvo_offset)\n{\n'
                 '    const struct FixtureLib *lib = &intuition;\n')
    # Keep the production search and replace the CPU-specific call frame.
    for match in loops:
        parts.append(f'    {match[1]}\n    {{\n        {match[2]}\n' +
                     f'            return lib->{match["table"]}[j].thunk(ctx, NULL);\n    }}\n')
    parts.append('    return 0;\n}\n')
    output.mkdir(parents=True, exist_ok=True)
    (output / 'pubscreenlist.inc').write_text('\n'.join(parts))
    if args.prepare_only:
        return
    binary = output / 'test_pubscreenlist'
    flags = ['-fsanitize=address,undefined', '-fno-sanitize-recover=all'] if args.sanitize else []
    subprocess.run(shlex.split(args.cc) + flags + [  # nosec B603 - developer-selected compiler argv
        '-std=c99', '-Wall', '-Wextra', '-Werror', '-Wno-unused-parameter', '-Wno-unused-function',
        '-g', '-O1', '-I' + str(output), str(Path(__file__).with_name('test_pubscreenlist.c')),
        '-o', str(binary),
    ], check=True)
    subprocess.run([str(binary)], check=True)  # nosec B603 - the fixture built above


if __name__ == '__main__':
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--source-root', type=Path, default=Path(__file__).resolve().parents[5])
    parser.add_argument('--build-dir', type=Path)
    parser.add_argument('--cc', default=os.environ.get('CC', 'cc'))
    parser.add_argument('--prepare-only', action='store_true')
    parser.add_argument('--sanitize', action='store_true')
    args = parser.parse_args()
    if args.build_dir:
        run(args, args.build_dir.resolve())
    else:
        with tempfile.TemporaryDirectory(prefix='m68kemu-pubscreenlist-') as directory:
            run(args, Path(directory))
