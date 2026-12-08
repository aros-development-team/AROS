#!/usr/bin/env python3
"""Check GadTools INTEGER_KIND and STRING_KIND StringInfo mirroring, sync, and cleanup."""
# Copyright (C) 2026, The AROS Development Team. All rights reserved.
import argparse
import os
from pathlib import Path
import re
import shlex
import subprocess  # nosec B404 - developer-selected compiler
import sys
import tempfile

from run_gtlv_labels import DEFINES, read_defines


def masked(source):
    return re.sub(
        r'//[^\n]*|/\*[\s\S]*?\*/|"(?:\\.|[^"\\])*"|\'(?:\\.|[^\'\\])*\'',
        lambda m: ''.join('\n' if c == '\n' else ' ' for c in m[0]),
        source)


def extract_function(path, name):
    source = path.read_text(encoding='latin1')
    text = masked(source)
    match = re.search(r'(?m)^\w[^\n;{}]*\b' + re.escape(name) + r'\s*\([^;{}]*\)[^;{}]*\{', text)
    if not match:
        return None
    end = text.index('{', match.start()) + 1
    depth = 1
    while depth:
        depth += (text[end] == '{') - (text[end] == '}')
        end += 1
    line = source[:match.start()].count('\n') + 1
    return '#line %d "%s"\n%s\n' % (line, path.name, source[match.start():end])


def prepare(root, output):
    bridge = root / 'rom/m68kemu'
    thunks = bridge / 'm68kemu_thunks.c'
    intern = bridge / 'm68kemu_intern.h'
    offsets = bridge / 'm68kemu_offsets.h'

    thunks_t = thunks.read_text(encoding='latin1')
    intern_t = intern.read_text(encoding='latin1')
    offsets_t = offsets.read_text(encoding='latin1')

    headers = {path: names for path, names in DEFINES.items() if not path.endswith('m68kemu_thunks.c')}
    headers['compiler/include/intuition/gadgetclass.h'] = ('STRINGA_Dummy', 'STRINGA_Buffer',
                                                           'STRINGA_UndoBuffer')
    headers['compiler/include/intuition/intuition.h'] += ('IDCMP_GADGETUP', 'IDCMP_MENUPICK',
                                                         'IDCMP_MENUVERIFY', 'GFLG_GADGIMAGE')
    constants = read_defines(root, headers)
    constants += re.findall(
        r'^[ \t]*#define (?:M68KEMU_MAX_GADGETS|M68K_SIZEOF_(?:GADGET|STRINGINFO)|'
        r'M68K_GAD_[A-Z]+|M68K_SI_[A-Z]+|M68K_IMSG_IDCMPWINDOW|M68K_WIN_MOUSE[XY]|'
        r'GT_MIRROR_FLAGS)(?=[ (\t])[^\n]*',
        '\n'.join((intern_t, offsets_t, thunks_t)), re.M)
    if not any('M68K_SIZEOF_STRINGINFO' in c for c in constants):
        constants.append('#define M68K_SIZEOF_STRINGINFO 36')

    gadmap_m = re.search(r'(?m)^[ \t]*(struct \{[^\n]*\} gadmap\[M68KEMU_MAX_GADGETS\];)', intern_t)
    if not gadmap_m:
        raise ValueError('%s: gadmap field not found' % intern)
    constants.append('#define GADMAP_DECL ' + gadmap_m.group(1))
    (output / 'declarations.inc').write_text('\n'.join(constants) + '\n')

    defs = [extract_function(bridge / 'm68kemu_shadow.c', name) for name in (
        'm68k_to_native_taglist_typed', 'm68k_to_native_taglist',
    )]
    for name in (
        'gadget_native',
        'gt_gadget_native',
        'gadget_m68k',
        'gt_strinfo_stride',
        'gt_strinfo_sync_one',
        'gt_strinfo_sync_gadget',
        'gt_strinfo_buf',
        'gadget_strinfo_sync',
        'imsg_to_m68k',
        'gt_mirror',
        'gt_numeric_tag',
        'gt_tags_in',
        'gt_generic_free',
        'thunk_gadtools_CreateGadgetA_g',
        'thunk_gadtools_FreeGadgets_g',
        'thunk_gadtools_GT_SetGadgetAttrsA_g',
        'thunk_gadtools_GT_GetGadgetAttrsA_g',
    ):
        fn = extract_function(thunks, name)
        if fn is not None:
            defs.append(fn)
        elif name not in ('gt_strinfo_stride', 'gt_strinfo_sync_one', 'gt_strinfo_sync_gadget', 'gt_strinfo_buf'):
            raise ValueError('%s: %s not found' % (thunks, name))
    (output / 'definitions.inc').write_text('\n'.join(defs) + '\n')


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--source-root', type=Path, default=Path(__file__).resolve().parents[5])
    parser.add_argument('--build-dir', type=Path)
    parser.add_argument('--cc', default=os.environ.get('CC', 'cc'))
    parser.add_argument('--sanitize', action='store_true')
    parser.add_argument('--prepare-only', action='store_true')
    args = parser.parse_args()
    if args.prepare_only and not args.build_dir:
        parser.error('--prepare-only requires --build-dir')

    def run_in(output):
        output.mkdir(parents=True, exist_ok=True)
        prepare(args.source_root, output)
        if args.prepare_only:
            return 0
        exe = output / 'test_gadtools_stringinfo'
        cmd = shlex.split(args.cc) + [
            '-std=c99', '-Wall', '-Wextra', '-Werror',
            '-Wno-unused-parameter', '-Wno-unused-function',
            '-O1', '-g', '-I' + str(output),
            str(Path(__file__).with_name('test_gadtools_stringinfo.c')),
            '-o', str(exe),
        ]
        if args.sanitize:
            cmd += ['-fsanitize=address,undefined', '-fno-sanitize-recover=all']
        subprocess.run(cmd, check=True)  # nosec B603 - developer-selected compiler
        env = os.environ.copy()
        env.setdefault('ASAN_OPTIONS', 'detect_leaks=0')
        return subprocess.run([str(exe)], env=env).returncode  # nosec B603

    if args.build_dir:
        return run_in(args.build_dir.resolve())
    with tempfile.TemporaryDirectory(prefix='m68kemu-gadtools-stringinfo-') as path:
        return run_in(Path(path))


if __name__ == '__main__':
    sys.exit(main())
