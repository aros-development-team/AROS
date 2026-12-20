#!/usr/bin/env python3
# Copyright (C) 2026, The AROS Development Team. All rights reserved.
"""Exercise the DOS argument and object thunks with a recording native parser."""
import argparse
import os
from pathlib import Path
import re
import shlex
import subprocess  # nosec B404 - developer-selected compiler
import tempfile

from run_bitmap_result import extract_function
from run_lock_boundary import extract_define, extract_struct


def rdargs_layout(bridge):
    types = (bridge / 'm68kemu_shadow.h').read_text()
    source = (bridge / 'm68kemu_shadow_layouts.h').read_text()
    macros = source.index('#define SHADOW_FIELD_TYPE(')
    fields = source.index('static const struct M68KFieldMap shadow_fields_RDArgs[]')
    table = source.index('static const struct M68KStructLayout shadow_gen_layouts[]')
    row = source.index('    { "RDArgs",', table)
    end = source.index('    { NULL, 0, 0, NULL }', row)
    return [types[types.index('enum {'):types.index('struct M68KEmuContext;')],
            source[macros:source.index('\n\n', macros)],
            source[fields:source.index('\n};', fields) + 3],
            source[table:source.index('\n', table)],
            source[row:source.index('\n', row)],
            source[end:source.index('\n};', end) + 3]]


def prepare(output):
    root = Path(__file__).resolve().parents[5]
    bridge = root / 'rom/m68kemu'
    public = root / 'compiler/include'
    header = bridge / 'm68kemu_intern.h'
    thunks = bridge / 'm68kemu_thunks.c'
    runtime = bridge / 'm68kemu_runtime.c'
    shadow = bridge / 'm68kemu_shadow.c'
    args = public / 'dos/rdargs.h'
    declarations = []
    for path, names in (
        (header, 'M68KEMU_MAX_HANDLES M68KEMU_HANDLE_BASE M68KEMU_MAX_SHADOWS '
                 'M68KEMU_MAX_RDARGS M68KEMU_FAULT_STUB'),
        (bridge / 'm68kemu_offsets.h', 'M68K_TC_TRAPALLOC M68K_TC_TRAPCODE '
                                        'M68K_DEFAULT_TRAPALLOC M68K_SCR_LAYERINFO'),
        (thunks, 'RDA_KIND_STRING RDA_KIND_NUMBER RDA_KIND_SWITCH RDA_KIND_MULTI SHADOW_EXALL'),
        (public / 'exec/memory.h', 'MEMF_ANY MEMB_CLEAR MEMF_CLEAR'),
        (public / 'dos/dos.h', 'DOS_RDARGS DOS_EXALLCONTROL DOS_FIB ERROR_BAD_TEMPLATE '
                               'ERROR_BAD_NUMBER ERROR_OBJECT_IN_USE ERROR_NO_FREE_STORE'),
        (args, 'RDAB_STDIN RDAB_NOPROMPT RDAB_NOALLOC RDAF_STDIN RDAF_NOPROMPT RDAF_NOALLOC'),
    ):
        source = path.read_text(encoding='latin1')
        declarations.extend(extract_define(source, n, path.name) for n in names.split())
    for path, name in ((args, 'CSource'), (args, 'RDArgs'), (header, 'M68KReadArgs')):
        declarations.append(extract_struct(path.read_text(encoding='latin1'), name, path.name))
    declarations.extend(rdargs_layout(bridge))
    offsets = (bridge / 'm68k_offsets.txt').read_text()
    for field in ('CS_Buffer', 'CS_Length', 'CS_CurChr', 'RDA_DAList', 'RDA_Buffer',
                  'RDA_BufSiz', 'RDA_ExtHelp', 'RDA_Flags'):
        offset = re.search(r'^OFF\|RDArgs\|' + field + r'\|(\d+)\|', offsets, re.M)
        declarations.append('#define OFF_' + field + ' ' + offset[1])
    (output / 'declarations.inc').write_text('\n'.join(declarations) + '\n')

    bodies = []
    for path, names in (
        (header, 'm68k_to_host m68k_to_host_or_shadow m68k_in_mem m68k_read32 '
                 'm68k_write_allowed m68k_guest_write_guarded m68k_write16 m68k_write32'),
        (runtime, 'm68k_bptr_out m68k_native_out handle_slot_release m68k_bptr_drop'),
        (thunks, 'shadow_register shadow_lookup shadow_remove m68k_argument_string'),
        (shadow, 'sync_fields shadow_find_layout shadow_create shadow_create_by_name '
                 'shadow_destroy'),
        (thunks, 'rda_kinds rda_object rda_input rda_prepare rda_parse rda_string rda_value '
                 'rda_results rda_release rda_find rda_defaults thunk_dos_ReadArgs '
                 'thunk_dos_FreeArgs rda_free_object exall_control_new exall_control '
                 'thunk_dos_AllocDosObject dos_native_object thunk_dos_FreeDosObject'),
    ):
        bodies.extend(extract_function(path, name) for name in names.split())
    (output / 'thunks.inc').write_text('\n'.join(bodies))


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--sanitize', action='store_true')
    args = parser.parse_args()
    with tempfile.TemporaryDirectory(prefix='m68kemu-readargs-') as name:
        output = Path(name)
        prepare(output)
        command = shlex.split(os.environ.get('CC', 'cc'))
        command += ['-std=c99', '-Wall', '-Wextra', '-Werror', '-g']
        if args.sanitize:
            command += ['-fsanitize=address,undefined', '-fno-sanitize-recover=all']
        binary = output / 'readargs'
        fixture = Path(__file__).with_name('test_readargs.c')
        subprocess.run(command + ['-I', name, str(fixture), '-o', str(binary)],
                       check=True)  # nosec B603 - argument vector only
        subprocess.run([str(binary)], check=True)  # nosec B603 - fixture built above


if __name__ == '__main__':
    main()
