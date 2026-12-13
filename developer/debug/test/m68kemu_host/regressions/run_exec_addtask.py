#!/usr/bin/env python3
"""Exercise the actual Exec AddTask bridge with a recording host fixture."""
# Copyright (C) 2026, The AROS Development Team. All rights reserved.

import argparse
import os
from pathlib import Path
import re
import shlex
import shutil
import subprocess  # nosec B404 - the developer selects the compiler
import tempfile

from run_child_projection import extract_function, extract_struct


def constants_source(header, rom, native, moira):
    headers = (header, rom / 'm68kemu_chipset.h', native / 'exec/nodes.h',
               native / 'exec/memory.h', native / 'dos/dostags.h',
               native / 'utility/tagitem.h', moira)
    text = '\n'.join(path.read_text(encoding='latin1') for path in headers)
    names = ('M68KEMU_HANDLE_BASE', 'M68KEMU_MAX_SHADOWS', 'M68KEMU_MAX_TASKS',
             'M68KEMU_CHILD_STACK_RESERVE', 'M68KEMU_VECTORS_SIZE', 'M68KEMU_FAULT_STUB',
             'M68KEMU_CIA_BASE', 'M68KEMU_CIA_END', 'M68KEMU_CUSTOM_BASE',
             'M68KEMU_CUSTOM_END', 'M68KEMU_ROM_BASE', 'M68KEMU_ROM_END',
             'M68KEMU_ROM_SIZE', 'SIGB_M68KEMU', 'SIGF_M68KEMU', 'MEMF_ANY', 'MEMB_CLEAR', 'MEMF_CLEAR',
             'NT_TASK', 'NT_PROCESS', 'NP_Dummy', 'NP_Entry', 'NP_Priority',
             'NP_Name', 'NP_UserData', 'NP_StackSize', 'TAG_DONE', 'TAG_USER',
             'NEST_SENTINEL')
    macros = []
    for name in names:
        found = re.findall(r'^[ \t]*#define\s+' + name + r'\s+([^\n]+)', text, re.M)
        if len(found) != 1:
            raise ValueError(f'Expected one definition of {name}')
        macros.append(f'#define {name} ' + found[0].split('/*')[0].rstrip())
    return '\n'.join(macros) + '\n'


def write_dispatch_tables(output, thunk_parts, manual_rows, gen_rows):
    thunk_parts.append('struct ExecDispatchRow { ULONG lvo; IPTR (*thunk)(struct M68KEmuContext *, void *); };\n')
    thunk_parts.append('static const ExecDispatchRow exec_manual_dispatch[] = {\n' +
                       ''.join(f'    {{ {lvo}, {fn} }},\n' for lvo, fn in manual_rows) +
                       '    { 0, nullptr }\n};\n')
    thunk_parts.append('static const ExecDispatchRow exec_gen_dispatch[] = {\n' +
                       ''.join(f'    {{ {lvo}, {fn} }},\n' for lvo, fn in gen_rows) +
                       '    { 0, nullptr }\n};\n')
    thunk_parts.append('''static IPTR dispatch_exec_lvo(struct M68KEmuContext *ctx, void *cpu, ULONG lvo)
{
    for (const auto &row : exec_manual_dispatch)
        if (row.lvo == lvo && row.thunk)
            return row.thunk(ctx, cpu);
    for (const auto &row : exec_gen_dispatch)
        if (row.lvo == lvo && row.thunk)
            return row.thunk(ctx, cpu);
    return 0;
}
''')
    sig_manual_count = sum(1 for lvo, _ in manual_rows if lvo == 324)
    thunk_parts.append(f'#define EXEC_SIGNAL_MANUAL_ENTRIES {sig_manual_count}\n')
    (output / 'thunks.inc').write_text(''.join(thunk_parts))


def write_exec_thunks(output, thunks, generated, implemented):
    def table_entries(path, table):
        body = path.read_text().split(f'const struct M68KThunkEntry {table}[] = {{', 1)[1].split('};', 1)[0]
        return [(int(lvo), name) for lvo, name in re.findall(r'\{\s*(\d+)\s*,\s*(\w+)\s*\}', body)]

    exec_manual = table_entries(thunks, 'm68kemu_thunks_exec')
    watched_lvos = (282, 288, 294, 300, 324, 342, 348)
    manual_rows = [(lvo, fn) for lvo, fn in exec_manual if lvo in watched_lvos]
    gen_rows = []

    # thunk_exec_FindTask is already emitted in lookup.inc.
    names = ('thunk_exec_AddTask_m', 'thunk_exec_RemTask_m', 'thunk_exec_Signal',
             'm68k_trapalloc_addr', 'm68k_trapalloc_field',
             'thunk_exec_AllocTrap_m', 'thunk_exec_FreeTrap_m')
    if implemented:
        names = ('m68k_native_task', 'thunk_exec_SetTaskPri_m', *names)
    thunk_parts = [extract_function(thunks, name) for name in names]
    if not implemented:
        exec_gen = table_entries(generated, 'm68kemu_thunks_exec_gen')
        gen_rows = [(lvo, fn) for lvo, fn in exec_gen if lvo == 300]
        thunk_parts.append(extract_function(generated, 'thunk_exec_SetTaskPri'))
    write_dispatch_tables(output, thunk_parts, manual_rows, gen_rows)


