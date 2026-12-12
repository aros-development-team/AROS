#!/usr/bin/env python3
"""Host regression test for m68kemu OpenLibrary path lookup."""
# Copyright (C) 2026, The AROS Development Team. All rights reserved.
#
# Extracts OpenLibrary and disk loader functions verbatim from rom/m68kemu.
# Tests projected native names and virtual-DOS search paths on the host.
import argparse
import importlib.util
import os
from pathlib import Path
import re
import shlex
import subprocess  # nosec B404 - developer explicitly selects compiler
import tempfile


def prepare(args, output):
    here = Path(__file__).resolve().parent
    spec = importlib.util.spec_from_file_location('openlibrary_test_functions',
                                                here / 'run_openlibrary_versions.py')
    helper = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(helper)
    bridge = args.source_root / 'rom/m68kemu'
    output.mkdir(parents=True, exist_ok=True)
    library = (bridge / 'm68kemu_m68klib.c').read_text()
    memory = (bridge / 'm68kemu_memory.c').read_text()
    thunks = (bridge / 'm68kemu_thunks.c').read_text()
    intern = (bridge / 'm68kemu_intern.h').read_text()
    functions = [helper.extract_function(memory, name, 'm68kemu_memory.c')
                 for name in ('M68KEmu_ImageHunk', 'M68KEmu_FreeImage')
                 if re.search(r'\b' + name + r'\s*\(', memory)]
    functions += [helper.extract_function(library, name, 'm68kemu_m68klib.c')
                  for name in ('m68k_init_struct', 'm68k_count_vectors', 'm68k_put_vectors',
                               'm68k_library_abandon', 'm68k_library_capacity', 'm68k_library_has_room', 'm68k_library_ensure_room',
                               'm68k_library_base_valid', 'm68k_reopen_alloc', 'm68k_reopen_write',
                               'm68k_library_find_base', 'm68k_library_record', 'm68k_library_manual',
                               'M68KEmu_LoadM68KLibrary', 'M68KEmu_AddLibrary')
                  if re.search(r'\b' + name + r'\s*\(', library)]
    (output / 'library_loading.inc').write_text('\n'.join(functions))

    functions = [helper.extract_function(memory, 'M68KEmu_FindLibBase', 'm68kemu_memory.c')]
    functions += [helper.extract_function(thunks, name) for name in (
        'm68k_lib_vectors', 'M68KEmu_OpenLibrary', 'open_library', 'thunk_exec_OpenLibrary')]
    (output / 'open_library.inc').write_text('\n'.join(functions))

    fixture = (here / 'test_library_search_paths.cpp').read_text()
    required = set(re.findall(r'\bM68K_[A-Z0-9_]+\b', library + fixture))
    required.add('M68KEMU_MAX_LVO')
    headers = (bridge / 'm68kemu_offsets.h').read_text() + '\n' + intern
    definitions = {m[1]: m[0] for m in re.finditer(
        r'^#define\s+(M68K_\w+|M68KEMU_MAX_LVO)\s+[^\n]+', headers, re.M)}
    pending = list(required)
    while pending:
        name = pending.pop()
        if name not in definitions:
            raise ValueError('Missing production constant: ' + name)
        for dependency in re.findall(r'\bM68K_[A-Z0-9_]+\b', definitions[name]):
            if dependency not in required:
                required.add(dependency)
                pending.append(dependency)
    (output / 'library_constants.inc').write_text(
        '\n'.join(definitions[name] for name in sorted(required)) + '\n')

    helper.extract_library_records(intern, output)
    names = ['m68k_in_mem', 'm68k_read16', 'm68k_read32']
    if re.search(r'^static inline BOOL m68k_write_allowed\s*\(', intern, re.M):
        names.append('m68k_write_allowed')
    names += ['m68k_write16', 'm68k_write32']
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
        '-Wno-unused-parameter', '-g', '-O1', '-I' + str(output),
        str(here / 'test_library_search_paths.cpp'),
        '-o', str(output / 'test_library_search_paths')] + sanitizer
    subprocess.run(command, check=True)  # nosec B603 - developer-selected compiler argv
    env = os.environ.copy()
    env.setdefault('ASAN_OPTIONS', 'detect_leaks=0')
    subprocess.run([str(output / 'test_library_search_paths')], check=True, env=env)  # nosec B603


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--source-root', type=Path, default=Path(__file__).resolve().parents[5])
    parser.add_argument('--build-dir', type=Path)
    parser.add_argument('--cxx', default=os.environ.get('CXX', 'c++'))
    parser.add_argument('--sanitize', action='store_true')
    parser.add_argument('--prepare-only', action='store_true')
    args = parser.parse_args()
    if args.build_dir:
        run(args, args.build_dir.resolve())
    else:
        with tempfile.TemporaryDirectory(prefix='m68kemu-search-paths-') as path:
            run(args, Path(path))


if __name__ == '__main__':
    main()
