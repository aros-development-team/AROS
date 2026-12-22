#!/usr/bin/env python3
"""Exercise the classic requester slots selected from the production thunk tables."""
# Copyright (C) 2026, The AROS Development Team. All rights reserved.
# Author: Michele Dipace (@kaffeine1)

import argparse
import os
from pathlib import Path
import re
import shlex
import subprocess  # nosec B404 - the developer selects the compiler
import sys
import tempfile

sys.dont_write_bytecode = True
from run_openlibrary_versions import extract_function


SLOTS = {48, 120, 240, 258}
# RefreshGList, RefreshGadgets, ModifyProp, NewModifyProp, OnGadget,
# OffGadget and ActivateGadget, which take a requester in A2
GADGET_SLOTS = {432, 222, 156, 468, 186, 174, 462}


def definitions(source, pattern):
    source = re.sub(r'/\*[\s\S]*?\*/', '', source)
    return '\n'.join(re.findall(pattern, source, re.M)) + '\n'


def struct_definition(source, name):
    match = re.search(r'^struct ' + name + r'\s*\{[^}]*\};', source, re.M)
    if not match:
        raise ValueError(f'struct {name} not found')
    return match[0] + '\n'


def static_function(source, name, filename='m68kemu_thunks.c'):
    # Skip earlier call sites and forward declarations.
    signature = re.search(r'^static [^\n;{}]*\b' + name + r'\s*\([^;{}]*\)\s*\{', source, re.M)
    if not signature:
        raise ValueError(f'function {name} not found in {filename}')
    start = signature.start()
    return extract_function('\n' * source[:start].count('\n') + source[start:], name, filename)


def table_entries(source, name, slots=SLOTS):
    table = re.search(r'^const struct M68KThunkEntry ' + name +
                      r'\[\] = \{(.*?)^\};', source, re.M | re.S)
    if not table:
        raise ValueError(f'table {name} not found')
    return [(int(slot), thunk) for slot, thunk in
            re.findall(r'\{\s*(\d+),\s*(\w+)\s*\}', table[1]) if int(slot) in slots]


def write_table(name, entries):
    rows = ''.join(f'    {{ {slot}, {thunk} }},\n' for slot, thunk in entries)
    return f'static const struct M68KThunkEntry {name}[] = {{\n{rows}    {{ 0, NULL }}\n}};\n'