def write_task_runner(output, tasks, implemented):
    if not implemented:
        (output / 'task.inc').write_text('')
        return
    records = extract_struct(tasks, 'M68KExecTask')
    records += extract_struct(tasks, 'M68KExecMemSpan')
    names = ('m68k_forget_entry', 'm68k_process_forget',
             'exec_mementry_push', 'exec_task_free_mementry',
             'exec_task_entry', 'exec_task_ram', 'm68k_exec_AddTask')
    body = ''.join(extract_function(tasks, name) for name in names)
    (output / 'task.inc').write_text(records + body)


def prepare(root, output):
    output.mkdir(parents=True)
    rom = root / 'rom/m68kemu'
    header, offsets = rom / 'm68kemu_intern.h', rom / 'm68kemu_offsets.h'
    thunks, generated = rom / 'm68kemu_thunks.c', rom / 'm68kemu_thunks_gen.c'
    tasks, shadow = rom / 'm68kemu_tasks.c', rom / 'm68kemu_shadow.c'
    moira = rom / 'm68kemu_moira.cpp'
    native = root / 'compiler/include'

    def functions(filename, *groups):
        (output / filename).write_text(''.join(
            extract_function(path, name) for path, names in groups for name in names))

    macros = constants_source(header, rom, native, moira)
    implemented = 'm68k_exec_AddTask(ctx,' in thunks.read_text()
    access = ['m68k_to_host_or_shadow', 'm68k_in_mem', 'm68k_read16', 'm68k_read32',
              'm68k_write_allowed', 'm68k_write16', 'm68k_write32']
    if implemented:
        access.append('m68k_is_exec_task')
    else:
        macros += ('#define M68K_SIZEOF_TASK 92\n'
                   '#define M68K_TASK_TYPE 8\n'
                   '#define M68K_TASK_PRI 9\n'
                   '#define M68K_TASK_NAME 10\n')
    (output / 'constants.inc').write_text(macros)
    shutil.copyfile(offsets, output / offsets.name)
    functions('accessors.inc', (header, access))
    functions('registry.inc', (thunks, ('shadow_register', 'shadow_lookup', 'shadow_remove')))
    functions('lifetime.inc', (tasks, ('m68k_context_hold', 'm68k_context_release',
                                      'm68k_program_stop', 'm68k_gil_publish_task',
                                      'm68k_task_shadow', 'gil_switch_task',
                                      'm68k_ts_drop')))
    functions('lookup.inc',
              (shadow, ('m68k_task_stack', 'm68k_process_streams', 'm68k_process_stream_selected',
                        'm68k_process_curdir', 'm68k_process_curdir_selected')),
              (thunks, ('m68k_process_of', 'thunk_exec_FindTask',
                        'm68k_argument_field', 'm68k_argument_string',
                        'thunk_dos_SetArgStr_m', 'thunk_dos_SelectOutput_m')),
              (tasks, ('m68k_dos_Cli',)))
    # Before AddTask had a runner, the real thunk returns zero. Keep that
    # source runnable so that the positive cases fail on their assertions.
    cpu = ('gil_poll_due', 'task_start', 'run_task', 'M68KEmu_RunExecTask') if implemented else ()
    functions('cpu.inc', (moira, (*cpu, 'M68KEmu_StopCpu')))
    write_task_runner(output, tasks, implemented)
    write_exec_thunks(output, thunks, generated, implemented)


def run(args, output):
    prepare(args.source_root, output)
    if args.prepare_only:
        return 0
    binary = output / 'test_exec_addtask'
    fixture = Path(__file__).resolve()
    command = shlex.split(args.cxx) + [
        '-std=c++17', '-Wall', '-Wextra', '-Werror', '-Wno-unused-function',
        '-Wno-unused-parameter', '-g', '-O1', '-I' + str(output),
        '-I' + str(fixture.parents[1] / 'stubs'),
        str(fixture.with_name('test_exec_addtask.cpp')), '-o', str(binary)]
    if args.sanitize:
        command += ['-fsanitize=address,undefined', '-fno-sanitize-recover=all',
                    '-fno-omit-frame-pointer']
    subprocess.run(command, check=True)  # nosec B603 - explicit compiler argument list
    return subprocess.run([str(binary)]).returncode  # nosec B603


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--source-root', type=Path, default=Path(__file__).resolve().parents[5])
    parser.add_argument('--build-dir', type=Path)
    parser.add_argument('--cxx', default=os.environ.get('CXX', 'c++'))
    parser.add_argument('--sanitize', action='store_true')
    parser.add_argument('--prepare-only', action='store_true')
    args = parser.parse_args()
    if args.build_dir:
        return run(args, args.build_dir.resolve())
    if args.prepare_only:
        parser.error('--prepare-only requires --build-dir')
    with tempfile.TemporaryDirectory(prefix='m68kemu-exec-addtask-') as name:
        return run(args, Path(name) / 'case')


if __name__ == '__main__':
    raise SystemExit(main())
