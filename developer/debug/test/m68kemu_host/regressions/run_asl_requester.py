#!/usr/bin/env python3
"""Exercise ASL requester thunks against a recording native ASL stub."""
# Copyright (C) 2026, The AROS Development Team. All rights reserved.

import argparse
import os
from pathlib import Path
import re
import shlex
import subprocess  # nosec B404 - the developer selects the host compiler
import tempfile

from run_rastport_area_pattern import extract_function


LVOS = (30, 36, 42, 48, 54, 60, 78, 84)


def table_entries(path, kind):
    match = re.search(
        rf'^const struct M68KThunkEntry m68kemu_thunks_asl_{kind}\[\] = \{{(.*?)^\}};',
        path.read_text(), re.M | re.S)
    return dict((int(lvo), name) for lvo, name in
                re.findall(r'\{\s*(\d+)\s*,\s*(\w+)\s*\}', match[1])) if match else {}


def definitions(path, *names):
    source = path.read_text(encoding='latin-1')
    lines = []
    for name in names:
        line = re.search(r'(?m)^\s*#define[ \t]+' + name + r'\b[^\n]*', source)
        lines.append(line[0].strip().split('/*', 1)[0].rstrip())
    return '\n'.join(lines) + '\n'


def structures(path, *names):
    source = path.read_text(encoding='latin-1')
    return '\n'.join(re.search(r'(?ms)^struct ' + name + r'\s*\{.*?^\};', source)[0]
                     for name in names) + '\n'


def asl_tag_definitions(path):
    source = path.read_text(encoding='latin-1')
    lines = []
    for match in re.finditer(r'(?m)^#define[ \t]+ASL(?:FR|FO|SM)_\w+[^\n]*', source):
        lines.append(match[0].strip().split('/*', 1)[0].rstrip())
    return '\n'.join(lines) + '\n'


REQUESTERS = ('FileRequester', 'FontRequester', 'ScreenModeRequester')


def fixture_headers(rom, include, manual):
    intern = rom / 'm68kemu_intern.h'
    native = include / 'libraries/asl.h'
    headers = [
        definitions(intern, 'M68KEMU_HANDLE_BASE', 'M68KEMU_MAX_HANDLES',
                    'M68KEMU_MAX_SHADOWS', 'M68KEMU_HEAP_BASE',
                    'M68KEMU_LOCK_OWNED', 'M68KEMU_LOCK_BORROWED'),
        definitions(include / 'utility/tagitem.h', 'TAG_USER', 'TAG_DONE', 'TAG_MORE',
                    'TAG_IGNORE', 'TAG_SKIP'),
        definitions(include / 'intuition/intuition.h', 'WA_Dummy', 'WA_IDCMP', 'WA_Flags'),
        definitions(include / 'intuition/screens.h', 'SA_Dummy', 'SA_DisplayID', 'SA_Overscan'),
        definitions(include / 'graphics/modeid.h', 'BIDTAG_SourceID', 'BIDTAG_MonitorID',
                    'BIDTAG_DIPFMustHave', 'BIDTAG_DIPFMustNotHave'),
        definitions(include / 'dos/dos.h', 'ERROR_NO_FREE_STORE'),
        definitions(native, 'ASL_TB', 'ASL_FileRequest', 'ASL_FontRequest',
                    'ASL_ScreenModeRequest'),
        asl_tag_definitions(native),
        structures(include / 'workbench/startup.h', 'WBArg'),
        structures(include / 'graphics/text.h', 'TextAttr', 'TTextAttr'),
        structures(native, *REQUESTERS),
        structures(rom / 'm68kemu_shadow.h', 'M68KStructLayout'),
        definitions(rom / 'm68kemu_thunks.h', 'THUNK_D', 'THUNK_A', 'THUNK_PTR'),
    ]
    if 'struct M68KAslPenState\n' in (rom / 'm68kemu_shadow.h').read_text():
        headers.append(structures(rom / 'm68kemu_shadow.h', 'M68KAslPenState'))
    if manual:
        headers.append('#define ASL_FIXTURE_MANUAL 1\n')
    layout_text = (rom / 'm68kemu_shadow_layouts.h').read_text()
    headers.append('static const struct M68KStructLayout layouts[] = {\n')
    for name in REQUESTERS:
        prefix = re.search(r'(?m)^    (\{ "' + name + r'", \d+, \d+, )'
                           r'shadow_fields_' + name + r' \},$', layout_text)[1]
        headers.append('    ' + prefix + 'NULL },\n')
    headers.append('};\n')
    return headers