def prepare(root, output):
    directory = root / 'rom/m68kemu'
    source = (directory / 'm68kemu_thunks.c').read_text()
    generated = (directory / 'm68kemu_thunks_gen.c').read_text()
    intern = (directory / 'm68kemu_intern.h').read_text()
    offsets = (directory / 'm68kemu_offsets.h').read_text()
    intuition = (root / 'compiler/include/intuition/intuition.h').read_text(encoding='latin-1')
    graphics_text = (root / 'compiler/include/graphics/text.h').read_text(encoding='latin-1')
    thunk_header = (directory / 'm68kemu_thunks.h').read_text()

    layout = definitions(intern, r'^\s*#define M68KEMU_(?:VECTORS_SIZE|ROM_\w+|HANDLE_BASE|MAX_GADGETS)\b[^\n]*')
    layout += definitions(offsets, r'^#define M68K_(?:IT_\w+|TA_\w+|SI_\w+|SIZEOF_(?:INTUITEXT|TEXTATTR)|IMSG_IDCMPWINDOW|WIN_MOUSE[XY])\b[^\n]*')
    layout += definitions(intuition, r'^#define (?:GFLG_GADG\w+|GFLG_SELECTED|GFLG_DISABLED|GFLG_STRINGEXTEND|GTYP_\w+|GACT_STRINGEXTEND|GACT_ENDGADGET|GACT_RELVERIFY|AUTOKNOB|POINTREL|SIMPLEREQ|PREDRAWN|USEREQIMAGE|REQACTIVE|IDCMP_(?:MOUSEMOVE|GADGETUP|MENUPICK|MENUVERIFY|INTUITICKS))\b[^\n]*')
    layout += struct_definition(graphics_text, 'TextAttr')
    for name in ('Gadget', 'IntuiText', 'Border', 'Image', 'PropInfo', 'StringInfo', 'Requester',
                 'IntuiMessage'):
        layout += struct_definition(intuition, name)
    (output / 'request_classic_layout.inc').write_text(layout)

    manual = table_entries(source, 'm68kemu_thunks_intuition_manual')
    gadget_calls = table_entries(source, 'm68kemu_thunks_intuition_manual', GADGET_SLOTS)
    if {slot for slot, _ in gadget_calls} != GADGET_SLOTS:
        raise ValueError('manual gadget slots are missing')
    fallback = table_entries(generated, 'm68kemu_thunks_intuition_gen')
    if {slot for slot, _ in fallback} != SLOTS:
        raise ValueError('generated requester slots are missing')
    functions = [static_function(intern, name, 'm68kemu_intern.h') for name in (
        'm68k_to_host', 'm68k_to_host_or_shadow', 'm68k_in_mem', 'm68k_read16', 'm68k_read32',
        'm68k_write_allowed', 'm68k_write16', 'm68k_write32')]
    if manual:
        functions.append(definitions(source, r'^#define M68K_GAD_\w+\b[^\n]*'))
        functions.extend(static_function(source, name) for name in (
            'translate_intuitext', 'free_intuitext_chain', 'image_from_m68k', 'image_free',
            'border_from_m68k', 'border_free', 'gadget_native', 'gadget_m68k', 'gadget_render_from_m68k',
            'gadget_free_one', 'gadget_unmap', 'gadget_index', 'gadget_first',
            'gadget_units', 'gadgets_from_m68k'))
        start = source.index('/* Classic m68k Requester:')
        end = source.index('/* Copy the state intuition changes', start)
        functions.append(source[start:end])
        functions.append(static_function(source, 'gadgets_sync_back'))
        # the message copy, for the order of ending and copying back
        functions.extend(static_function(source, name) for name in (
            'gadget_strinfo_sync', 'imsg_to_m68k', 'idcmp_collected'))
        functions.append(definitions(source, r'^#define GAD_SHADOW_BOBJ\b[^\n]*'))
        functions.append(static_function(source, 'gadget_boopsi_native'))
        functions.extend(static_function(source, name) for _, name in gadget_calls)
        manual += gadget_calls
    functions.extend(static_function(generated, name, 'm68kemu_thunks_gen.c')
                     for _, name in fallback)
    functions.append(struct_definition(thunk_header, 'M68KThunkEntry'))
    functions.append(write_table('fx_manual', manual))
    functions.append(write_table('fx_generated', fallback))
    (output / 'request_classic_thunks.inc').write_text(''.join(functions))


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--source-root', type=Path, default=Path(__file__).resolve().parents[5])
    parser.add_argument('--cc', default=os.environ.get('CC', 'cc'))
    parser.add_argument('--sanitize', action='store_true')
    args = parser.parse_args()
    fixture = Path(__file__).with_name('test_request_classic.c')

    with tempfile.TemporaryDirectory(prefix='m68kemu-request-classic-') as path:
        output = Path(path)
        prepare(args.source_root, output)
        # once as built for every target, once as an SMP build
        for name, defines in (('test_request_classic', []),
                              ('test_request_classic_smp', ['-D__AROSEXEC_SMP__'])):
            binary = output / name
            command = shlex.split(args.cc) + [
                '-std=c99', '-Wall', '-Wextra', '-Werror', '-Wno-unused-function', '-g', '-O1',
                *defines, '-I' + path, str(fixture), '-o', str(binary)]
            if args.sanitize:
                command += ['-fsanitize=address,undefined', '-fno-sanitize-recover=all']
            subprocess.run(command, check=True)  # nosec B603 - developer-selected compiler argv
            subprocess.run([str(binary)], check=True)  # nosec B603 - binary built above


if __name__ == '__main__':
    main()
