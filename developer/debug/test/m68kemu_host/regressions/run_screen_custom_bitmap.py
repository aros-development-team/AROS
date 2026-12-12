#!/usr/bin/env python3
"""Compile the actual screen opening functions with a recording C fixture."""
# Copyright (C) 2026, The AROS Development Team. All rights reserved.
# Adapted from the focused bitmap-result and process-stream regression runners.
# No native SDK, CPU backend or application binary is needed.
import argparse
import os
from pathlib import Path
import re
import shlex
import subprocess  # nosec B404 - this developer test runs a selected compiler
import tempfile


def extract_function(path, name):
    source = path.read_text()
    masked = re.sub(
        r'//[^\n]*|/\*[\s\S]*?\*/|"(?:\\.|[^"\\])*"|\'(?:\\.|[^\'\\])*\'',
        lambda match: ''.join('\n' if c == '\n' else ' ' for c in match[0]),
        source,
    )
    # A definition starts in the first column. A call inside a statement
    # that a brace follows, such as a condition, does not.
    match = re.search(
        r'(?m)^(?=\S)[^\n;{}]*\b' + re.escape(name) +
        r'\s*\([^;{}]*\)[^;{}]*\{', masked)
    if not match:
        return None
    end = masked.index('{', match.start()) + 1
    depth = 1
    while depth:
        depth += (masked[end] == '{') - (masked[end] == '}')
        end += 1
    line = source[:match.start()].count('\n') + 1
    return f'#line {line} "{path.name}"\n' + source[match.start():end] + '\n'


# In source order. The helpers a tree without screens on the program's own
# BitMap lacks are optional: such a tree still builds and fails the checks.
REQUIRED = ('m68k_window_flags_in', 'newscreen_in', 'thunk_intuition_OpenScreen',
            'thunk_intuition_OpenScreenTagList', 'open_screen',
            'thunk_intuition_CloseScreen', 'm68k_bitmap_in',
            'thunk_gfx_GetBitMapAttr_m', 'm68k_planar_touch')
OPTIONAL = ('screen_bitmap_drop', 'screen_bitmap_in', 'm68k_screen_bitmap_flush')


def prepare(source, output):
    assert not output.exists(), 'Use a fresh build directory'
    output.mkdir(parents=True)
    thunks = source / 'rom/m68kemu/m68kemu_thunks.c'
    offsets = source / 'rom/m68kemu/m68kemu_offsets.h'
    text = thunks.read_text()

    constants = re.findall(
        r'(?m)^#define\s+((?:M68K_NS_|M68K_SCR_|M68K_WIN_FLAGS)\w*|M68K_SIZEOF_SCREEN|M68K_SIZEOF_NEWSCREEN|M68K_SIZEOF_RASTPORT)'
        r'\s+(0x[0-9A-Fa-f]+|\d+)\b', offsets.read_text())
    flags = re.findall(r'(?m)^#define\s+M68K_WIN_PROGRAM_FLAGS\s+[^\n]+', text)
    assert len(flags) == 1, flags
    request = re.search(r'(?m)^struct screen_req\s*\{[^}]*\};', text)
    assert request, 'missing struct screen_req'
    (output / 'constants.inc').write_text(
        ''.join(f'#define {n} {v}\n' for n, v in constants) + flags[0] + '\n')

    found = []
    for name in REQUIRED + OPTIONAL:
        body = extract_function(thunks, name)
        if body is None:
            assert name in OPTIONAL, f'{thunks}: definition of {name} not found'
            continue
        found.append((text.index(body.split('\n', 1)[1]), name, body))
    found.sort()
    prototypes = ['static ULONG open_screen(struct M68KEmuContext *ctx, '
                  'const struct screen_req *r, struct TagItem *more);']
    (output / 'screen.inc').write_text(
        request[0] + '\n' + '\n'.join(prototypes) + '\n' +
        '\n'.join(body for _, _, body in found))


def run(args, output):
    prepare(args.source_root.resolve(), output)
    if args.prepare_only:
        return 0
    command = shlex.split(args.cc) + [
        '-std=c99', '-Wall', '-Wextra', '-Werror', '-Wno-unused-function',
        '-Wno-unused-parameter', '-O1', '-g', '-I' + str(output),
        str(Path(__file__).with_name('test_screen_custom_bitmap.c')),
        '-o', str(output / 'test_screen_custom_bitmap'),
    ]
    if args.sanitize:
        command += ['-fsanitize=address,undefined', '-fno-sanitize-recover=all',
                    '-fno-omit-frame-pointer']
    # Argument vectors avoid a shell; the developer selects the compiler.
    subprocess.run(command, check=True)  # nosec B603
    env = os.environ.copy()
    env.setdefault('ASAN_OPTIONS', 'detect_leaks=0')
    # Preserve the fixture's failure code; compiler failures raise above.
    return subprocess.run([str(output / 'test_screen_custom_bitmap')],
                          env=env).returncode  # nosec B603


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
    with tempfile.TemporaryDirectory(prefix='m68kemu-screen-custom-bitmap-') as name:
        return run(args, Path(name) / 'case')


if __name__ == '__main__':
    raise SystemExit(main())
