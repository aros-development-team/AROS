#!/usr/bin/env python3
"""Compile the actual ExecBase/Task trap-alloc shadows and AllocTrap/FreeTrap thunks."""
# Copyright (C) 2026, The AROS Development Team. All rights reserved.
# No native SDK, CPU backend or application binary is needed.
import argparse
import hashlib
import json
import os
from pathlib import Path
import re
import shlex
import subprocess  # nosec B404 - this developer test runs a selected compiler
import tempfile

from run_process_streams import task_trap_constants


def extract_function(path, name):
    source = path.read_text()
    masked = re.sub(
        r'//[^\n]*|/\*[\s\S]*?\*/|"(?:\\.|[^"\\])*"|\'(?:\\.|[^\'\\])*\'',
        lambda match: ''.join('\n' if c == '\n' else ' ' for c in match[0]),
        source,
    )
    match = re.search(
        r'(?m)^(?=\S)[^\n;{}]*\b' + re.escape(name) +
        r'\s*\([^;{}]*\)[^;{}]*\{', masked)
    if not match:
        raise ValueError(f'{path}: definition of {name} not found')
    end = masked.index('{', match.start()) + 1
    depth = 1
    while depth:
        depth += (masked[end] == '{') - (masked[end] == '}')
        end += 1
    line = source[:match.start()].count('\n') + 1
    return f'#line {line} "{path.name}"\n' + source[match.start():end] + '\n'


def extract_layout_rows(layouts_text, struct_name):
    table = re.search(
        rf'static const struct M68KFieldMap shadow_fields_{re.escape(struct_name)}\[\] = \{{\n(.*?)\n\}};',
        layouts_text, re.S)
    if not table:
        raise ValueError(f'm68kemu_shadow_layouts.h: {struct_name} table not found')
    rows = re.findall(
        rf'^    SHADOW_FIELD\(\s*(\d+), ([124]), {re.escape(struct_name)}, [\w.]+\),$',
        table[1], re.M)
    if not rows or len(rows) + 1 != len(table[1].splitlines()):
        raise ValueError(f'm68kemu_shadow_layouts.h: unexpected row in {struct_name}')
    return rows


def trap_thunks(thunks, generated, tasks, offsets):
    thunks_text = thunks.read_text()
    exec_table = thunks_text.split(
        'const struct M68KThunkEntry m68kemu_thunks_exec[] = {', 1)[1].split('};', 1)[0]
    selected = {lvo: re.findall(r'\{\s*' + str(lvo) + r',\s*(\w+)\s*\}', exec_table)
                for lvo in (342, 348)}
    assert all(len(v) <= 1 for v in selected.values()), selected
    use_master_trap_thunks = not any(selected.values())
    if not use_master_trap_thunks:
        assert selected == {342: ['thunk_exec_AllocTrap_m'], 348: ['thunk_exec_FreeTrap_m']}, selected
        trap_constants = task_trap_constants(offsets.read_text(), (
            'M68K_TC_TRAPALLOC', 'M68K_TC_TRAPABLE', 'M68K_TC_TRAPDATA',
            'M68K_TC_TRAPCODE', 'M68K_TC_USERDATA', 'M68K_DEFAULT_TRAPALLOC',
            'M68K_EXECBASE_TASKTRAPCODE', 'M68K_EXECBASE_TASKTRAPALLOC',
        ))
        api_body = (extract_function(tasks, 'm68k_task_shadow') +
                    extract_function(thunks, 'm68k_trapalloc_addr'))
        api_body += ''.join(extract_function(thunks, name) for name in (
            'm68k_trapalloc_field', 'thunk_exec_AllocTrap_m', 'thunk_exec_FreeTrap_m'))
        api_names = ['thunk_exec_AllocTrap_m', 'thunk_exec_FreeTrap_m']
    else:
        trap_constants = [
            '#define M68K_TC_TRAPALLOC 34',
            '#define M68K_TC_TRAPABLE 36',
            '#define M68K_TC_TRAPDATA 46',
            '#define M68K_TC_TRAPCODE 50',
            '#define M68K_TC_USERDATA 88',
            '#define M68K_DEFAULT_TRAPALLOC 0x8000',
            '#define M68K_EXECBASE_TASKTRAPCODE 304',
            '#define M68K_EXECBASE_TASKTRAPALLOC 320',
        ]
        gen_text = generated.read_text()
        assert re.search(r'\{\s*342,\s*thunk_exec_AllocTrap\s*\}', gen_text)
        assert re.search(r'\{\s*348,\s*thunk_exec_FreeTrap\s*\}', gen_text)
        api_body = ''.join(extract_function(generated, name) for name in (
            'thunk_exec_AllocTrap', 'thunk_exec_FreeTrap'))
        api_names = ['thunk_exec_AllocTrap', 'thunk_exec_FreeTrap']

    return api_body, api_names, trap_constants


def fixture_constants(header, offsets, nodes):
    text = '\n'.join((header.read_text(), offsets.read_text(),
                      nodes.read_text(encoding='latin1')))
    names = (
        'M68KEMU_MAX_SHADOWS', 'M68KEMU_FAULT_STUB', 'M68K_SIZEOF_PROCESS', 'M68K_SIZEOF_CLI',
        'M68K_PR_CLI', 'M68K_CLI_DEFAULTSTACK', 'M68K_CLI_MODULE',
        'M68K_CLI_COMMANDNAME', 'M68K_PR_WINDOWPTR', 'M68K_PR_ARGUMENTS',
        'M68K_PR_MSGPORT', 'M68K_EXECBASE_THISTASK', 'M68K_EXECBASE_ATTNFLAGS',
        'M68K_ATTNFLAGS_040FPU', 'NT_PROCESS',
    )
    constants = []
    for name in names:
        found = re.findall(r'^[ \t]*#define\s+' + re.escape(name) + r'\s+([^\n]+)', text, re.M)
        assert len(found) == 1, (name, found)
        constants.append('#define ' + name + ' ' + found[0].split('/*')[0].rstrip())

    return constants


