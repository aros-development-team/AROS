#!/usr/bin/env python3
"""locale.library FormatString() from 68k code: the bridge's thunk against a native stand-in."""
# Copyright (C) 2026, The AROS Development Team. All rights reserved.
#
# The thunk, the template reader it uses, the character-hook block it shares
# with FormatDate() and the generated FormatString() thunk come verbatim from
# m68kemu_thunks.c and m68kemu_thunks_gen.c. The call is dispatched as the
# bridge does: the manual table of locale.library first, then the generated
# one. On a tree without the manual thunk the generated one runs, hands the
# program's 68k Hook to the native call, and the fixture fails.
import argparse
import os
import re
import subprocess  # nosec B404 - the developer selects the compiler
import sys
import tempfile
from pathlib import Path


def extract_function(source, signature, filename, required=True):
    """
    Return the definition that starts with `signature` at the start of a line, up to its closing brace.

    A prototype is skipped. Braces are counted plainly: none of the extracted
    functions has a brace in a string, a character constant or a comment.
    """
    for m in re.finditer(r'^' + re.escape(signature), source, re.M):
        brace, semi = source.find('{', m.end()), source.find(';', m.end())
        if brace < 0 or 0 <= semi < brace:
            continue
        depth = 0
        for i in range(brace, len(source)):
            if source[i] == '{':
                depth += 1
            elif source[i] == '}':
                depth -= 1
                if depth == 0:
                    return source[m.start():i + 1] + '\n'
    if required:
        raise SystemExit('%s: no definition of %r' % (filename, signature))
    return None


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--source-root', type=Path, default=Path(__file__).resolve().parents[5])
    parser.add_argument('--build-dir', type=Path)
    parser.add_argument('--cc', default=os.environ.get('CC', 'cc'))
    parser.add_argument('--sanitize', action='store_true')
    args = parser.parse_args()
    man = (args.source_root / 'rom/m68kemu/m68kemu_thunks.c').read_text(encoding='latin-1')
    gen = (args.source_root / 'rom/m68kemu/m68kemu_thunks_gen.c').read_text(encoding='latin-1')
    manual = extract_function(man, 'static IPTR thunk_locale_FormatString_m(', 'm68kemu_thunks.c', required=False)
    emit = extract_function(man, 'static void pch_emit(', 'm68kemu_thunks.c')
    a = man.index('#define PCH_DATA')
    block = man[a:man.index(emit) + len(emit)]            # the defines, struct pch_collect, pch_collect_func, pch_stub, pch_emit
    t = re.search(r'const struct M68KThunkEntry m68kemu_thunks_locale_manual\[\] = \{(.*?)\};', man, re.S)
    count = re.search(r'const ULONG m68kemu_thunks_locale_manual_count = (\d+);', man)
    if not t or not count:
        raise SystemExit('m68kemu_thunks.c: no manual table of locale.library')
    entries = re.findall(r'\{\s*(\d+)\s*,\s*(\w+)\s*\}', t.group(1))
    table = dict((int(lvo), name) for lvo, name in entries)
    if table.get(60) != 'thunk_locale_FormatDate_m':
        raise SystemExit('the manual table has no FormatDate entry: the fixture control is gone')
    if not re.search(r'\{\s*66\s*,\s*thunk_locale_FormatString\s*\}', gen):
        raise SystemExit('m68kemu_thunks_gen.c: no generated entry for FormatString')
    guards = []
    if manual:
        if table.get(66) != 'thunk_locale_FormatString_m':
            guards.append('the manual table does not route -66 to thunk_locale_FormatString_m')
        if int(count.group(1)) != len(entries):
            guards.append('the manual table count is %s for %d entries' % (count.group(1), len(entries)))
        if 'THUNK_PTR(3)' in manual or not re.search(r'FormatString\(loc, tmpl, \(RAWARG\)stream, &h\)', manual):
            guards.append('the manual thunk does not call native FormatString with its own collecting hook')
    parts = [
        # the RawDoFmt() stream helpers: only the generated thunk uses them
        extract_function(man, 'static IPTR *translate_fmt_args(', 'm68kemu_thunks.c'),
        extract_function(man, 'APTR m68k_to_native_fmt_stream(', 'm68kemu_thunks.c'),
        block,
        extract_function(man, 'static IPTR thunk_locale_FormatDate_m(', 'm68kemu_thunks.c'),
        extract_function(gen, 'static IPTR thunk_locale_FormatString(', 'm68kemu_thunks_gen.c'),
    ]
    rows = ['    { 60, thunk_locale_FormatDate_m },']
    if manual and table.get(66) == 'thunk_locale_FormatString_m':
        # the template reader and its definitions stand right before the thunk
        marker = '/* One argument position of a locale FormatString() template'
        if marker in man:
            parts.append(man[man.index(marker):man.index(manual)])
        parts.append(manual)
        rows.append('    { 66, thunk_locale_FormatString_m },')
    parts.append('static const struct M68KThunkEntry fixture_manual[] = {\n%s\n    { 0, 0 }\n};\n' % '\n'.join(rows))
    parts.append('static const struct M68KThunkEntry fixture_gen[] = {\n    { 66, thunk_locale_FormatString },\n    { 0, 0 }\n};\n')
    with tempfile.TemporaryDirectory() as tmp:
        out = args.build_dir or Path(tmp)
        out.mkdir(parents=True, exist_ok=True)
        (out / 'locale_formatstring_extracted.inc').write_text('\n'.join(parts), encoding='latin-1')
        exe = out / 'test_locale_formatstring'
        cmd = [args.cc, '-std=gnu11', '-Wall', '-Wextra', '-Werror', '-Wno-unused-function', '-Wno-unused-parameter',
               '-Wno-missing-field-initializers', '-Wno-cast-function-type',   # the hook cast is the AROS idiom: h_Entry = (HOOKFUNC)func
               '-g', '-O1', '-I' + str(out),
               str(Path(__file__).with_name('test_locale_formatstring.c')), '-o', str(exe)]
        if args.sanitize:
            cmd += ['-fsanitize=address,undefined', '-fno-sanitize-recover=all']
        subprocess.run(cmd, check=True)  # nosec B603 - an argument list of the selected compiler
        rc = subprocess.run([str(exe)]).returncode  # nosec B603 - the fixture built above
    for g in guards:
        print('FAIL source guard: ' + g)
    print('source guards: %s' % ('%d failed' % len(guards) if guards else ('PASS' if manual else 'not applicable (candidate absent)')))
    return 1 if rc or guards else 0


if __name__ == '__main__':
    sys.exit(main())
