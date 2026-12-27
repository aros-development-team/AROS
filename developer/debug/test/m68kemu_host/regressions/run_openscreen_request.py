#!/usr/bin/env python3
"""Compile the OpenScreen thunks with a fixture that records the native request."""
# Copyright (C) 2026, The AROS Development Team. All rights reserved.

import argparse
from pathlib import Path
import re
import shlex
import subprocess  # nosec B404 - the developer selects the host compiler
import tempfile

from run_bitmap_result import extract_function


def fixture_source(source):
    rom = source / 'rom/m68kemu'
    intern, tags, thunks = rom / 'm68kemu_intern.h', rom / 'm68kemu_tags.c', rom / 'm68kemu_thunks.c'
    text = thunks.read_text()
    request = re.search(r'(?m)^struct screen_req\s*\{[^}]*\};', text)
    if not request:
        raise ValueError(f'{thunks}: struct screen_req not found')
    parts = [extract_function(intern, name) for name in (
        'm68k_in_mem', 'm68k_read16', 'm68k_read32', 'm68k_to_host', 'host_to_m68k')]
    parts.extend(extract_function(tags, name) for name in ('item_ok', 'next_item', 'm68k_next_tag'))
    parts.append(request[0])
    parts.append('static ULONG open_screen(struct M68KEmuContext *ctx, const struct screen_req *r, '
                 'struct TagItem *more);')
    parts.append(extract_function(thunks, 'textattr_in'))
    # helpers that choose the mode, where the tree has them
    for name in ('screen_mode_size', 'screen_mode_pick'):
        if re.search(r'(?m)^static [^\n;]*\b' + name + r'\s*\(', text):
            parts.append(extract_function(thunks, name))
    parts.extend(extract_function(thunks, name) for name in (
        'newscreen_in', 'open_screen', 'thunk_intuition_OpenScreen',
        'thunk_intuition_OpenScreenTagList'))
    return '\n'.join(parts) + '\n'


def run(args, output):
    source = args.source_root.resolve()
    (output / 'openscreen_thunks.inc').write_text(fixture_source(source))
    # the plain numeric offsets; the header itself pulls in AROS headers
    offsets = (source / 'rom/m68kemu/m68kemu_offsets.h').read_text()
    (output / 'm68k_offsets.inc').write_text('\n'.join(
        re.findall(r'(?m)^#define[ \t]+M68K_\w+[ \t]+\d+\b', offsets)) + '\n')
    binary = output / 'test_openscreen_request'
    flags = ['-fsanitize=address,undefined', '-fno-sanitize-recover=all',
             '-fno-omit-frame-pointer'] if args.sanitize else []
    # uninitialised locals get a nonzero pattern, so that a request field
    # left unset changes what the fixture sees instead of reading as zero
    flags.append('-ftrivial-auto-var-init=pattern')
    subprocess.run(shlex.split(args.cc) + flags + [  # nosec B603
        '-std=gnu99', '-Wall', '-Wextra', '-Werror', '-Wno-unused-function',
        '-Wno-unused-parameter', '-g', '-O1', '-I' + str(output),
        str(Path(__file__).with_name('test_openscreen_request.c')), '-o', str(binary),
    ], check=True)
    return subprocess.run([str(binary)]).returncode  # nosec B603 - runs the fixture just built


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--source-root', type=Path, default=Path(__file__).resolve().parents[5])
    parser.add_argument('--cc', default='cc')
    parser.add_argument('--sanitize', action='store_true')
    args = parser.parse_args()
    with tempfile.TemporaryDirectory(prefix='m68kemu-openscreen-request-') as directory:
        return run(args, Path(directory))


if __name__ == '__main__':
    raise SystemExit(main())
