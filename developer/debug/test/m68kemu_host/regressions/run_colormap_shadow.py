#!/usr/bin/env python3
# Copyright (C) 2026, The AROS Development Team. All rights reserved.
# Author: Michele Dipace (@kaffeine1)
"""Build the GetColorMap() shadow fixture against a source tree."""

import argparse
import os
from pathlib import Path
import re
import shlex
import subprocess  # nosec B404 - this developer test runs a selected compiler
import tempfile


def extract_function(source, name):
    return re.search(rf'(?ms)^[^\n;{{}}]+\b{name}\([^;{{}}]*\)\n\{{.*?^\}}', source)[0]


def prepare(read):
    bridge = 'rom/m68kemu/'
    shadow, generated, layouts, shadow_h, thunks_h, intern_h, offsets_h = (
        read(bridge + f'm68kemu_{name}')
        for name in ('shadow.c', 'thunks_gen.c', 'shadow_layouts.h', 'shadow.h', 'thunks.h',
                     'intern.h', 'offsets.h'))
    view = read('compiler/include/graphics/view.h')
    declarations = [re.search(r'(?ms)^struct ColorMap\n\{.*?^\};', view)[0],
                    re.search(r'(?m)^#define THUNK_D\b.*$', thunks_h)[0],
                    re.search(r'(?m)^[ \t]*#define M68KEMU_FAULT_STUB\b.*$', intern_h)[0].strip(),
                    shadow_h.split('/* Field types */', 1)[1].split('struct M68KEmuContext;', 1)[0]]
    for macro in ('M68K_TC_TRAPCODE', 'M68K_TC_TRAPALLOC', 'M68K_DEFAULT_TRAPALLOC'):
        declarations.append(re.search(rf'(?m)^#define {macro}\b.*$', offsets_h)[0])
    table = re.search(r'(?ms)^static const struct M68KFieldMap shadow_fields_ColorMap\[\] = \{.*?^\};',
                      layouts)[0]
    descriptor = re.search(r'(?m)^ +\{ "ColorMap",.*\},$', layouts)[0].strip().rstrip(',')
    definitions = [re.search(r'(?ms)^#define SHADOW_FIELD_TYPE\b.*?(?=\n\n)', layouts)[0], table,
                   f'static const struct M68KStructLayout colormap_layout = {descriptor};']
    definitions += [extract_function(shadow, name) for name in (
        'sync_fields', 'shadow_create', 'shadow_create_by_name')]
    entries = generated.split('m68kemu_thunks_graphics_gen[] = {', 1)[1].split('};', 1)[0]
    entry = re.search(r'\{\s*570,\s*(\w+)\s*\}', entries)
    if not entry:
        raise ValueError('graphics LVO -570 missing from the generated table')
    definitions += [extract_function(generated, entry[1]), f'#define CALL_GETCOLORMAP {entry[1]}']
    return '\n'.join(declarations), '\n'.join(definitions)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--source-root', type=Path, default=Path(__file__).resolve().parents[5])
    parser.add_argument('--cc', default=os.environ.get('CC', 'cc'))
    parser.add_argument('--sanitize', action='store_true')
    args = parser.parse_args()

    def read(path):
        return (args.source_root / path).read_text(encoding='latin-1')

    declarations, definitions = prepare(read)
    with tempfile.TemporaryDirectory(prefix='m68kemu-colormap-shadow-') as name:
        (Path(name) / 'declarations.inc').write_text(declarations + '\n')
        (Path(name) / 'definitions.inc').write_text(definitions + '\n')
        exe = Path(name) / 'test_colormap_shadow'
        cmd = shlex.split(args.cc) + ['-std=c99', '-Wall', '-Wextra', '-Werror',
            '-Wno-unused-parameter', '-I' + name,
            str(Path(__file__).with_name('test_colormap_shadow.c')), '-o', str(exe)]
        if args.sanitize:
            cmd += ['-fsanitize=address,undefined', '-fno-sanitize-recover=all']
        subprocess.run(cmd, check=True)  # nosec B603 - developer-selected compiler
        return subprocess.run([exe]).returncode  # nosec B603 - the fixture just built


if __name__ == '__main__':
    raise SystemExit(main())
