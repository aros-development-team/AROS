#!/usr/bin/env python3
"""Run the production IntuiMessage copy on messages with and without a reply port, then reply, PutMsg() and free the copies."""
# Copyright (C) 2026, The AROS Development Team. All rights reserved.
# imsg_to_m68k, its reply port helper and the exec message thunks come verbatim from m68kemu_thunks.c; exec, the heap and
# the shadow layouts are fixture doubles.
import argparse
import importlib.util
import os
from pathlib import Path
import re
import shlex
import subprocess  # nosec B404 - the developer explicitly selects a compiler
import tempfile

TABLE = ('shadow_register', 'shadow_lookup', 'shadow_remove')
REQUIRED = ('imsg_to_m68k',
            'thunk_exec_ReplyMsg', 'thunk_exec_PutMsg_m', 'thunk_exec_FreeVec', 'thunk_exec_FreeMem')
GADGETS = ('gt_gadget_native', 'gadget_m68k', 'gadget_index', 'gadget_first', 'gadgets_sync_back',
           'gt_generic_free', 'thunk_gadtools_FreeGadgets_g')
OPTIONAL = ('imsg_copy_freed', 'gt_strinfo_stride')
OFFSETS = ('M68K_IMSG_IDCMPWINDOW', 'M68K_WIN_MOUSEY', 'M68K_WIN_MOUSEX')


def definition(helper, source, name):
    """The definition that starts a line: other functions call these in an if (...) followed by a brace."""
    match = re.search(r'^[A-Za-z][^\n;{}()]*\b' + name + r'\s*\([^;{}]*\)\s*\{', source, re.M)
    if not match:
        raise ValueError(f'definition of {name} not found')
    text = helper.extract_function(source[match.start():], name)
    line = source[:match.start()].count('\n')
    return re.sub(r'^#line (\d+)', lambda m: f'#line {int(m[1]) + line}', text, count=1)


def run(args, output):
    here = Path(__file__).resolve().parent
    spec = importlib.util.spec_from_file_location('openlibrary_test_functions', here / 'run_openlibrary_versions.py')
    helper = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(helper)
    bridge = args.source_root / 'rom/m68kemu'
    source = (bridge / 'm68kemu_thunks.c').read_text()
    offsets = (bridge / 'm68kemu_offsets.h').read_text()
    output.mkdir(parents=True, exist_ok=True)
    text = ''
    for name in OFFSETS:
        match = re.search(r'^#define[ \t]+' + name + r'[ \t]+([^\n]+)', offsets, re.M)
        if not match:
            raise ValueError(f'definition of {name} not found')
        text += f'#define {name} {match[1]}\n'
    text += definition(helper, source, 'imsg_reply_port')
    # a helper the tree under test may not have yet is left out, not stubbed
    for name in OPTIONAL:
        if re.search(r'^static [A-Za-z ]+\*?\s*' + name + r'\s*\(', source, re.M):
            text += helper.extract_function(source, name)
    text += ''.join(definition(helper, source, name) for name in TABLE)
    text += ''.join(definition(helper, source, name) for name in GADGETS)
    text += ''.join(helper.extract_function(source, name) for name in REQUIRED)
    (output / 'imsg_reply_port.inc').write_text(text)
    if args.prepare_only:
        return
    sanitizer = ['-fsanitize=address,undefined', '-fno-sanitize-recover=all'] if args.sanitize else []
    command = shlex.split(args.cc) + ['-std=c99', '-Wall', '-Wextra', '-Werror', '-Wno-unused-function', '-Wno-unused-parameter',
                                       '-g', '-O1', '-I' + str(output), str(here / 'test_intuimessage_reply_port.c'),
                                       '-o', str(output / 'test_intuimessage_reply_port')] + sanitizer
    subprocess.run(command, check=True)  # nosec B603 - developer-selected compiler argv
    env = os.environ.copy()
    env.setdefault('ASAN_OPTIONS', 'detect_leaks=0')
    subprocess.run([str(output / 'test_intuimessage_reply_port')], check=True, env=env)  # nosec B603 - binary built above


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--source-root', type=Path, default=Path(__file__).resolve().parents[5])
    parser.add_argument('--build-dir', type=Path)
    parser.add_argument('--cc', default=os.environ.get('CC', 'cc'))
    parser.add_argument('--sanitize', action='store_true')
    parser.add_argument('--prepare-only', action='store_true')
    args = parser.parse_args()
    if args.build_dir:
        run(args, args.build_dir.resolve())
    else:
        with tempfile.TemporaryDirectory(prefix='m68kemu-imsg-reply-port-') as path:
            run(args, Path(path))


if __name__ == '__main__':
    main()
