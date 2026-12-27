#!/usr/bin/env python3
"""Compile and run the ActivateGadget vector against a recording native call."""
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

def vector(path, kind):
    source = path.read_text()
    table = source.split(f'm68kemu_thunks_intuition_{kind}[] = {{', 1)[1].split('};', 1)[0]
    return re.search(r'\{\s*462\s*,\s*(\w+)\s*\}', table)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--source-root', type=Path, default=Path(__file__).resolve().parents[5])
    parser.add_argument('--cc', default=os.environ.get('CC', 'cc'))
    parser.add_argument('--sanitize', action='store_true')
    args = parser.parse_args()
    rom = args.source_root / 'rom/m68kemu'
    manual = rom / 'm68kemu_thunks.c'
    generated = rom / 'm68kemu_thunks_gen.c'
    dispatch = (rom / 'm68kemu_moira.cpp').read_text()
    first = dispatch.index('for (ULONG j = 0; j < lib->num_thunks; j++)')
    second = dispatch.index('for (ULONG j = 0; j < lib->num_gen_thunks; j++)')
    assert first < second and 'return;' in dispatch[first:second]
    header = rom / 'm68kemu_intern.h'
    manual_source = manual.read_text()
    # The program's gadget offsets and the type of a BOOPSI object's shadow,
    # taken from the sources so the fixture cannot drift from them.
    defines = re.findall(r'(?m)^#define (?:M68K_GAD_\w+|GAD_SHADOW_BOBJ)\s+\d+', manual_source)
    defines += re.findall(r'(?m)^#define SHADOW_BOBJ\s+\d+', (rom / 'm68kemu_boopsi.c').read_text())
    parts = [''.join(line + '\n' for line in defines)]
    parts += [extract_function(header, name) for name in
              ('m68k_to_host_or_shadow', 'm68k_read16', 'm68k_read32',
               'm68k_write_allowed', 'm68k_write16')]
    # gadgets_sync_back() ends by dropping the twins of ended requesters,
    # which are not under test here.
    parts.append('static void requesters_drop_ended(struct M68KEmuContext *ctx) { (void)ctx; }\n')
    if re.search(r'(?m)^static BOOL requester_gadget_ended\s*\(', manual_source):
        parts.append('static BOOL requester_gadget_ended(struct M68KEmuContext *ctx, struct Gadget *g)'
                     ' { (void)ctx; (void)g; return FALSE; }\n')
    parts += [extract_function(manual, 'shadow_lookup'),
              extract_function(manual, 'gadgets_sync_back')]
    for path, kind in ((manual, 'manual'), (generated, 'gen')):
        row = vector(path, kind)
        if row:
            if kind == 'manual':
                parts.append(extract_function(manual, 'gadget_native'))
                if re.search(r'(?m)^static [^;{]*\bgadget_boopsi_native\s*\(', manual_source):
                    parts.append(extract_function(manual, 'gadget_boopsi_native'))
                # A2 goes through the twin of a classic requester
                if re.search(r'(?m)^static [^;{]*\brequester_of_call\s*\(', manual_source):
                    parts += re.findall(r'(?m)^#define SHADOW_CLASSIC_REQUESTER\s+\d+\n', manual_source)
                    parts += re.findall(r'(?m)^struct M68KClassicRequester\s*\{[^}]*\};\n', manual_source)
                    parts += [extract_function(manual, name) for name in
                              ('requester_twin', 'requester_of_call')]
            parts.append(extract_function(path, row[1]))
        elif kind == 'gen':
            raise ValueError('missing generated ActivateGadget vector')
        entry = row[0] + ',' if row else ''
        parts.append(f'static const struct M68KThunkEntry fixture_{kind}[] = '
                     f'{{ {entry} {{ 0, NULL }} }};\n')

    with tempfile.TemporaryDirectory(prefix='m68kemu-activate-gadget-') as tmp:
        output = Path(tmp)
        (output / 'activate_gadget.inc').write_text(''.join(parts))
        binary = output / 'test_activate_gadget'
        flags = ['-fsanitize=address,undefined', '-fno-sanitize-recover=all'] if args.sanitize else []
        subprocess.run(shlex.split(args.cc) + flags + [  # nosec B603 - developer-selected compiler argv
            '-std=c11', '-Wall', '-Wextra', '-Werror', '-O1', '-g', '-I' + tmp,
            str(Path(__file__).with_name('test_activate_gadget.c')), '-o', str(binary),
        ], check=True)
        return subprocess.run([str(binary)]).returncode  # nosec B603 - fixture built above

if __name__ == '__main__':
    raise SystemExit(main())
