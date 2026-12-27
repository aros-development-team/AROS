#!/usr/bin/env python3
"""Run the production exec ReplyMsg thunk on ordinary messages: delivery copies end with the reply, the program's own stay."""
# Copyright (C) 2026, The AROS Development Team. All rights reserved.
# thunk_exec_ReplyMsg comes verbatim from m68kemu_thunks.c; exec's ReplyMsg, the shadow table and the heap are fixture doubles.
import argparse
import importlib.util
import os
from pathlib import Path
import shlex
import subprocess  # nosec B404 - the developer explicitly selects a compiler
import tempfile


def run(args, output):
    here = Path(__file__).resolve().parent
    spec = importlib.util.spec_from_file_location('openlibrary_test_functions', here / 'run_openlibrary_versions.py')
    helper = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(helper)
    source = (args.source_root / 'rom/m68kemu/m68kemu_thunks.c').read_text()
    output.mkdir(parents=True, exist_ok=True)
    (output / 'replymsg.inc').write_text(helper.extract_function(source, 'thunk_exec_ReplyMsg'))
    if args.prepare_only:
        return
    sanitizer = ['-fsanitize=address,undefined', '-fno-sanitize-recover=all'] if args.sanitize else []
    command = shlex.split(args.cc) + ['-std=c99', '-Wall', '-Wextra', '-Werror', '-Wno-unused-function', '-Wno-unused-parameter', '-g', '-O1',
                                       '-I' + str(output), str(here / 'test_replymsg_owner.c'), '-o', str(output / 'test_replymsg_owner')] + sanitizer
    subprocess.run(command, check=True)  # nosec B603 - developer-selected compiler argv
    env = os.environ.copy()
    env.setdefault('ASAN_OPTIONS', 'detect_leaks=0')
    subprocess.run([str(output / 'test_replymsg_owner')], check=True, env=env)  # nosec B603 - binary built above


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
        with tempfile.TemporaryDirectory(prefix='m68kemu-replymsg-owner-') as path:
            run(args, Path(path))


if __name__ == '__main__':
    main()
