#!/usr/bin/env python3
"""Run the production LoadSeg() seglist for 68k programs on a 68k module with a resident tag."""
# Copyright (C) 2026, The AROS Development Team. All rights reserved.
# M68KEmu_SegListOut() and the record of the copies (guest_seg_record/free/
# index/forget, M68KEmu_SegListGuest/Take/Release/FreeOwned, M68KEmu_SegListsDone), with the copy
# M68KEmu_LoadHunks() and its release, come verbatim from m68kemu_memory.c;
# the accessors from m68kemu_intern.h. The segment layout of dos/bptr.h, the
# relocation list of dos/doshunks.h, the tags of dos/dostags.h and
# utility/tagitem.h and the error codes of dos/dos.h are cut out of the
# headers of the tree. No AROS SDK, CPU or emulated machine is needed.
import argparse
import importlib.util
import os
from pathlib import Path
import re
import shlex
import subprocess  # nosec B404 - the developer explicitly selects a compiler
import tempfile

from run_seglist_copy import hunk_memory_record


def cut(text, pattern, what):
    match = re.search(pattern, text, re.M | re.S)
    if not match:
        raise ValueError('Missing in the headers of the tree: ' + what)
    return match[0]


def prepare(args, output):
    here = Path(__file__).resolve().parent
    spec = importlib.util.spec_from_file_location('openlibrary_test_functions',
                                                here / 'run_openlibrary_versions.py')
    helper = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(helper)
    bridge = args.source_root / 'rom/m68kemu'
    include = args.source_root / 'compiler/include'
    output.mkdir(parents=True, exist_ok=True)
    memory = (bridge / 'm68kemu_memory.c').read_text()
    names = ['M68KEmu_ImageHunk', 'M68KEmu_LoadHunks', 'M68KEmu_FreeHunks', 'guest_seg_record',
             'guest_seg_free', 'M68KEmu_SegListOut', 'guest_seg_index', 'guest_seg_forget',
             'M68KEmu_SegListGuest', 'M68KEmu_SegListTake', 'M68KEmu_SegListRelease',
             'M68KEmu_SegListFreeOwned', 'M68KEmu_SegListsDone']
    if re.search(r'^BPTR M68KEmu_SegListNative\(', memory, re.M):
        names.append('M68KEmu_SegListNative')
    (output / 'loadseg_guest.inc').write_text('\n'.join(
        helper.extract_function(memory, name, 'm68kemu_memory.c') for name in names))
    dos_thunks = (bridge / 'm68kemu_thunks.c').read_text()
    table = re.search(r'const struct M68KThunkEntry m68kemu_thunks_dos\[\]\s*=\s*\{(.*?)\n\};',
                      dos_thunks, re.S)[1]
    add = re.search(r'\{\s*774,\s*(\w+)\s*\}', table)
    thunks = []
    if re.search(r'^static BPTR dos_seglist_in\(', dos_thunks, re.M):
        thunks.append(helper.extract_function(dos_thunks, 'dos_seglist_in'))
    assert re.search(r'\{\s*504,\s*thunk_dos_RunCommand\s*\}', table)
    thunks.append(helper.extract_function(dos_thunks, 'thunk_dos_RunCommand'))
    if add:
        thunks.append(helper.extract_function(dos_thunks, add[1]))
    else:
        generated = (bridge / 'm68kemu_thunks_gen.c').read_text()
        assert re.search(r'\{\s*774,\s*thunk_dos_AddSegment\s*\}', generated)
        thunks.append(helper.extract_function(generated, 'thunk_dos_AddSegment',
                                              'm68kemu_thunks_gen.c'))
    thunks.append('#define ADD_SEGMENT_THUNK ' + (add[1] if add else 'thunk_dos_AddSegment') + '\n')
    (output / 'dos_thunks.inc').write_text('\n'.join(thunks))
    # The headers are not UTF-8 (a copyright sign is one Latin-1 byte).
    tagitem = (include / 'utility/tagitem.h').read_text(encoding='latin-1')
    dostags = (include / 'dos/dostags.h').read_text(encoding='latin-1')
    doshunks = (include / 'dos/doshunks.h').read_text(encoding='latin-1')
    bptr = (include / 'dos/bptr.h').read_text(encoding='latin-1')
    dos = (include / 'dos/dos.h').read_text(encoding='latin-1')
    intern = (bridge / 'm68kemu_intern.h').read_text()
    record = '\n'.join([
        cut(tagitem, r'^typedef ULONG Tag;[^\n]*$', 'Tag'),
        cut(tagitem, r'^struct TagItem\s*\{.*?^\}[^\n;]*;', 'struct TagItem'),
        cut(tagitem, r'^#define TAG_DONE\b[^\n]*$', 'TAG_DONE'),
        cut(tagitem, r'^#define TAG_USER\b[^\n]*$', 'TAG_USER'),
        cut(dostags, r'^#define GSLI_Dummy\b[^\n]*$', 'GSLI_Dummy'),
        cut(dostags, r'^#define GSLI_68KHUNK\b[^\n]*$', 'GSLI_68KHUNK'),
        cut(dostags, r'^#define GSLI_68KRELOCS\b[^\n]*$', 'GSLI_68KRELOCS'),
        cut(doshunks, r'^struct HunkRelocGroup\s*\{.*?^struct HunkRelocTable\s*\{.*?^\};',
            'the relocation list of dos/doshunks.h'),
        hunk_memory_record(),
        cut(bptr, r'^struct AROSSegment\s*\{.*?^\}[^\n;]*;', 'struct AROSSegment'),
        cut(bptr, r'^#define AROS_SEG_PREFIX\b.*?^#define AROS_SEG_DATALEN\(seg\)[^\n]*\n[^\n]*$',
            'the segment macros of dos/bptr.h'),
        cut(dos, r'^#define ERROR_NO_FREE_STORE\b[^\n]*$', 'ERROR_NO_FREE_STORE'),
        cut(dos, r'^#define ERROR_OBJECT_WRONG_TYPE\b[^\n]*$', 'ERROR_OBJECT_WRONG_TYPE'),
        cut(intern, r'^\s*#define M68KEMU_HANDLE_BASE\b[^\n]*$', 'M68KEMU_HANDLE_BASE'),
        cut(intern, r'^\s*#define M68KEMU_MAX_HANDLES\b[^\n]*$', 'M68KEMU_MAX_HANDLES'),
        cut(dos, r'^#define ERROR_BAD_HUNK\b[^\n]*$', 'ERROR_BAD_HUNK'),
        cut(intern, r'^struct M68KGuestSeg\s*\{.*?^\};', 'struct M68KGuestSeg'),
        cut(intern, r'^\s*#define M68KEMU_MAX_GUEST_SEGS\b[^\n]*$', 'M68KEMU_MAX_GUEST_SEGS'),
    ]) + '\n'
    if not record.isascii():
        raise ValueError('The parts cut out of the headers are not plain ASCII')
    (output / 'loadseg_record.inc').write_text(record)
    names = ['m68k_to_host', 'm68k_in_mem', 'm68k_read16', 'm68k_read32', 'm68k_write_allowed', 'm68k_write32']
    (output / 'accessors.inc').write_text('\n'.join(
        helper.extract_function(intern, name, 'm68kemu_intern.h') for name in names))
    return here


