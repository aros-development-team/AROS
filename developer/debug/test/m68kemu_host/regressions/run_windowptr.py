#!/usr/bin/env python3
# Copyright (C) 2026, The AROS Development Team. All rights reserved.
# Author: Michele Dipace (@kaffeine1)
"""Build the requester Window pointer regression from the selected source tree."""

import argparse
import os
from pathlib import Path
import re
import shlex
import shutil
import subprocess  # nosec B404 - the developer selects the compiler
import tempfile

from run_child_projection import extract_function


def prepare(source, output):
    output.mkdir(parents=True)
    emu = source / 'rom/m68kemu'
    include = source / 'compiler/include'
    header = emu / 'm68kemu_intern.h'
    thunks = emu / 'm68kemu_thunks.c'
    tasks = emu / 'm68kemu_tasks.c'
    shadow = emu / 'm68kemu_shadow.c'

    def write_functions(filename, path, names):
        (output / filename).write_text(''.join(extract_function(path, name) for name in names))

    # Keep whole values and discard comments that can span multiple lines.
    constants = []
    for path, pattern in (
        (header, r'M68KEMU_MAX_SHADOWS|M68KEMU_HANDLE_BASE'),
        (include / 'dos/dostags.h', r'NP_\w+|GSLI_Dummy|GSLI_68KHUNK'),
        (include / 'utility/tagitem.h', r'TAG_DONE|TAG_IGNORE|TAG_MORE|TAG_SKIP|TAG_USER'),
        (include / 'exec/nodes.h', r'NT_PROCESS'),
        (include / 'exec/memory.h', r'MEMF_ANY|MEMB_CLEAR|MEMF_CLEAR'),
    ):
        for line in re.findall(rf'^[ \t]*#define[ \t]+(?:{pattern})[ \t]+[^\n]+',
                               path.read_text(encoding='latin1'), re.M):
            constants.append(line.split('/*', 1)[0].strip())

    fault_stub = re.search(r'(?m)^[ \t]*#define[ \t]+M68KEMU_FAULT_STUB[ \t]+[^\n]+',
                           header.read_text(encoding='latin1'))[0]
    constants.append(fault_stub.split('/*', 1)[0].strip())

    layouts = (emu / 'm68kemu_shadow_layouts.h').read_text()
    for name in ('Task', 'MsgPort', 'Window'):
        layout = re.search(rf'\{{\s*"{name}",\s*\d+,\s*(\d+),', layouts)
        if not layout:
            raise ValueError(f'Missing {name} shadow layout')
        constants.append(f'#define TYPE_{name.upper()} {layout[1]}')

    def selected(library, lvo):
        table = thunks.read_text().split(f'm68kemu_thunks_{library}[] = {{', 1)[1].split('};', 1)[0]
        entries = re.findall(rf'\{{\s*{lvo},\s*(\w+)\s*\}}', table)
        if len(entries) != 1:
            raise ValueError(f'Expected one {library} entry for LVO -{lvo}')
        return entries[0]

    create = selected('dos', 498)
    find = selected('exec', 294)
    constants += [f'#define API_CREATE_NEW_PROC {create}', f'#define API_FIND_TASK {find}']
    constants.append(f'#define HAVE_FH_IN {int("m68k_fh_in(" in tasks.read_text())}')
    (output / 'constants.inc').write_text('\n'.join(constants) + '\n')
    shutil.copyfile(emu / 'm68kemu_offsets.h', output / 'm68kemu_offsets.h')

    startup = extract_function(emu / 'm68kemu_run.c', 'setup_and_execute')
    dispatch = (emu / 'm68kemu_moira.cpp').read_text()
    sync = dispatch.index('m68k_sync_windowptr(ctx);')
    manual = dispatch.index('for (ULONG j = 0; j < lib->num_thunks; j++)', sync)
    generated = dispatch.index('for (ULONG j = 0; j < lib->num_gen_thunks; j++)', manual)
    if not all(re.search(rf'm68kemu_thunks_{lib},\s*m68kemu_thunks_{lib}_count,', startup)
               for lib in ('dos', 'exec')) or 'return;' not in dispatch[manual:generated]:
        raise ValueError('Startup or thunk precedence changed')

    write_functions('accessors.inc', header,
                    ('m68k_in_mem', 'm68k_read32', 'm68k_write_allowed', 'm68k_write16', 'm68k_write32'))
    write_functions('registry.inc', thunks, ('shadow_register', 'shadow_lookup', 'shadow_remove'))
    write_functions('process.inc', thunks, ('m68k_process_of', find))
    write_functions('tags.inc', emu / 'm68kemu_tags.c', ('item_ok', 'next_item', 'm68k_next_tag'))
    write_functions('create.inc', tasks,
                    ('proc_name', 'm68k_forget_entry', 'm68k_process_forget',
                     'm68k_native_process_forget', 'create_proc', create))

    # The base has neither Window translation helper. Use whatever the
    # examined revision calls, and let the C checks detect behavioral gaps.
    helpers = ('is_window_shadow', 'm68k_windowptr_in', 'm68k_process_windowptr')
    shadow_text = shadow.read_text()
    write_functions('windowptr.inc', shadow,
                    tuple(name for name in helpers if re.search(rf'^\w[^\n]*\b{name}\(', shadow_text, re.M))
                    + ('m68k_sync_windowptr', 'm68k_restore_windowptr'))

    init = extract_function(shadow, 'shadow_init_execbase')
    start = init.index('    /* Override ThisTask')
    end = init.index('    /* Library node fields */', start)
    (output / 'initial.inc').write_text(
        'static void init_this_task(struct M68KEmuContext *ctx, ULONG m68k_base)\n{\n'
        + init[start:end] + '}\n')


def run(args, output):
    prepare(args.source_root, output)
    if args.prepare_only:
        return
    fixture = Path(__file__).resolve().parent
    binary = output / 'test_windowptr'
    command = shlex.split(args.cc) + [
        '-std=c99', '-Wall', '-Wextra', '-Werror', '-O1', '-g',
        '-I' + str(output), '-I' + str(fixture.parent / 'stubs'),
        str(fixture / 'test_windowptr.c'), '-o', str(binary)]
    if args.sanitize:
        command += ['-fsanitize=address,undefined', '-fno-sanitize-recover=all']
    subprocess.run(command, check=True)  # nosec B603 - explicit compiler argument list
    env = os.environ.copy()
    env.setdefault('ASAN_OPTIONS', 'detect_leaks=0')
    return subprocess.run([str(binary)], env=env).returncode  # nosec B603


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--source-root', type=Path, default=Path(__file__).resolve().parents[5])
    parser.add_argument('--build-dir', type=Path)
    parser.add_argument('--cc', default=os.environ.get('CC', 'cc'))
    parser.add_argument('--sanitize', action='store_true')
    parser.add_argument('--prepare-only', action='store_true', help='extract without compiling')
    args = parser.parse_args()
    if args.prepare_only and not args.build_dir:
        parser.error('--prepare-only requires --build-dir')
    if args.build_dir:
        return run(args, args.build_dir.resolve())
    with tempfile.TemporaryDirectory(prefix='m68kemu-windowptr-') as directory:
        return run(args, Path(directory) / 'build')


if __name__ == '__main__':
    raise SystemExit(main())
