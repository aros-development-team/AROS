#!/usr/bin/env python3
# Copyright (C) 2026, The AROS Development Team. All rights reserved.
# Author: Michele Dipace (@kaffeine1)
"""Build the GfxBase chip revision fixture against a source tree."""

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
    memory, shadow, manual, generated, layouts, intern, offsets, thunks, shadow_h = (
        read(bridge + f'm68kemu_{name}')
        for name in ('memory.c', 'shadow.c', 'thunks.c', 'thunks_gen.c', 'shadow_layouts.h',
                     'intern.h', 'offsets.h', 'thunks.h', 'shadow.h'))
    constants = re.findall(
        r'^#define (?:M68KEMU_(?:MAX_LIBS|LIBBASE_REGION|LIBBASE_SIZE)|M68K_SIZEOF_(?:LIBRARY|EXECBASE)|'
        r'M68K_(?:GB_CHIPREVBITS0|JT_SLOT_SIZE|OP_ALINE|OP_NOP|LIB_VERSION|LIB_REVISION)|'
        r'GFXF_\w+|SETCHIPREV_\w+|NT_LIBRARY|THUNK_D)(?=[ (\t])[^\n]*',
        '\n'.join((intern, offsets, thunks, read('compiler/include/graphics/gfxbase.h'),
                   read('compiler/include/exec/nodes.h'))), re.M)
    declarations = shadow_h.split('/* Field types */', 1)[1].split('struct M68KEmuContext;', 1)[0]
    declarations += re.search(r'(?ms)^struct M68KFakeLibBase\n\{.*?^\};', intern)[0]
    fields = layouts.split('shadow_fields_GfxBase[] = {', 1)[1].split('};', 1)[0]
    rows = re.findall(r'^ +SHADOW_FIELD\([^\n]*, (?:ChipRevBits0|MemType)\),$', fields, re.M)
    assert len(rows) == 2
    descriptor = re.search(r'(?m)^ +\{ "GfxBase",.*\},$', layouts)[0].strip().rstrip(',')
    definitions = [re.search(r'(?ms)^#define SHADOW_FIELD_TYPE\b.*?(?=\n\n)', layouts)[0],
                   'static const struct M68KFieldMap shadow_fields_GfxBase[] = {',
                   *rows, '    { 0, 0, SF_END, 0, 0, NULL }', '};',
                   f'static const struct M68KStructLayout gfx_layout = {descriptor};']
    definitions += [extract_function(src, name) for src, name in (
        (shadow, 'sync_fields'), (shadow, 'shadow_sync'),
        (memory, 'setup_base'),
        (memory, 'M68KEmu_SetupLibBase'), (memory, 'M68KEmu_FindLibBase'))]
    for source, suffix in ((manual, 'manual'), (generated, 'gen')):
        table = source.split(f'm68kemu_thunks_graphics_{suffix}[] = {{', 1)[1].split('};', 1)[0]
        entry = re.search(r'\{\s*888,\s*(\w+)\s*\}', table)
        if entry:
            definitions += [extract_function(source, entry[1]), f'#define CALL_SETCHIPREV {entry[1]}']
            break
    else:
        raise ValueError('graphics LVO -888 missing')
    return '\n'.join([*constants, declarations]), '\n'.join(definitions)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--source-root', type=Path, default=Path(__file__).resolve().parents[5])
    parser.add_argument('--cc', default=os.environ.get('CC', 'cc'))
    parser.add_argument('--sanitize', action='store_true')
    args = parser.parse_args()

    def read(path):
        return (args.source_root / path).read_text(encoding='latin-1')

    declarations, definitions = prepare(read)
    with tempfile.TemporaryDirectory(prefix='m68kemu-gfxbase-chiprev-') as name:
        (Path(name) / 'declarations.inc').write_text(declarations + '\n')
        (Path(name) / 'definitions.inc').write_text(definitions + '\n')
        exe = Path(name) / 'test_gfxbase_chiprev'
        cmd = shlex.split(args.cc) + ['-std=c99', '-Wall', '-Wextra', '-Werror',
            '-Wno-unused-parameter', '-I' + name,
            str(Path(__file__).with_name('test_gfxbase_chiprev.c')), '-o', str(exe)]
        if args.sanitize:
            cmd += ['-fsanitize=address,undefined', '-fno-sanitize-recover=all']
        subprocess.run(cmd, check=True)  # nosec B603 - developer-selected compiler
        return subprocess.run([exe]).returncode  # nosec B603 - the fixture just built


if __name__ == '__main__':
    raise SystemExit(main())
