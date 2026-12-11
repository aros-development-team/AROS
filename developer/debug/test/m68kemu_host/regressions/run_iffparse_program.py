#!/usr/bin/env python3
"""Compile and run the iffparse.library regression: a 68k program's IFFHandle and stream."""
# Copyright (C) 2026, The AROS Development Team. All rights reserved.
#
# The memory accessors come verbatim from m68kemu_intern.h, the handle table
# (m68k_bptr_out, m68k_bptr_in, m68k_native_out, m68k_bptr_drop) and the
# FileHandle that Open() builds in program memory (m68k_fh_project,
# m68k_fh_in, m68k_fh_close, with their record from m68kemu_intern.h and
# offsets from m68kemu_offsets.h) from m68kemu_runtime.c, the dos Open and
# Close thunks and the iffparse manual
# thunks (the section from its heading to its table) from m68kemu_thunks.c,
# the iffparse thunks the test reaches from m68kemu_thunks_gen.c and the
# struct sizes and shadow types from m68kemu_shadow_layouts.h. The heap, the
# shadow table and iffparse.library itself are doubles in
# test_iffparse_program.c. The manual table counts only when
# M68KEmu_OpenLibrary gives it to iffparse.library; the thunks are looked up
# in it first and in the generated table second, as m68kemu_moira.cpp does.
# No AROS SDK, Moira checkout or emulated machine is needed.
import argparse
import os
from pathlib import Path
import re
import shlex
import subprocess  # nosec B404 - this developer test must run a compiler
import tempfile

ACCESSORS = ('m68k_to_host', 'm68k_to_host_or_shadow', 'm68k_in_mem', 'm68k_read32',
             'm68k_write_allowed', 'm68k_guest_write_guarded', 'm68k_write32')
RUNTIME = ('m68k_bptr_out', 'm68k_bptr_in', 'm68k_native_out', 'handle_slot_release', 'm68k_bptr_drop')
DOS = ('thunk_dos_Open', 'thunk_dos_Close')
FILES = ('fh_refused_line', 'm68k_fh_in', 'm68k_fh_project', 'm68k_fh_close')
FILE_DEFINES = ('M68K_SIZEOF_MSGPORT', 'M68K_SIZEOF_FILEHANDLE', 'M68K_FH_PORT', 'M68K_FH_TYPE', 'M68K_FH_ARG1')
# the generated iffparse thunks the test reaches, directly or through a manual one
GEN_LVOS = (30, 36, 42, 48, 54, 60, 66, 72, 78, 84, 90, 102, 108, 114, 120,
            126, 132, 138, 144, 150, 156, 162, 168, 174, 180, 198, 228, 234, 240, 246, 252)
LAYOUTS = ('IFFHandle', 'ContextNode', 'StoredProperty', 'CollectionItem',
           'ClipboardHandle', 'LocalContextItem')
SECTION_START = '/* -- iffparse.library manual thunks'
SECTION_END = re.compile(r'^const ULONG m68kemu_thunks_iffparse_manual_count =[^;]*;\n', re.M | re.S)


def masked(source):
    return re.sub(
        r'//[^\n]*|/\*[\s\S]*?\*/|"(?:\\.|[^"\\])*"|\'(?:\\.|[^\'\\])*\'',
        lambda match: ''.join('\n' if c == '\n' else ' ' for c in match[0]),
        source)


def extract_function(source, name, filename):
    text = masked(source)
    match = re.search(r'(?m)^(?=\S)[^\n;{}]*\b' + re.escape(name) +
                      r'\s*\([^;{}]*\)[^;{}]*\{', text)
    if not match:
        raise ValueError(f'{filename}: definition of {name} not found')
    end = text.index('{', match.start()) + 1
    depth = 1
    while depth:
        depth += (text[end] == '{') - (text[end] == '}')
        end += 1
    line = source[:match.start()].count('\n') + 1
    return f'#line {line} "{filename}"\n' + source[match.start():end] + '\n'


def extract_define(source, name, filename):
    match = re.search(r'(?m)^[ \t]*#define ' + re.escape(name) + r'\b.*$', source)
    if not match:
        raise ValueError(f'{filename}: #define {name} not found')
    return match[0].strip() + '\n'


def table(source, name):
    match = re.search(r'^const struct M68KThunkEntry ' + re.escape(name) +
                      r'\[\] = \{(.*?)^\};', source, re.M | re.S)
    if not match:
        return {}
    return {int(lvo): thunk for lvo, thunk in re.findall(r'\{\s*(\d+),\s*(\w+)\s*\}', match[1])}


