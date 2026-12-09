#!/usr/bin/env python3
"""Compile and run the file-lock handle boundary regression."""
# Only an owned lock reaches native UnLock for a non-NULL input. ExAll and
# ExAllEnd also accept borrowed locks and validate unmarked handles.
# Copyright (C) 2026, The AROS Development Team. All rights reserved.
# The handle table and lock helpers come verbatim from m68kemu_runtime.c,
# the Lock, UnLock, CurrentDir, SetProgramDir, GetProgramDir, ExAll and
# ExAllEnd thunks from m68kemu_thunks.c, DupLock, ParentDir, OpenFromLock
# and AssignLock from m68kemu_thunks_gen.c, and the Workbench startup and
# program-directory teardown helpers from m68kemu_tasks.c, with native DOS
# replaced by tokens and mock locks: valid owned routes and NULL work for
# UnLock; ExAll and ExAllEnd accept owned, borrowed and validated unmarked
# locks and refuse NULL or invalid handles; only owned locks may be freed;
# CurrentDir validates inputs and preserves lock marks; SetProgramDir exchanges the
# program directory per process (never handing a caller's or unowned lock
# over as owned); Workbench startup retires argument locks with the reply;
# and process exit retires borrowed program-directory handles. No AROS SDK,
# Moira checkout or emulated machine is needed.

import argparse
import os
from pathlib import Path
import re
import shlex
import subprocess  # nosec B404 - this developer test must run a compiler
import tempfile


def extract_function(source, name, filename):
    masked = re.sub(
        r'//[^\n]*|/\*[\s\S]*?\*/|"(?:\\.|[^"\\])*"|\'(?:\\.|[^\'\\])*\'',
        lambda match: ''.join('\n' if c == '\n' else ' ' for c in match[0]),
        source,
    )
    match = re.search(
        r'(?m)^[^\n;{}]*\b' + re.escape(name) +
        r'\s*\([^;{}]*\)[^;{}]*\{', masked)
    if not match:
        raise ValueError(f'definition of {name} not found in {filename}')
    end = masked.index('{', match.start()) + 1
    depth = 1
    while depth:
        depth += (masked[end] == '{') - (masked[end] == '}')
        end += 1
    line = source[:match.start()].count('\n') + 1
    return f'#line {line} "{filename}"\n' + source[match.start():end] + '\n'


def located(source, start, end, filename):
    line = source[:start].count('\n') + 1
    return f'#line {line} "{filename}"\n' + source[start:end] + '\n'


def extract_struct(source, name, filename):
    match = re.search(r'(?m)^struct ' + re.escape(name) + r'\n\{[^}]*\n\};$', source)
    if not match:
        raise ValueError(f'struct {name} not found in {filename}')
    return located(source, match.start(), match.end(), filename)


def extract_define(source, name, filename):
    match = re.search(r'(?m)^[ \t]*#define ' + re.escape(name) + r'\b.*$', source)   # also inside a struct
    if not match:
        raise ValueError(f'#define {name} not found in {filename}')
    return located(source, match.start(), match.end(), filename)


def extract_body(source, start, name, filename):
    """From start to the end of the first brace block after it."""
    masked = re.sub(
        r'//[^\n]*|/\*[\s\S]*?\*/|"(?:\\.|[^"\\])*"|\'(?:\\.|[^\'\\])*\'',
        lambda match: ''.join('\n' if c == '\n' else ' ' for c in match[0]),
        source,
    )
    end = masked.index('{', start) + 1
    depth = 1
    while depth:
        depth += (masked[end] == '{') - (masked[end] == '}')
        end += 1
    return located(source, start, end, filename)


KINDS = {'function': extract_function}