def run(args, output):
    here = prepare(args, output)
    if args.prepare_only:
        return
    sanitizer = ['-fsanitize=address,undefined', '-fno-sanitize-recover=all'] if args.sanitize else []
    command = shlex.split(args.cxx) + [
        '-std=c++20', '-Wall', '-Wextra', '-Werror', '-Wno-unused-function',
        '-Wno-unused-parameter', '-Wno-zero-length-array',
        '-g', '-O1', '-I' + str(output),
        str(here / 'test_loadseg_guest.cpp'),
        '-o', str(output / 'test_loadseg_guest')] + sanitizer
    subprocess.run(command, check=True)  # nosec B603 - developer-selected compiler argv
    env = os.environ.copy()
    env.setdefault('ASAN_OPTIONS', 'detect_leaks=0')
    subprocess.run([str(output / 'test_loadseg_guest')], check=True, env=env)  # nosec B603 - binary built above


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--source-root', type=Path, default=Path(__file__).resolve().parents[5])
    parser.add_argument('--build-dir', type=Path)
    parser.add_argument('--cxx', default=os.environ.get('CXX', 'c++'))
    parser.add_argument('--sanitize', action='store_true')
    parser.add_argument('--prepare-only', action='store_true',
                        help='write the extracted sources and stop: no compiler, no run')
    args = parser.parse_args()
    if args.build_dir:
        run(args, args.build_dir.resolve())
    else:
        with tempfile.TemporaryDirectory(prefix='m68kemu-loadseg-guest-') as path:
            run(args, Path(path))


if __name__ == '__main__':
    main()
