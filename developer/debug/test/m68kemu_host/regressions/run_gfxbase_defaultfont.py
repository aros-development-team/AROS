#!/usr/bin/env python3
"""Check GfxBase->DefaultFont 68k TextFont shadow and OpenFont/CloseFont lifetime."""
# Copyright (C) 2026, The AROS Development Team. All rights reserved.
import argparse
import os
from pathlib import Path
import re
import shlex
import subprocess  # nosec B404 - developer-selected compiler
import sys
import tempfile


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
    memory = bridge / 'm68kemu_memory.c'
    shadow = bridge / 'm68kemu_shadow.c'
    thunks = bridge / 'm68kemu_thunks.c'
    layouts = bridge / 'm68kemu_shadow_layouts.h'
    intern = bridge / 'm68kemu_intern.h'
    offsets = bridge / 'm68kemu_offsets.h'
    shadow_h = bridge / 'm68kemu_shadow.h'

    intern_t = intern.read_text(encoding='latin1')
    offsets_t = offsets.read_text(encoding='latin1')
    layouts_t = layouts.read_text(encoding='latin1')
    shadow_ht = shadow_h.read_text(encoding='latin1')
    shadow_t = shadow.read_text(encoding='latin1')

    destroy_fn = extract_function(memory, 'M68KEmu_DestroyContext') or ''
    has_destroy_call = 'm68k_gfxbase_cleanup(ctx);' in destroy_fn

    constants = re.findall(
        r'^[ \t]*#define (?:M68KEMU_(?:MAX_LIBS|MAX_SHADOWS|MAX_HANDLES|HANDLE_BASE|'
        r'LIBBASE_REGION|LIBBASE_SIZE)|M68K_SIZEOF_(?:LIBRARY|EXECBASE)|'
        r'M68K_(?:GB_DEFAULTFONT|GB_CHIPREVBITS0|JT_SLOT_SIZE|OP_ALINE|OP_NOP|'
        r'LIB_VERSION|LIB_REVISION)|SHADOW_(?:GLYPHS|FONTNAME))(?=[ (\t])[^\n]*',
        '\n'.join((intern_t, offsets_t, shadow_t)), re.M)
    constants.append(re.search(r'(?m)^[ \t]*#define M68KEMU_FAULT_STUB\b.*$', intern_t)[0].strip())
    for macro in ('M68K_TC_TRAPCODE', 'M68K_TC_TRAPALLOC', 'M68K_DEFAULT_TRAPALLOC'):
        constants.append(re.search(rf'(?m)^#define {macro}\b.*$', offsets_t)[0])
    if not any('M68K_GB_DEFAULTFONT' in c for c in constants):
        constants.append('#define M68K_GB_DEFAULTFONT 154')
    constants.append('#define HAS_DESTROY_CLEANUP_CALL %d' % (1 if has_destroy_call else 0))

    declarations = shadow_ht.split('/* Field types */', 1)[1].split('struct M68KEmuContext;', 1)[0]
    declarations += re.search(r'(?ms)^struct M68KFakeLibBase\n\{.*?^\};', intern_t)[0] + '\n'
    (output / 'declarations.inc').write_text('\n'.join(constants) + '\n' + declarations)

    gb_fields = layouts_t.split('shadow_fields_GfxBase[] = {', 1)[1].split('};', 1)[0]
    gb_rows = re.findall(r'^ +SHADOW_FIELD\([^\n]*, (?:DefaultFont|ChipRevBits0|MemType)\),$', gb_fields, re.M)
    tf_fields = layouts_t.split('shadow_fields_TextFont[] = {', 1)[1].split('};', 1)[0]
    tf_rows = re.findall(r'^ +SHADOW_FIELD\([^\n]*\),$', tf_fields, re.M)
    gb_desc = re.search(r'(?m)^ +\{ "GfxBase",.*\},$', layouts_t)[0].strip().rstrip(',')
    tf_desc = re.search(r'(?m)^ +\{ "TextFont",.*\},$', layouts_t)[0].strip().rstrip(',')
    sf_macro = re.search(r'(?ms)^#define SHADOW_FIELD_TYPE\b.*?(?=\n\n)', layouts_t)[0]

    defs = [
        sf_macro,
        'static const struct M68KFieldMap shadow_fields_GfxBase[] = {',
        *gb_rows,
        '    { 0, 0, SF_END, 0, 0, NULL }',
        '};',
        'static const struct M68KFieldMap shadow_fields_TextFont[] = {',
        *tf_rows,
        '    { 0, 0, SF_END, 0, 0, NULL }',
        '};',
        'static const struct M68KStructLayout shadow_gen_layouts[] = {',
        '    ' + gb_desc + ',',
        '    ' + tf_desc + ',',
        '    { NULL, 0, 0, NULL }',
        '};',
    ]

    for path, name in (
        (intern, 'm68k_to_host_or_shadow'),
        (thunks, 'shadow_register'),
        (thunks, 'shadow_lookup'),
        (thunks, 'shadow_remove'),
        (shadow, 'sync_fields'),
        (shadow, 'm68k_font_name'),
        (shadow, 'm68k_textfont_extras'),
        (shadow, 'shadow_create'),
        (shadow, 'shadow_sync'),
        (shadow, 'shadow_find_layout'),
        (shadow, 'shadow_create_by_name'),
    ):
        fn = extract_function(path, name)
        if fn is None:
            raise ValueError('%s: %s not found' % (path, name))
        defs.append(fn)

    pub_fn = extract_function(thunks, 'm68k_publish_gfxbase')
    cln_fn = extract_function(thunks, 'm68k_gfxbase_cleanup')
    if pub_fn:
        defs.append(pub_fn)
        defs.append('#define HAS_PUBLISH_GFXBASE 1')
    else:
        defs.append('#define HAS_PUBLISH_GFXBASE 0')
    if cln_fn:
        defs.append(cln_fn)
        defs.append('#define HAS_GFXBASE_CLEANUP 1')
    else:
        defs.append('#define HAS_GFXBASE_CLEANUP 0')

    defs.append(extract_function(memory, 'setup_base'))
    setup_fn = extract_function(memory, 'M68KEmu_SetupLibBase')
    if setup_fn is None:
        raise ValueError('%s: M68KEmu_SetupLibBase not found' % memory)
    defs.append(setup_fn)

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
        exe = output / 'test_gfxbase_defaultfont'
        cmd = shlex.split(args.cc) + [
            '-std=c99', '-Wall', '-Wextra', '-Werror',
            '-Wno-unused-parameter', '-Wno-unused-function',
            '-O1', '-g', '-I' + str(output),
            str(Path(__file__).with_name('test_gfxbase_defaultfont.c')),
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
    with tempfile.TemporaryDirectory(prefix='m68kemu-gfxbase-defaultfont-') as path:
        return run_in(Path(path))


if __name__ == '__main__':
    sys.exit(main())