PARTS = (('thunks.inc', 'm68kemu_thunks.c', ['thunk_dos_Lock', 'm68k_curdir_before_free', 'thunk_dos_UnLock', 'thunk_dos_CurrentDir', 'thunk_dos_SetProgramDir', 'thunk_dos_GetProgramDir', 'anchor_locks_retired', 'exall_control', 'thunk_dos_ExAll', 'thunk_dos_ExAllEnd']),
         ('gen.inc', 'm68kemu_thunks_gen.c', ['thunk_dos_DupLock', 'thunk_dos_ParentDir', 'thunk_dos_OpenFromLock', 'thunk_dos_AssignLock']),
         ('tasks.inc', 'm68kemu_tasks.c', ['m68k_home_done', 'm68k_main_home_borrowed', 'm68k_home_caller_set', 'm68k_home_caller_done', 'wbstartup_forget', 'm68k_wbstartup_reply', 'm68k_wbstartup_done']))
OPTIONAL = {'anchor_locks_retired', 'm68k_curdir_before_free',
            'm68k_home_done', 'm68k_main_home_borrowed', 'm68k_home_caller_set', 'm68k_home_caller_done',
            'thunk_dos_SetProgramDir', 'thunk_dos_GetProgramDir'}   # absent before the change: the test then fails
DEFINES = (('m68kemu_intern.h', ['M68KEMU_LOCK_OWNED', 'M68KEMU_LOCK_BORROWED']), ('m68kemu_thunks.c', ['SHADOW_EXALL']))