def check_manual_dispatch(rom, thunks, manual):
    opening = extract_function(thunks, 'M68KEmu_OpenLibrary')
    assert re.search(r'if \(strcmp\(name, "asl.library"\) == 0\) \{\s*'
                     r'manual = m68kemu_thunks_asl_manual;\s*'
                     r'manual_count = m68kemu_thunks_asl_manual_count;', opening)
    dispatch = (rom / 'm68kemu_moira.cpp').read_text()
    first = dispatch.index('for (ULONG j = 0; j < lib->num_thunks; j++)')
    second = dispatch.index('for (ULONG j = 0; j < lib->num_gen_thunks; j++)')
    assert first < second and 'return;' in dispatch[first:second]
    assert set(manual) == set(LVOS)


def converter_parts(shadow):
    shadow_text = shadow.read_text()
    parts = []
    if 'static BOOL asl_string_in_mem(' in shadow_text:
        parts.append(extract_function(shadow, 'asl_string_in_mem'))
    if 'static struct TagItem *native_taglist(' in shadow_text:
        parts.append(extract_function(shadow, 'native_taglist'))
    parts.append(extract_function(shadow, 'm68k_to_native_asl_taglist'))
    parts.append(extract_function(shadow, 'free_native_taglist'))
    return parts


def requester_types(thunks, thunks_text):
    parts = [definitions(thunks, 'ASL_STRING_LIMIT')]
    if re.search(r'(?m)^#define ASL_MAX_ARGS\b', thunks_text):
        parts.append(definitions(thunks, 'ASL_MAX_ARGS'))
    if 'struct M68KAslString\n' in thunks_text:
        parts.append(structures(thunks, 'M68KAslString'))
    if 'struct M68KAslArgs\n' in thunks_text:
        parts.append(structures(thunks, 'M68KAslArgs'))
    parts.append(structures(thunks, 'M68KAslRequester'))
    return parts


def requester_helpers(thunks_text):
    helpers = ['tag_find', 'asl_drop_strings']
    if 'static BOOL asl_stage_string(' in thunks_text:
        helpers.extend(('asl_string_length', 'asl_stage_string', 'asl_rollback_strings'))
    else:
        if 'static ULONG asl_string_length(' in thunks_text:
            helpers.append('asl_string_length')
        helpers.append('asl_copy_string')
    if 'static void asl_retire_args_lock(' in thunks_text:
        helpers.append('asl_retire_args_lock')
    if 'static void asl_drop_args(' in thunks_text:
        helpers.append('asl_drop_args')
    if 'static BOOL asl_stage_args(' in thunks_text:
        helpers.append('asl_stage_args')
    elif 'static BOOL asl_sync_args(' in thunks_text:
        helpers.append('asl_sync_args')
    helpers.extend(('asl_sync', 'asl_find', 'asl_free',
                    'm68k_asl_cleanup', 'asl_alloc', 'asl_request'))
    return helpers


def manual_parts(rom, manual):
    thunks = rom / 'm68kemu_thunks.c'
    check_manual_dispatch(rom, thunks, manual)
    parts = [extract_function(thunks, name) for name in (
        'shadow_register', 'shadow_lookup', 'shadow_remove')]
    parts.extend(converter_parts(rom / 'm68kemu_shadow.c'))
    thunks_text = thunks.read_text()
    parts.extend(requester_types(thunks, thunks_text))
    parts.extend(extract_function(thunks, name) for name in requester_helpers(thunks_text))
    return parts


def generated_parts(rom):
    shadow = rom / 'm68kemu_shadow.c'
    parts = []
    # a tree whose generic converter is a wrapper of the typed one
    if 'm68k_to_native_taglist_typed(' in shadow.read_text():
        parts.append(extract_function(shadow, 'm68k_to_native_taglist_typed'))
    parts.append(extract_function(shadow, 'm68k_to_native_taglist'))
    return parts


