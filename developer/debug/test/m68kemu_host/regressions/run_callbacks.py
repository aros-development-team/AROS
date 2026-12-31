#!/usr/bin/env python3
"""Exercise callback arguments at the installed library vectors."""
# Copyright (C) 2026, The AROS Development Team. All rights reserved.

import argparse
import os
from pathlib import Path
import re
import shlex
import subprocess  # nosec B404 - the developer selects the host compiler
import tempfile

from run_bitmap_result import extract_function


VECTORS = {
    'intuition': {'intuition': (606, 858, 912, 924)},
    'layers': {'layers': (36, 42, 186, 192, 198, 204, 216, 222, 234, 240, 270)},
    'dos': {'dos': (606, 1014), 'locale': (162,)},
    'exec': {'exec': (804, 882, 894, 918, 1056)},
    'graphics': {'graphics': (648, 708, 1194, 1200), 'cybergraphics': (156,)},
}


def constants(root, emu):
    inc = root / 'compiler/include'
    headers = (
        (emu / 'm68kemu_thunks.h', r'THUNK_(A|D|PTR|DPTR)'),
        (emu / 'm68kemu_intern.h', r'M68KEMU_(HANDLE|HEAP)_BASE'),
        (inc / 'utility/tagitem.h', r'TAG_(DONE|IGNORE|MORE|SKIP|USER)'),
        (inc / 'exec/memory.h', r'MEM[BF]_CLEAR'),
        (inc / 'intuition/intuition.h', r'WA_\w+|SNA_\w+'),
        (inc / 'intuition/screens.h', r'SA_(Dummy|DisplayID|Overscan|AlphaPreCompositingHook)|DECORATION_SET'),
        (inc / 'intuition/gadgetclass.h', r'(GA|PGA|STRINGA)_(Dummy|BackFill|DisplayHook|EditHook)'),
        (inc / 'reaction/reaction.h', r'REACTION_Dummy'),
        (inc / 'classes/window.h', r'WINDOW_(Dummy|IDCMPHook)'),
        (inc / 'graphics/layers.h', r'LAYERS_(NO)?BACKFILL'),
        (inc / 'graphics/layersext.h', r'LA_(Dummy|ShapeHook|BackfillHook|Hidden)'),
        (inc / 'graphics/modeid.h', r'BIDTAG_(SourceID|MonitorID|DIPFMustHave|DIPFMustNotHave)'),
        (inc / 'libraries/asl.h', r'ASL_TB|ASLSM_(InitialDisplayID|PropertyFlags|PropertyMask)'),
        (inc / 'dos/dostags.h', r'NP_(Dummy|CurrentDir|ConsoleTask|ExitCode|ExitData)|SYS_\w+'),
        (inc / 'exec/tasks.h', r'TASKTAG_(Dummy|PC|FINALPC|PRELAUNCHHOOK)'),
        (inc / 'graphics/videocontrol.h', r'VTAG_\w+'),
    )
    for path, names in headers:
        for line in path.read_text(encoding='latin-1').splitlines():
            if re.match(r'^\s*#define\s+(?:' + names + r')\b', line):
                yield line.split('/*', 1)[0].strip() + '\n'


def installed(emu, library):
    """Read the tables in dispatch order. A missing requested vector is an error."""
    manual = emu / 'm68kemu_thunks.c'
    generated = emu / 'm68kemu_thunks_gen.c'
    registrations = dict(re.findall(
        r'strcmp\(name, "(\w+)\.library"\) == 0\) \{\s+manual = (\w+);'
        r'\s+manual_count = \2_count;', extract_function(manual, 'M68KEmu_OpenLibrary')))
    # These two are registered at start.
    registrations['exec'] = 'm68kemu_thunks_exec'
    registrations['dos'] = 'm68kemu_thunks_dos'
    tables = ((manual, registrations[library]),
              (generated, 'm68kemu_thunks_' + library + '_gen'))
    selected = {}
    for path, table in tables:
        source = path.read_text()
        body = source.split('const struct M68KThunkEntry ' + table + '[] = {', 1)[1].split('};', 1)[0]
        rows = re.findall(r'\{\s*(\d+),\s*(\w+)\s*\}', body)
        count = source.split('const ULONG ' + table + '_count = ', 1)[1].split(';', 1)[0]
        for offset, name in rows[:int(count) if count.isdecimal() else len(rows)]:
            if int(offset):
                selected.setdefault(int(offset), (path, name))
    return selected


def prepare(root, group, out):
    emu = root / 'rom/m68kemu'
    manual = emu / 'm68kemu_thunks.c'
    common = list(constants(root, emu))
    common += [extract_function(emu / 'm68kemu_intern.h', name) for name in (
        'm68k_to_host', 'm68k_to_host_or_shadow', 'm68k_in_mem', 'm68k_read16',
        'm68k_read32', 'm68k_write_allowed', 'm68k_write32')]
    common += [extract_function(emu / 'm68kemu_shadow.c', name) for name in (
        'm68k_to_native_taglist_typed', 'm68k_to_native_taglist')]
    common.append(extract_function(emu / 'm68kemu_runtime.c', 'm68k_native_out'))
    (out / 'callback_common.inc').write_text(''.join(common))

    parts = []
    if group == 'intuition':
        parts.append(extract_function(manual, 'window_tags_from_m68k'))
        parts.append(extract_function(emu / 'm68kemu_boopsi.c', 'native_hook_tags'))
    if group == 'graphics':
        parts += [extract_function(emu / 'm68kemu_tags.c', name)
                  for name in ('item_ok', 'next_item', 'm68k_next_tag')]
        parts.append(extract_function(manual, 'video_data'))

    if group == 'layers':
        parts += [extract_function(manual, name) for name in (
            'rect_in', 'layer_program_hook', 'layer_backfill', 'layer_info',
            'layer_previous', 'layer_hook_tag', 'layer_tags')]

    for library, offsets in VECTORS[group].items():
        table = installed(emu, library)
        for offset in offsets:
            path, name = table[offset]
            parts.append(extract_function(path, name))
            parts.append(f'#define {library}_{offset} {name}\n')
        if library == 'exec':
            # Check even the two old stubs that both answer zero.
            for offset in range(852, 907, 6):
                parts.append(f'#define AVL_{offset} "{table[offset][1]}"\n')
    (out / 'callback_vectors.inc').write_text(''.join(parts))


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('group', choices=VECTORS)
    parser.add_argument('--cc', default=os.environ.get('CC', 'cc'))
    parser.add_argument('--sanitize', action='store_true')
    args = parser.parse_args()
    with tempfile.TemporaryDirectory(prefix='m68kemu-callbacks-') as tmp:
        out = Path(tmp)
        prepare(Path(__file__).resolve().parents[5], args.group, out)
        fixture = Path(__file__).with_name(f'test_{args.group}_callbacks.c')
        command = shlex.split(args.cc) + [
            '-std=c99', '-Wall', '-Wextra', '-Werror', '-Wno-unused-parameter',
            '-Wno-unused-function', '-g', '-O1', '-I' + tmp]
        if args.sanitize:
            command += ['-fsanitize=address,undefined', '-fno-sanitize-recover=all']
        binary = out / 'callbacks'
        subprocess.run(command + [str(fixture), '-o', str(binary)], check=True)  # nosec B603
        subprocess.run([str(binary)], check=True)  # nosec B603


if __name__ == '__main__':
    main()