def prepare(args, output):
    emu = args.source_root / 'rom/m68kemu'
    read = lambda name: (emu / name).read_text(encoding='utf-8')
    intern, runtime, thunks = read('m68kemu_intern.h'), read('m68kemu_runtime.c'), read('m68kemu_thunks.c')
    generated, layouts = read('m68kemu_thunks_gen.c'), read('m68kemu_shadow_layouts.h')

    # the manual table is reached before the generated one
    dispatch = read('m68kemu_moira.cpp')
    first = dispatch.index('for (ULONG j = 0; j < lib->num_thunks; j++)')
    second = dispatch.index('for (ULONG j = 0; j < lib->num_gen_thunks; j++)')
    assert first < second and 'return;' in dispatch[first:second]

    output.mkdir(parents=True, exist_ok=True)
    (output / 'defines.inc').write_text(''.join(
        extract_define(intern, name, 'm68kemu_intern.h')
        for name in ('M68KEMU_MAX_HANDLES', 'M68KEMU_HANDLE_BASE', 'M68KEMU_MAX_SHADOWS')))
    (output / 'access.inc').write_text(''.join(
        extract_function(intern, name, 'm68kemu_intern.h') for name in ACCESSORS))
    (output / 'runtime.inc').write_text(''.join(
        extract_function(runtime, name, 'm68kemu_runtime.c') for name in RUNTIME
        # a tree without the release count runs the same cases and fails them
        if name != 'handle_slot_release' or 'void handle_slot_release(' in runtime))
    (output / 'dos.inc').write_text(''.join(
        extract_function(thunks, name, 'm68kemu_thunks.c') for name in DOS))
    record = re.search(r'(?ms)^struct M68KFileHandle\n\{.*?^\};\n', intern)
    if not record or 'BPTR m68k_fh_in(' not in runtime:
        raise ValueError('m68kemu: the FileHandle that Open() builds is missing')
    offsets = read('m68kemu_offsets.h')
    (output / 'file-record.inc').write_text('#line %d "m68kemu_intern.h"\n%s' % (
        intern[:record.start()].count('\n') + 1, record[0]))
    (output / 'files.inc').write_text(
        ''.join(extract_define(offsets, name, 'm68kemu_offsets.h') for name in FILE_DEFINES) +
        ''.join(extract_function(runtime, name, 'm68kemu_runtime.c') for name in FILES))

    gen = table(generated, 'm68kemu_thunks_iffparse_gen')
    body = [extract_function(generated, gen[lvo], 'm68kemu_thunks_gen.c') for lvo in GEN_LVOS]
    body.append('const struct M68KThunkEntry m68kemu_thunks_iffparse_gen[] = {\n' +
                ''.join(f'    {{ {lvo}, {gen[lvo]} }},\n' for lvo in GEN_LVOS) +
                '    { 0, NULL }\n};\n')
    (output / 'gen.inc').write_text(''.join(body))

    rows = []
    for name in LAYOUTS:
        match = re.search(r'\{ "' + name + r'", (\d+), (\d+), shadow_fields_' + name + r' \}', layouts)
        rows.append(f'    {{ "{name}", {match[1]}, {match[2]}, NULL }},\n')
    (output / 'layouts.inc').write_text(
        'static const struct M68KStructLayout test_layouts[] = {\n' + ''.join(rows) + '};\n')

    opening = extract_function(thunks, 'M68KEmu_OpenLibrary', 'm68kemu_thunks.c')
    wired = re.search(r'if \(strcmp\(name, "iffparse\.library"\) == 0\) \{\s*'
                      r'manual = m68kemu_thunks_iffparse_manual;\s*'
                      r'manual_count = m68kemu_thunks_iffparse_manual_count;', opening)
    start = thunks.find(SECTION_START)
    if wired and start >= 0:
        end = SECTION_END.search(thunks, start).end()
        line = thunks[:start].count('\n') + 1
        manual = f'#line {line} "m68kemu_thunks.c"\n' + thunks[start:end]
        destroy = extract_function(read('m68kemu_memory.c'), 'M68KEmu_DestroyContext', 'm68kemu_memory.c')
        cleanup = re.search(r'(?m)^    m68k_iffparse_cleanup\(ctx\);$', destroy)
        if not cleanup:
            raise ValueError('iffparse cleanup is missing from M68KEmu_DestroyContext')
        if any(destroy.index(cleanup[0]) > destroy.index(release)
               for release in ('FreeMem(ctx->mem,', 'FreeVec(ctx->handles)')):
            raise ValueError('iffparse cleanup runs after the handle table or guest memory is freed')
        manual += 'static void teardown_iffparse(struct M68KEmuContext *ctx) { m68k_iffparse_cleanup(ctx); }\n'
    else:
        # nothing for iffparse.library: every call takes the generated thunk
        manual = ('const struct M68KThunkEntry m68kemu_thunks_iffparse_manual[] = { { 0, NULL } };\n'
                  'const ULONG m68kemu_thunks_iffparse_manual_count = 0;\n'
                  'static void teardown_iffparse(struct M68KEmuContext *ctx) { (void)ctx; }\n')
    (output / 'manual.inc').write_text(manual)


def run(args, output):
    prepare(args, output)
    here = Path(__file__).resolve().parent
    command = shlex.split(args.cc) + [
        '-std=c99', '-Wall', '-Wextra', '-Werror', '-Wno-unused-function', '-Wno-unused-parameter',
        '-g', '-O1', '-I' + str(output),
        str(here / 'test_iffparse_program.c'), '-o', str(output / 'test_iffparse_program'),
    ]
    if args.sanitize:
        command += ['-fsanitize=address,undefined', '-fno-sanitize-recover=all']
    subprocess.run(command, check=True)  # nosec B603 - developer-selected compiler argv
    env = os.environ.copy()
    env.setdefault('ASAN_OPTIONS', 'detect_leaks=0')
    subprocess.run([str(output / 'test_iffparse_program')], check=True, env=env)  # nosec B603


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--source-root', type=Path, default=Path(__file__).resolve().parents[5])
    parser.add_argument('--build-dir', type=Path)
    parser.add_argument('--cc', default=os.environ.get('CC', 'cc'))
    parser.add_argument('--sanitize', action='store_true')
    args = parser.parse_args()
    if args.build_dir:
        run(args, args.build_dir.resolve())
    else:
        with tempfile.TemporaryDirectory(prefix='m68kemu-iffparse-program-') as path:
            run(args, Path(path))


if __name__ == '__main__':
    main()
