#!/usr/bin/env python3
"""Exercise the GadTools slider display function on the input callback CPU."""
# Copyright (C) 2026, The AROS Development Team. All rights reserved.

import argparse
import os
from pathlib import Path
import re
import shlex
import subprocess  # nosec B404 - developer-selected compiler
import tempfile

from run_bitmap_result import extract_function
from run_gtlv_labels import DEFINES, read_defines, vector


def prepare(root, output):
    emu = root / 'rom/m68kemu'
    thunks = emu / 'm68kemu_thunks.c'
    source = thunks.read_text()
    headers = {path: names for path, names in DEFINES.items()
               if path.startswith('compiler/') and not path.endswith('exec/memory.h')}
    gt = 'compiler/include/libraries/gadtools.h'
    headers[gt] = tuple(dict.fromkeys((*headers[gt], 'SLIDER_KIND', 'GTSL_DispFunc',
                                       'GTSL_MaxLevelLen')))
    definitions = read_defines(root, headers)
    definitions.extend(re.findall(r'^#define (?:M68K_GAD_\w+|GT_MIRROR_FLAGS|M68K_SIZEOF_GADGET)\b.*',
                                  source, re.M))
    (output / 'slider_tags.inc').write_text('\n'.join(definitions) + '\n')

    body = [extract_function(emu / 'm68kemu_shadow.c', 'm68k_to_native_taglist_typed')]
    body.extend(extract_function(thunks, name) for name in (
        'shadow_lookup', 'gadget_native', 'gt_gadget_native', 'gadget_m68k', 'gt_strinfo_stride',
        'gadget_index', 'gadget_first', 'gt_mirror', 'gt_numeric_tag'))
    # Take the entire tag conversion section, including its private callback state.
    start = source.index('static IPTR gt_show_selected(')
    body.append(source[start:source.index('/* GENERIC_KIND gadgets', start)])
    for offset, alias in ((30, 'call_create'), (36, 'call_free'), (42, 'call_set'),
                          (114, 'call_context')):
        name = vector(thunks, 'm68kemu_thunks_gadtools_manual', offset)
        body.append(extract_function(thunks, name) + f'#define {alias} {name}\n')
    body.append(extract_function(emu / 'm68kemu_devices.c', 'm68k_input_cleanup'))
    (output / 'slider_thunks.inc').write_text(''.join(body))


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--sanitize', action='store_true')
    args = parser.parse_args()
    here = Path(__file__).resolve().parent
    root = here.parents[4]
    emu = root / 'rom/m68kemu'
    moira = emu / 'Moira'
    with tempfile.TemporaryDirectory(prefix='m68kemu-gtsl-') as path:
        output = Path(path)
        prepare(root, output)
        binary = output / 'test_gtsl_dispfunc'
        cmd = shlex.split(os.environ.get('CXX', 'c++')) + ['-std=c++20', '-g', '-O0']
        if args.sanitize:
            cmd += ['-fsanitize=address,undefined', '-fno-sanitize-recover=all']
        cmd += ['-Wall', '-Wextra', '-Wno-unused-parameter', '-I' + path,
                '-I' + str(here.parent / 'stubs'), '-I' + str(emu),
                '-idirafter', str(root / 'compiler/include'), '-isystem', str(moira),
                str(here / 'test_gtsl_dispfunc.cpp'), str(moira / 'Moira/Moira.cpp'),
                str(moira / 'Moira/MoiraDebugger.cpp'), '-o', str(binary)]
        subprocess.run(cmd, check=True)  # nosec B603 - developer-selected compiler argv
        subprocess.run([str(binary)], check=True)  # nosec B603 - binary built above


if __name__ == '__main__':
    main()
