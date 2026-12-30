#!/usr/bin/env python3
"""Check GadTools child lists at the Intuition boundary."""
# Copyright (C) 2026, The AROS Development Team. All rights reserved.

import argparse
import os
from pathlib import Path
import re
import shlex
import subprocess  # nosec B404 - developer-selected compiler
import tempfile

from run_bitmap_result import extract_function
from run_request_classic import struct_definition


def prepare(root, output):
    emu = root / 'rom/m68kemu'
    intern = emu / 'm68kemu_intern.h'
    thunks = emu / 'm68kemu_thunks.c'
    source = thunks.read_text()
    include = root / 'compiler/include'
    intuition = (include / 'intuition/intuition.h').read_text(encoding='latin-1')
    layout = []
    for path, names in (
        (intern, 'M68KEMU_MAX_GADGETS'),
        (thunks, r'M68K_GAD_\w+|M68K_SIZEOF_GADGET|GT_MIRROR_FLAGS'),
        (emu / 'm68kemu_offsets.h', r'M68K_SI_\w+|M68K_SIZEOF_STRINGINFO|M68K_WIN_FIRSTGADGET'),
        (include / 'intuition/intuition.h', r'GTYP_\w+|GFLG_\w+|GACT_STRINGEXTEND|AUTOKNOB'),
        (include / 'libraries/gadtools.h', r'\w+_KIND'),
        (include / 'exec/memory.h', 'MEMB_CLEAR|MEMF_CLEAR'),
    ):
        layout.extend(re.findall(r'^[ \t]*#define[ \t]+(?:' + names + r')\b.*',
                                 path.read_text(encoding='latin-1'), re.M))
    layout.extend(struct_definition(intuition, name) for name in
                  ('IntuiText', 'Gadget', 'Image', 'PropInfo', 'StringInfo'))
    field = re.search(r'^\s*(struct \{[^\n]*\} gadmap\[M68KEMU_MAX_GADGETS\];)',
                      intern.read_text(), re.M)
    layout.append('#define GADMAP_DECL ' + field[1])
    (output / 'children_layout.inc').write_text('\n'.join(layout) + '\n')

    # Take the whole conversion and list-call sections, including private helpers.
    body = [extract_function(intern, name) for name in (
        'm68k_in_mem', 'm68k_read16', 'm68k_read32', 'm68k_write_allowed',
        'm68k_write16', 'm68k_write32')]
    for start, end in (('static struct Gadget *gadget_native(', '/* Classic m68k Requester:'),
                       ('static void window_gadgets_sync(', '/* -156: ModifyProp')):
        begin = source.index(start)
        body.append(source[begin:source.index(end, begin)])
    body.extend(extract_function(thunks, name) for name in (
        'thunk_intuition_NewModifyProp_t', 'gt_generic_in', 'gt_generic_free',
        'gt_strinfo_stride', 'gt_mirror', 'thunk_gadtools_FreeGadgets_g'))
    (output / 'children_thunks.inc').write_text('\n'.join(body))


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--sanitize', action='store_true')
    args = parser.parse_args()
    here = Path(__file__).resolve().parent
    with tempfile.TemporaryDirectory(prefix='m68kemu-children-') as path:
        output = Path(path)
        prepare(here.parents[4], output)
        binary = output / 'test_gadtools_children'
        command = shlex.split(os.environ.get('CC', 'cc')) + [
            '-std=c99', '-Wall', '-Wextra', '-Werror', '-Wno-unused-parameter', '-g', '-O1',
            '-I' + path, str(here / 'test_gadtools_children.c'), '-o', str(binary)]
        if args.sanitize:
            command += ['-fsanitize=address,undefined', '-fno-sanitize-recover=all']
        subprocess.run(command, check=True)  # nosec B603 - developer-selected compiler argv
        subprocess.run([str(binary)], check=True)  # nosec B603 - binary built above


if __name__ == '__main__':
    main()
