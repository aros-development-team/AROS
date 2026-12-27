#!/usr/bin/env python3
"""Exercise the production IntuiMessage delivery and reply thunks."""
# Copyright (C) 2026, The AROS Development Team. All rights reserved.
# Author: Michele Dipace (@kaffeine1)

import argparse
import os
from pathlib import Path
import re
import shlex
import subprocess  # nosec B404 - the developer selects the host compiler
import tempfile

from run_openlibrary_versions import extract_function


def run(args, output):
    emu = args.source_root / 'rom/m68kemu'
    memory = (emu / 'm68kemu_intern.h').read_text()
    thunks = (emu / 'm68kemu_thunks.c').read_text()
    names = ('imsg_to_m68k', 'thunk_exec_ReplyMsg', 'thunk_gadtools_GT_ReplyIMsg_t')
    functions = [extract_function(memory, 'm68k_read16', 'm68kemu_intern.h')]
    # A helper of the message copy that the tree may not have is left out.
    if re.search(r'^static ULONG imsg_reply_port\(', thunks, re.M):
        functions.append(extract_function(thunks, 'imsg_reply_port'))
    functions.extend(extract_function(thunks, name) for name in names)
    (output / 'menuverify_code.inc').write_text('\n'.join(functions))
    exe = output / 'test_menuverify_code'
    command = shlex.split(args.cc) + [
        '-std=c99', '-Wall', '-Wextra', '-Werror', '-Wno-unused-parameter',
        '-I' + str(output), str(Path(__file__).with_name('test_menuverify_code.c')),
        '-o', str(exe),
    ]
    if args.sanitize:
        command += ['-fsanitize=address,undefined', '-fno-sanitize-recover=all']
    subprocess.run(command, check=True)  # nosec B603 - developer-selected compiler
    return subprocess.run([str(exe)]).returncode  # nosec B603 - fixture built above


if __name__ == '__main__':
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--source-root', type=Path, default=Path(__file__).resolve().parents[5])
    parser.add_argument('--cc', default=os.environ.get('CC', 'cc'))
    parser.add_argument('--sanitize', action='store_true')
    with tempfile.TemporaryDirectory(prefix='m68kemu-menuverify-') as name:
        raise SystemExit(run(parser.parse_args(), Path(name)))
