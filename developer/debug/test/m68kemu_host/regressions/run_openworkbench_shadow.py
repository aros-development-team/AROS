#!/usr/bin/env python3
"""Check that OpenWorkBench() returns a 68k Screen shadow, not a raw pointer."""
# Copyright (C) 2026, The AROS Development Team. All rights reserved.
import argparse
import importlib.util
import os
from pathlib import Path
import re
import shlex
import subprocess  # nosec B404 - the developer selects a compiler
import sys
import tempfile


def masked(source):
    """Return source with comments and string literals blanked, keeping newlines."""
    return re.sub(
        r'//[^\n]*|/\*[\s\S]*?\*/|"(?:\\.|[^"\\])*"|\'(?:\\.|[^\'\\])*\'',
        lambda m: ''.join('\n' if c == '\n' else ' ' for c in m[0]),
        source)


def extract_function(path, name):
    """Extract a C function definition verbatim with a #line directive."""
    source = path.read_text(encoding='latin1')
    text = masked(source)
    match = re.search(r'(?m)^[^\n;{}]*\b' + re.escape(name) + r'\s*\([^;{}]*\)[^;{}]*\{', text)
    if not match:
        raise ValueError('%s: definition of %s not found' % (path, name))
    end = text.index('{', match.start()) + 1
    depth = 1
    while depth:
        depth += (text[end] == '{') - (text[end] == '}')
        end += 1
    line = source[:match.start()].count('\n') + 1
    return '#line %d "%s"\n%s\n' % (line, path.name, source[match.start():end])


def check_generator(root):
    """Verify m68kemu_thunkgen.py wraps OpenWorkBench() in a Screen shadow."""
    gen_path = root / 'rom/m68kemu/m68kemu_thunkgen.py'
    prev_dont_write = sys.dont_write_bytecode
    sys.dont_write_bytecode = True
    try:
        spec = importlib.util.spec_from_file_location('m68kemu_thunkgen', gen_path)
        mod = importlib.util.module_from_spec(spec)
        spec.loader.exec_module(mod)
    finally:
        sys.dont_write_bytecode = prev_dont_write

    failures = []
    for label, proto in (('without proto', None), ('with IPTR proto', ('IPTR', [])),
                         ('with ULONG proto', ('ULONG', []))):
        is_void, shadow_ret, bptr_ret, ptr_ret = mod.get_func_properties('OpenWorkBench', proto)
        if is_void or shadow_ret != 'Screen' or bptr_ret or ptr_ret:
            failures.append(
                'm68kemu_thunkgen.py: OpenWorkBench (%s) -> void=%r shadow=%r bptr=%r ptr=%r (expected Screen)'
                % (label, is_void, shadow_ret, bptr_ret, ptr_ret)
            )
    for f in failures:
        print('FAIL:', f)
    print('OpenWorkBench generator check: 3 checks, %d failures' % len(failures))
    return len(failures) == 0


def build_and_run(args, output):
    bridge = args.source_root / 'rom/m68kemu'
    header = bridge / 'm68kemu_intern.h'
    gen_c = bridge / 'm68kemu_thunks_gen.c'

    output.mkdir(parents=True, exist_ok=True)
    header_text = header.read_text(encoding='latin1')
    constants = []
    for name in ('M68KEMU_MAX_HANDLES', 'M68KEMU_HANDLE_BASE', 'M68KEMU_MAX_SHADOWS'):
        m = re.search(r'^\s*#define\s+' + name + r'\s+(\S+)', header_text, re.M)
        if not m:
            raise ValueError('%s: %s not found' % (header, name))
        constants.append('#define %s %s' % (name, m[1]))
    (output / 'constants.inc').write_text('\n'.join(constants) + '\n')

    (output / 'helpers.inc').write_text(
        extract_function(header, 'm68k_to_host_or_shadow')
    )
    (output / 'thunk.inc').write_text(
        extract_function(gen_c, 'thunk_intuition_OpenWorkBench')
    )

    if args.prepare_only:
        return True

    binary = output / 'test_openworkbench_shadow'
    command = shlex.split(args.cc) + [
        '-std=c99', '-Wall', '-Wextra', '-Werror', '-Wno-unused-function',
        '-Wno-unused-parameter', '-O1', '-g', '-I' + str(output),
        str(Path(__file__).with_name('test_openworkbench_shadow.c')),
        '-o', str(binary),
    ]
    if args.sanitize:
        command += ['-fsanitize=address,undefined', '-fno-sanitize-recover=all']
    subprocess.run(command, check=True)  # nosec B603 - explicit compiler argument list

    env = os.environ.copy()
    env.setdefault('ASAN_OPTIONS', 'detect_leaks=0')
    res = subprocess.run([str(binary)], env=env)  # nosec B603
    return res.returncode == 0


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

    gen_ok = check_generator(args.source_root)
    if args.build_dir:
        c_ok = build_and_run(args, args.build_dir.resolve())
    else:
        with tempfile.TemporaryDirectory(prefix='m68kemu-openworkbench-shadow-') as path:
            c_ok = build_and_run(args, Path(path))
    return 0 if (gen_ok and c_ok) else 1


if __name__ == '__main__':
    sys.exit(main())
