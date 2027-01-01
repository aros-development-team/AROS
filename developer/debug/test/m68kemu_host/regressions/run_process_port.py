#!/usr/bin/env python3
"""Compile the actual guest Process creation with a C fixture that reads the guest pr_MsgPort."""
# Copyright (C) 2026, The AROS Development Team. All rights reserved.
# Adapted from the initial Process argument and child projection runners.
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
    # A definition starts in the first column. A call inside a statement
    # that a brace follows, such as a condition, does not.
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


def extract_startup_block(moira):
    execute = extract_function(moira, 'M68KEmu_Execute')
    queue = execute.index('        m68k_wbstartup_queue(ctx);')
    start = execute.rindex('    if (ctx->running)\n', 0, queue)
    end = execute.index('\n\n', queue)
    return ('static void queue_at_entry(struct M68KEmuContext *ctx)\n{\n' +
            execute[start:end] + '\n}\n')


def prepare(source, output):
    assert not output.exists(), 'Use a fresh build directory'
    output.mkdir(parents=True)

    def path(name):
        return source / 'rom/m68kemu' / name
    header = path('m68kemu_intern.h')
    offsets = path('m68kemu_offsets.h')
    shadow = path('m68kemu_shadow.c')
    thunks = path('m68kemu_thunks.c')
    tasks = path('m68kemu_tasks.c')
    moira = path('m68kemu_moira.cpp')
    native = [source / 'compiler/include' / name for name in (
        'exec/nodes.h', 'exec/ports.h', 'exec/memory.h', 'dos/notify.h',
        'intuition/intuition.h')]
    # The official headers retain Latin-1 bytes. Keep their raw source
    # unchanged; only ASCII macro lines enter the fixture.
    text = '\n'.join(f.read_text(encoding='latin1')
                     for f in (header, offsets, tasks, *native))
    names = ('M68K_SIZEOF_PROCESS', 'M68K_SIZEOF_CLI', 'M68K_SIZEOF_MSGPORT',
             'M68K_PR_CLI', 'M68K_CLI_DEFAULTSTACK', 'M68K_CLI_MODULE',
             'M68K_CLI_COMMANDNAME', 'M68K_PR_WINDOWPTR', 'M68K_PR_ARGUMENTS',
             'M68K_PR_MSGPORT', 'M68K_TC_USERDATA', 'M68K_EXECBASE_THISTASK',
             'M68KEMU_FAULT_STUB', 'M68KEMU_HANDLE_BASE', 'M68KEMU_MAX_TASKS',
             'SIGB_M68KEMU', 'SIGF_M68KEMU',
             'NT_MSGPORT', 'NT_MESSAGE', 'NT_PROCESS', 'PA_SIGNAL', 'PA_IGNORE',
             'MP_LIST', 'MP_SIGBIT', 'NOTIFY_CLASS', 'NOTIFY_CODE', 'IDCMP_MENUVERIFY')
    constants = []
    for name in names:
        found = re.findall(r'^[ \t]*#define\s+' + re.escape(name) +
                           r'\s+([^\n]+)', text, re.M)
        assert len(found) == 1, (name, found)
        # A comment that starts on the line may end on a later one.
        constants.append('#define ' + name + ' ' + found[0].split('/*')[0].rstrip())
    constants.extend(task_trap_constants(offsets.read_text(), (
        'M68K_TC_TRAPALLOC', 'M68K_TC_TRAPABLE',
        'M68K_TC_TRAPDATA', 'M68K_TC_TRAPCODE',
        'M68K_DEFAULT_TRAPALLOC',
    )))
    shadow_text = shadow.read_text()
    # A tree that fills in the guest pr_MsgPort does it in one helper; an
    # earlier tree has none and leaves those bytes as they are.
    has_port = bool(re.search(r'^void m68k_process_port\(', shadow_text, re.M))
    constants.append('#define HAVE_PROCESS_PORT ' + ('1' if has_port else '0'))
    (output / 'constants.inc').write_text('\n'.join(constants) + '\n')
    (output / 'port.inc').write_text(
        extract_function(shadow, 'm68k_process_port') if has_port else '')
    (output / 'process.inc').write_text(extract_function(thunks, 'm68k_process_of'))
    start = shadow_text.index('    /* Override ThisTask')
    end = shadow_text.index('    /* Library node fields */', start)
    # The complete original compound block is kept verbatim in a test wrapper.
    (output / 'initial.inc').write_text(
        'static void initial_process_projection(struct M68KEmuContext *ctx, ULONG m68k_base)\n{\n' +
        shadow_text[start:end] + '}\n')

    task_functions = ('m68k_ts_main', 'list_remhead', 'm68k_port_is_68k',
                      'm68k_port_getmsg', 'm68k_port_wait', 'm68k_wbstartup_queue',
                      'm68k_wbstartup_in', 'wbstartup_forget', 'm68k_wbstartup_reply')
    message_thunks = ('thunk_exec_WaitPort', 'thunk_exec_GetMsg', 'thunk_exec_ReplyMsg')
    (output / 'startup.inc').write_text(
        extract_function(header, 'm68k_in_mem') +
        ''.join(extract_function(tasks, fn) for fn in task_functions) +
        extract_startup_block(moira) +
        ''.join(extract_function(thunks, fn) for fn in message_thunks))
    (output / 'inline-caller.inc').write_text(
        extract_function(tasks, 'm68k_ts_drop') +
        extract_function(header, 'm68k_to_host_or_shadow') +
        extract_function(thunks, 'm68k_native_task') +
        extract_function(thunks, 'thunk_exec_Signal'))

    def sha(p):
        return hashlib.sha256(p.read_bytes()).hexdigest()
    record = dict(
        source_inputs={str(p): sha(p) for p in (header, offsets, shadow, thunks, tasks, moira, *native)},
        has_process_port=has_port,
        actual_functions=['m68k_process_of', 'm68k_in_mem', *task_functions, *message_thunks] +
                         ['m68k_ts_drop', 'm68k_to_host_or_shadow', 'm68k_native_task', 'thunk_exec_Signal'] +
                         (['m68k_process_port'] if has_port else []),
        actual_initializer='Complete Override ThisTask compound block of shadow_init_execbase',
        actual_startup='Complete running branch that queues startup in M68KEmu_Execute',
        generated={p.name: sha(p) for p in output.glob('*.inc')},
        scope='Process projection and startup message delivery through production thunks '
              'with modeled native tasks, ports, registry, layouts and a heap that does '
              'not clear; no CPU, native SDK ABI or DOS lock table')
    (output / 'source-record.local.json').write_text(json.dumps(record, indent=2) + '\n')


def run(args, output):
    prepare(args.source_root.resolve(), output)
    if args.prepare_only:
        return 0
    command = shlex.split(args.cc) + [
        '-std=c99', '-Wall', '-Wextra', '-Werror', '-Wno-unused-function',
        '-O1', '-g', '-I' + str(output),
        str(Path(__file__).with_name('test_process_port.c')),
        '-o', str(output / 'test_process_port'),
    ]
    if args.sanitize:
        command += ['-fsanitize=address,undefined', '-fno-sanitize-recover=all',
                    '-fno-omit-frame-pointer']
    # Argument vectors avoid a shell; the developer selects the compiler.
    subprocess.run(command, check=True)  # nosec B603
    env = os.environ.copy()
    env.setdefault('ASAN_OPTIONS', 'detect_leaks=0')
    # Preserve the fixture's failure code; compiler failures raise above.
    return subprocess.run([str(output / 'test_process_port')],
                          env=env).returncode  # nosec B603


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
    with tempfile.TemporaryDirectory(prefix='m68kemu-process-port-') as name:
        return run(args, Path(name) / 'case')


if __name__ == '__main__':
    raise SystemExit(main())