def prepare(source, output):
    assert not output.exists(), 'Use a fresh build directory'
    output.mkdir(parents=True)

    def path(name):
        return source / 'rom/m68kemu' / name
    header = path('m68kemu_intern.h')
    offsets = path('m68kemu_offsets.h')
    shadow = path('m68kemu_shadow.c')
    thunks = path('m68kemu_thunks.c')
    generated = path('m68kemu_thunks_gen.c')
    tasks = path('m68kemu_tasks.c')
    layouts = path('m68kemu_shadow_layouts.h')
    bridge = path('m68kemu_moira.cpp')
    nodes = source / 'compiler/include/exec/nodes.h'

    constants = fixture_constants(header, offsets, nodes)

    layouts_text = layouts.read_text()
    exec_rows = extract_layout_rows(layouts_text, 'ExecBase')
    task_rows = extract_layout_rows(layouts_text, 'Task')
    proc_rows = extract_layout_rows(layouts_text, 'Process')
    (output / 'execbase-rows.inc').write_text(''.join('    {%s, %s},\n' % row for row in exec_rows))
    (output / 'task-rows.inc').write_text(''.join('    {%s, %s},\n' % row for row in task_rows))
    (output / 'process-rows.inc').write_text(''.join('    {%s, %s},\n' % row for row in proc_rows))

    api_body, api_names, trap_constants = trap_thunks(thunks, generated, tasks, offsets)

    # Verify manual thunks precede generated thunks in dispatch.
    dispatch = bridge.read_text()
    first = dispatch.index('for (ULONG j = 0; j < lib->num_thunks; j++)')
    second = dispatch.index('for (ULONG j = 0; j < lib->num_gen_thunks; j++)')
    assert first < second and 'return;' in dispatch[first:second]

    constants += trap_constants + [
        '#define API_ALLOC_TRAP ' + api_names[0],
        '#define API_FREE_TRAP ' + api_names[1],
    ]
    (output / 'constants.inc').write_text('\n'.join(constants) + '\n')
    (output / 'api.inc').write_text(api_body)
    (output / 'accessors.inc').write_text('\n'.join(
        extract_function(header, name) for name in (
            'm68k_in_mem', 'm68k_read16', 'm68k_read32',
            'm68k_write_allowed', 'm68k_write16', 'm68k_write32')))
    (output / 'process.inc').write_text('\n'.join(
        extract_function(thunks, name) for name in (
            'shadow_register', 'shadow_lookup', 'shadow_remove', 'm68k_process_of')))
    (output / 'shadow_create.inc').write_text(extract_function(shadow, 'shadow_create'))

    shadow_text = shadow.read_text()
    fn_start = shadow_text.index('ULONG shadow_init_execbase(')
    start = shadow_text.index('    const struct M68KStructLayout *layout = shadow_find_layout("ExecBase");', fn_start)
    end = shadow_text.index('    /* Library node fields */', start)
    (output / 'initial.inc').write_text(
        'static ULONG initial_execbase_and_proc(struct M68KEmuContext *ctx, ULONG m68k_base, void *native_sysbase)\n{\n'
        + shadow_text[start:end] + '    return m68k_base;\n}\n')

    def sha(p):
        return hashlib.sha256(p.read_bytes()).hexdigest()
    record = dict(
        source_inputs={str(p): sha(p) for p in (
            header, offsets, shadow, thunks, generated, tasks, layouts, bridge, nodes)},
        selected_functions=api_names,
        execbase_layout_rows=len(exec_rows),
        task_layout_rows=len(task_rows),
        process_layout_rows=len(proc_rows),
        generated={p.name: sha(p) for p in output.glob('*.inc')},
    )
    (output / 'source-record.local.json').write_text(json.dumps(record, indent=2) + '\n')


def run(args, output):
    prepare(args.source_root.resolve(), output)
    if args.prepare_only:
        return 0
    command = shlex.split(args.cc) + [
        '-std=c99', '-Wall', '-Wextra', '-Werror', '-Wno-unused-function',
        '-O1', '-g', '-I' + str(output),
        str(Path(__file__).with_name('test_trapalloc.c')),
        '-o', str(output / 'test_trapalloc'),
    ]
    if args.sanitize:
        command += ['-fsanitize=address,undefined', '-fno-sanitize-recover=all',
                    '-fno-omit-frame-pointer']
    subprocess.run(command, check=True)  # nosec B603
    env = os.environ.copy()
    env.setdefault('ASAN_OPTIONS', 'detect_leaks=0')
    return subprocess.run([str(output / 'test_trapalloc')], env=env).returncode  # nosec B603


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--source-root', type=Path,
                        default=Path(__file__).resolve().parents[5])
    parser.add_argument('--build-dir', type=Path)
    parser.add_argument('--cc', default=os.environ.get('CC', 'cc'))
    parser.add_argument('--sanitize', action='store_true')
    parser.add_argument('--prepare-only', action='store_true')
    args = parser.parse_args()
    if args.prepare_only and args.build_dir is None:
        parser.error('--prepare-only requires --build-dir')
    if args.build_dir:
        return run(args, args.build_dir.resolve())
    with tempfile.TemporaryDirectory(prefix='m68kemu-trapalloc-') as name:
        return run(args, Path(name) / 'case')


if __name__ == '__main__':
    raise SystemExit(main())