def _check_sources(root, gil_type):
    """Refuse a source tree whose lock routes this fixture cannot see."""
    thunks = (root / 'm68kemu_thunks.c').read_text(encoding='latin-1')
    gen = (root / 'm68kemu_thunks_gen.c').read_text(encoding='latin-1')
    thunkgen = (root / 'm68kemu_thunkgen.py').read_text(encoding='utf-8')
    release = 'm68k_lock_release' if 'm68k_lock_release' in thunks else 'm68k_bptr_drop'   # a counted release, or the plain drop before it
    if 'm68k_lock_in' in thunks:   # the DoPkt route, other assigns and thunk generator, checked in the source
        for text, needle, what in (
                (thunks, 'BPTR l = m68k_lock_in(ctx, a1, &ok);   /* as UnLock */', 'DoPkt ACTION_FREE_LOCK is not gated'),
                (thunks, '        UnLock(l);\n        ' + release + '(ctx, a1);   /* released as by UnLock */\n        return DOSTRUE;', 'DoPkt ACTION_FREE_LOCK does not release the handle'),
                (gen, 'BOOL _ok = AssignAdd(arg_name, arg_lock);\n    if (_ok && arg_lock)\n        m68k_bptr_drop_native(ctx, arg_lock);', 'AssignAdd keeps the handle'),
                (gen, 'BOOL _ok = AssignAddToList(arg_name, arg_lock, arg_position);\n    if (_ok && arg_lock)\n        m68k_bptr_drop_native(ctx, arg_lock);', 'AssignAddToList keeps the handle'),
                (thunkgen, 'LOCK_RETURN_FUNCTIONS = {', 'm68kemu_thunkgen.py lacks LOCK_RETURN_FUNCTIONS'),
                (thunkgen, 'LOCK_CONSUME_ARGS = {', 'm68kemu_thunkgen.py lacks LOCK_CONSUME_ARGS')):
            if needle not in text:
                raise ValueError(what)
    tasks = (root / 'm68kemu_tasks.c').read_text(encoding='latin-1')
    run_src = (root / 'm68kemu_run.c').read_text(encoding='latin-1')
    freed = 'm68k_lock_native_freed' if 'm68k_lock_native_freed' in thunks else 'm68k_bptr_drop_native'   # a lock of native's own, or the one drop before it
    if 'm68k_bptr_drop_native' in thunks:   # native teardown and process transfer, checked in the source
        for text, needle, n, what in (
                (thunks, 'if ((dp->dvp_Flags & DVPF_UNLOCK) && dp->dvp_Lock)   /* only its own lock goes, never a shared process lock */\n                ' + freed + '(ctx, dp->dvp_Lock);\n            FreeDeviceProc(dp);', 1, 'FreeDeviceProc is not bound to DVPF_UNLOCK'),
                (thunks, 'if (prev && (prev->dvp_Flags & DVPF_UNLOCK) && prev->dvp_Lock)   /* GetDeviceProc frees prev\'s own lock */\n        ' + freed + '(ctx, prev->dvp_Lock);\n    dp = GetDeviceProc(', 1, 'GetDeviceProc(prev) keeps the freed lock'),
                (thunks, 'anchor_locks_dropped(ctx, ctx->anchors[i].native);\n        MatchEnd(ctx->anchors[i].native);', 2, 'MatchFirst/MatchEnd keep the chain locks'),
                (thunks, 'struct TagItem wrap[2] = { { SYS_CliNumPtr, (IPTR)&witness }, { TAG_MORE, (IPTR)tags } };', 1, 'SystemTagList has no launch witness'),
                (thunks, '    if (witness != -1)   /* the shell ran', 1, 'SystemTagList does not go by the witness'),
                (thunks, 'while (p && items < 256 && guard++ < 2048)', 1, 'the SYS_CliNumPtr scan goes past the converted list'),
                (tasks, 'm68k_bptr_drop_native(ctx, dir_b);', 2, 'CreateNewProc keeps NP_CurrentDir'),
                (tasks, 'm68k_bptr_drop_native(ctx, home_b);', 2, 'CreateNewProc keeps NP_HomeDir'),
                (tasks, 'if (tag == NP_CurrentDir ? !dir_given : !home_given)', 1, 'CreateNewProc does not go by the first tag')):
            if text.count(needle) != n:
                raise ValueError(what)
    if 'm68k_lock_borrowed' in thunks:   # borrowed locks whose life m68kemu sees end, plus manual wiring, checked in the source
        startup_hold = 'm68k_gil_hold(ctx);' if gil_type == 'M68KGil' else 'ObtainSemaphore(&ctx->gil);'
        for text, needle, n, what in (
                (thunks, '((dp->dvp_Flags & DVPF_UNLOCK) || (dp->dvp_Lock == GetProgramDir() && dp->dvp_Lock != m68k_ts(ctx)->home_borrowed)) ? m68k_lock_borrowed(ctx, dp->dvp_Lock) : m68k_bptr_out(ctx, dp->dvp_Lock)', 1, 'a DevProc lock is not borrowed by DVPF_UNLOCK or PROGDIR:'),
                (thunks, 'ap->ap_Last->an_Lock ? m68k_lock_borrowed(ctx, ap->ap_Last->an_Lock) : 0', 1, 'a match level lock is not borrowed'),
                (tasks, 'm68k_lock_borrowed(ctx, wbs->sm_ArgList[i].wa_Lock)', 1, 'a Workbench argument lock is not borrowed'),
                (thunks, 'm68k_write32(ctx, m + 12, m68k_bptr_out(ctx, dol->dol_Lock));', 1, 'a DosList lock is marked although its life is not seen'),
                (tasks, '        m68k_home_done(ctx, ts ? ts->home_borrowed : BNULL);   /* DosEntry frees this child', 1, 'a child that ends keeps its program directory handles'),
                (run_src, '    m68k_home_done(ctx, m68k_main_home_borrowed(ctx));   /* this process', 1, 'the emulator process keeps its program directory handles'),
                (run_src, '        m68k_home_caller_done(ctx, homeDir);   /* homeDir', 1, 'RunHunk frees homeDir before its handle goes'),
                (run_src, '        m68k_home_caller_set(ctx, homeDir);   /* the caller', 1, 'RunHunk does not mark the caller program directory'),
                (tasks, f'    {startup_hold}   /* hold the program\'s lock: children that outlive it may still run */\n    if (!(msg = ctx->wb_startup))', 1, 'the startup message is read before the lock'),
                (thunks, '{ 594, thunk_dos_SetProgramDir },', 1, 'm68kemu_thunks_dos lacks SetProgramDir'),
                (thunks, '{ 600, thunk_dos_GetProgramDir },', 1, 'm68kemu_thunks_dos lacks GetProgramDir'),
                (thunkgen, '"SetProgramDir"', 1, 'm68kemu_thunkgen.py does not skip SetProgramDir'),
                (thunkgen, '"GetProgramDir"', 1, 'm68kemu_thunkgen.py does not skip GetProgramDir')):
            if text.count(needle) != n:
                raise ValueError(what)