def thunk_parts(thunks, generated, manual, fallback):
    emitted = set()
    entries = []
    parts = []
    for lvo in LVOS:
        path, name = (thunks, manual[lvo]) if lvo in manual else (generated, fallback[lvo])
        if name not in emitted:
            parts.append(extract_function(path, name))
            emitted.add(name)
        entries.append(f'    {{ {lvo}, {name} }},\n')
    parts.append('static const struct M68KThunkEntry tested_thunks[] = {\n' +
                 ''.join(entries) + '};\n')
    return parts


def teardown_part(rom, manual):
    destroy = extract_function(rom / 'm68kemu_memory.c', 'M68KEmu_DestroyContext')
    cleanup = re.search(r'(?m)^    m68k_asl_cleanup\(ctx\);$', destroy)
    if manual and not cleanup:
        raise ValueError('ASL cleanup is missing from context teardown')
    if cleanup and destroy.index(cleanup[0]) > destroy.index('FreeMem(ctx->mem,'):
        raise ValueError('ASL cleanup runs after program memory is freed')
    return ('static void teardown_asl(struct M68KEmuContext *ctx)\n{\n' +
            (cleanup[0] if cleanup else '    (void)ctx;') + '\n}\n')


def prepare(source, output):
    rom = source / 'rom/m68kemu'
    thunks = rom / 'm68kemu_thunks.c'
    generated = rom / 'm68kemu_thunks_gen.c'
    intern = rom / 'm68kemu_intern.h'
    runtime = rom / 'm68kemu_runtime.c'
    manual = table_entries(thunks, 'manual')
    fallback = table_entries(generated, 'gen')
    headers = fixture_headers(rom, source / 'compiler/include', manual)

    parts = [extract_function(intern, name) for name in (
        'm68k_to_host', 'm68k_in_mem', 'm68k_read16', 'm68k_read32', 'm68k_write_allowed',
        'm68k_write16', 'm68k_write32', 'm68k_to_host_or_shadow')]
    parts.extend(extract_function(runtime, name) for name in (
        'handle_slot_release', 'lock_slot_end', 'lock_hold_end',
        'm68k_bptr_out', 'm68k_lock_out', 'm68k_lock_retire', 'm68k_bptr_drop_native',
        'm68k_lock_borrowed', 'm68k_lock_in',
        'lock_memory_valid', 'm68k_filelock_valid', 'm68k_lock_read', 'm68k_lock_current_in',
        'm68k_bptr_in', 'm68k_native_out'))
    parts.extend(manual_parts(rom, manual) if manual else generated_parts(rom))
    parts.extend(thunk_parts(thunks, generated, manual, fallback))
    parts.append(teardown_part(rom, manual))

    output.mkdir(parents=True, exist_ok=True)
    (output / 'asl_headers.inc').write_text(''.join(headers))
    (output / 'asl_thunks.inc').write_text(''.join(parts))


def run(args, output):
    prepare(args.source_root.resolve(), output)
    exe = output / 'test_asl_requester'
    command = shlex.split(args.cc) + [
        '-std=c99', '-Wall', '-Wextra', '-Werror', '-Wno-unused-function',
        '-Wno-unused-parameter', '-O1', '-g', '-I' + str(output),
        str(Path(__file__).with_name('test_asl_requester.c')), '-o', str(exe),
    ]
    if args.sanitize:
        command += ['-fsanitize=address,undefined', '-fno-sanitize-recover=all',
                    '-fno-omit-frame-pointer']
    subprocess.run(command, check=True)  # nosec B603
    return subprocess.run([str(exe)]).returncode  # nosec B603


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--source-root', type=Path,
                        default=Path(__file__).resolve().parents[5])
    parser.add_argument('--build-dir', type=Path)
    parser.add_argument('--cc', default=os.environ.get('CC', 'cc'))
    parser.add_argument('--sanitize', action='store_true')
    args = parser.parse_args()
    if args.build_dir:
        return run(args, args.build_dir.resolve())
    with tempfile.TemporaryDirectory(prefix='m68kemu-asl-requester-') as name:
        return run(args, Path(name))


if __name__ == '__main__':
    raise SystemExit(main())
