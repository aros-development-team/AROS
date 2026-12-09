#!/usr/bin/env python3
"""Verify WBStartup is queued on pr_MsgPort only after host setup DOS calls."""
# Copyright (C) 2026, The AROS Development Team. All rights reserved.
# Author: Michele Dipace (@kaffeine1)

import argparse
import os
from pathlib import Path
import re
import shlex
import subprocess  # nosec B404 - this developer test runs a selected compiler
import sys
import tempfile

sys.dont_write_bytecode = True
from run_execbase_private import extract_function

HERE = Path(__file__).resolve().parent
BRIDGE = Path("rom/m68kemu")


def prepare(bridge, output):
    output.mkdir(parents=True, exist_ok=True)
    run_c = bridge / "m68kemu_run.c"
    tasks_c = bridge / "m68kemu_tasks.c"

    tasks_text = tasks_c.read_text()
    has_queue = bool(re.search(r"^void\s+m68k_wbstartup_queue\(", tasks_text, re.M))
    (output / "config.inc").write_text(
        f"#define HAVE_WBSTARTUP_QUEUE {1 if has_queue else 0}\n"
    )

    wb_names = ["wbstartup_forget", "m68k_wbstartup_done"]
    if has_queue:
        wb_names = ["m68k_wbstartup_queue"] + wb_names
    wb_code = "".join(extract_function(tasks_c, name) for name in wb_names)
    (output / "wbstartup.inc").write_text(wb_code)

    run_code = "".join(
        extract_function(run_c, name)
        for name in ("emu_proc_entry", "setup_and_execute")
    )
    (output / "run_entry.inc").write_text(run_code)


def run(args, output):
    root = args.source_root.resolve()
    bridge = root / BRIDGE
    prepare(bridge, output)
    if args.prepare_only:
        print(f"Prepared wbrun-asyncpkt fixture in {output}")
        return 0

    moira = (args.moira_root or bridge / "Moira").resolve()
    if not (moira / "Moira/Moira.cpp").is_file():
        raise SystemExit(
            f"Moira source missing in {moira}. Use --moira-root to select the checkout."
        )

    binary = output / "test_wbrun_asyncpkt"
    command = shlex.split(args.cxx) + [
        "-std=c++20",
        "-Wall",
        "-Wextra",
        "-Wno-unused-parameter",
        "-Wno-unused-function",
        "-g",
        "-O1",
        "-isystem",
        str(moira),
        "-I" + str(output),
        "-I" + str(bridge),
        "-I" + str(HERE.parent / "stubs"),
        "-idirafter",
        str(root / "compiler/include"),
        str(HERE / "test_wbrun_asyncpkt.cpp"),
        str(moira / "Moira/Moira.cpp"),
        str(moira / "Moira/MoiraDebugger.cpp"),
        "-o",
        str(binary),
    ]
    if args.sanitize:
        command.extend(
            ["-fsanitize=address,undefined", "-fno-sanitize-recover=all"]
        )
    subprocess.run(command, check=True)  # nosec B603
    env = os.environ.copy()
    env.setdefault("ASAN_OPTIONS", "detect_leaks=0")
    return subprocess.run([str(binary)], env=env, timeout=30).returncode  # nosec B603


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--source-root", default=HERE.parents[4], type=Path)
    parser.add_argument("--moira-root", type=Path)
    parser.add_argument("--build-dir", type=Path)
    parser.add_argument("--cxx", default=os.environ.get("CXX", "c++"))
    parser.add_argument("--sanitize", action="store_true")
    parser.add_argument("--prepare-only", action="store_true")
    args = parser.parse_args()
    if args.prepare_only and args.build_dir is None:
        parser.error("--prepare-only requires --build-dir")
    if args.build_dir:
        return run(args, args.build_dir.resolve())
    with tempfile.TemporaryDirectory(prefix="m68kemu-wbrun-asyncpkt-") as output:
        return run(args, Path(output))


if __name__ == "__main__":
    raise SystemExit(main())