def file_record(header):
    """Declaration for fixtures that extract the common BPTR translator."""
    source = header.read_text(encoding='latin1')
    if 'struct M68KFileHandle\n' in source:
        return extract_struct(source, 'M68KFileHandle', header.name)
    return 'struct M68KFileHandle;\n'


def _extract(root, output):
    """Write the fixture includes and return optional-code availability and GIL type."""
    filename = 'm68kemu_intern.h'
    source = (root / filename).read_text(encoding='latin-1')
    gil_member = re.search(r'^    struct (\w+)\s+gil;', source, re.M)
    if not gil_member:
        raise ValueError(f'GIL member not found in {filename}')
    gil_type = gil_member[1]
    (output / 'gil_member.inc').write_text(located(source, gil_member.start(), gil_member.end(), filename))
    (output / 'gil_type.inc').write_text(
        extract_struct(source, gil_type, filename) if gil_type == 'M68KGil' else '', encoding='latin-1')

    # Keep the handle table and its helpers together, so the same fixture
    # exercises CurrentDir on either side of the change.
    filename = 'm68kemu_runtime.c'
    source = (root / filename).read_text(encoding='latin-1')
    start = source.index('\nULONG m68k_bptr_out(') + 1
    last = source.index('\nvoid m68k_bptr_drop(', start) + 1
    runtime = located(source, start, last, filename)
    runtime += extract_body(source, last, 'm68k_bptr_drop', filename)
    (output / 'runtime.inc').write_text(runtime, encoding='latin-1')
    (output / 'file-record.inc').write_text(file_record(root / 'm68kemu_intern.h'))

    have = True
    for inc, filename, names in PARTS:
        source = (root / filename).read_text(encoding='latin-1')
        text = []
        for name in names:
            try:
                text.append(extract_function(source, name, filename))
            except ValueError:
                if name not in OPTIONAL:
                    raise
                have = False
        (output / inc).write_text('\n'.join(text), encoding='latin-1')
    text = []
    for filename, names in DEFINES:
        source = (root / filename).read_text(encoding='latin-1')
        for name in names:
            try:
                text.append(extract_define(source, name, filename))
            except ValueError:
                have = False
    (output / 'defines.inc').write_text('\n'.join(text), encoding='latin-1')
    return have, gil_type


def run(args, output):
    output.mkdir(parents=True, exist_ok=True)
    root = args.source_root / 'rom/m68kemu'
    have, gil_type = _extract(root, output)
    command = shlex.split(args.cxx) + [
        '-std=c++17', '-Wall', '-Wextra', '-Werror', '-Wno-unused-function', '-Wno-unused-parameter',
        '-g', '-O1', '-I' + str(output),
        str(Path(__file__).with_name('test_lock_boundary.cpp')),
        '-o', str(output / 'test_lock_boundary'),
    ]
    if args.sanitize:
        command += ['-fsanitize=address,undefined', '-fno-sanitize-recover=all']
    if not have:
        command += ['-DNO_LOCK_BOUNDARY']
    # Argument lists avoid a shell; the developer selects the compiler.
    subprocess.run(command, check=True)  # nosec B603
    # Compile first so a stale native semaphore call reports its type mismatch.
    _check_sources(root, gil_type)
    env = os.environ.copy()
    env.setdefault('ASAN_OPTIONS', 'detect_leaks=0')
    # Execute only the test binary built above in the selected build directory.
    subprocess.run([str(output / 'test_lock_boundary')], check=True, env=env)  # nosec B603


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--source-root', type=Path,
                        default=Path(__file__).resolve().parents[5])
    parser.add_argument('--build-dir', type=Path)
    parser.add_argument('--cxx', default=os.environ.get('CXX', 'c++'))
    parser.add_argument('--sanitize', action='store_true')
    args = parser.parse_args()
    if args.build_dir:
        run(args, args.build_dir.resolve())
    else:
        with tempfile.TemporaryDirectory(prefix='m68kemu-lock-boundary-') as path:
            run(args, Path(path))


if __name__ == '__main__':
    main()
