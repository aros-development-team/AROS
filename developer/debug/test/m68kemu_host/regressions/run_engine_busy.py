#!/usr/bin/env python3
"""Exercise concurrent engine busy waits, Paula MMIO GIL drops, and lazy FPU attach."""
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
from run_execbase_private import extract_function, extract_gil_queue
from run_child_projection import extract_struct

HERE = Path(__file__).resolve().parent
BRIDGE = Path("rom/m68kemu")


def write_waitport(output, tasks, tasks_text, thunks):
    offsets = "".join(
        re.search(r"^#define " + name + r"[ \t]+[^\n]+\n", tasks_text, re.M)[0]
        for name in ("MP_SIGBIT", "MP_LIST")
    )
    code = extract_function(thunks, "shadow_lookup") + offsets
    code += "".join(extract_function(tasks, name) for name in (
        "m68k_port_is_68k", "m68k_port_wait",
    ))
    code += extract_function(thunks, "thunk_exec_WaitPort")
    (output / "waitport.inc").write_text(code)


def write_port_thunks(bridge, thunks, output):
    devices = bridge / "m68kemu_devices.c"
    devices_text = devices.read_text()
    port_defs = "".join(
        re.search(pat, devices_text, re.M)[0] + "\n"
        for pat in (r"^#define SHADOW_PORT_TWIN [^\n]+", r"^enum \{ DEV_STD[^\n]+")
    )
    port_code = port_defs + extract_function(thunks, "shadow_register")
    dev_port_funcs = ("m68k_port_twin", "io_port_task", "m68k_port_twins_freed",
                      "port_twin_in_ioreqs", "m68k_port_twins_cleanup")
    port_code += "".join(extract_function(devices, name) for name in dev_port_funcs)
    (output / "ports.inc").write_text(port_code)


def prepare(bridge, output):
    output.mkdir(parents=True, exist_ok=True)
    tasks = bridge / "m68kemu_tasks.c"
    shadow = bridge / "m68kemu_shadow.c"
    thunks = bridge / "m68kemu_thunks.c"

    tasks_text = tasks.read_text()
    has_eng_wait = bool(re.search(r"^BOOL m68k_eng_wait_idle\(", tasks_text, re.M))
    (output / "config.inc").write_text(
        f"#define HAVE_ENG_WAIT_IDLE {1 if has_eng_wait else 0}\n"
    )

    gil_code = extract_gil_queue(tasks)
    names = ["m68k_gil_init", "m68k_gil_obtain", "m68k_gil_release", "m68k_gil_yield"]
    if has_eng_wait:
        names = ["m68k_eng_wake_waiters"] + names + ["m68k_eng_wait_idle"]
    names.insert(names.index("m68k_gil_release"), "gil_release")
    names.insert(names.index("m68k_gil_yield"), "m68k_gil_release_wait")
    gil_code += "".join(extract_function(tasks, name) for name in names)
    (output / "gil.inc").write_text(gil_code)

    wait_code = tasks_text[tasks_text.index("struct M68KChipsetWaiter\n{"):
                           tasks_text.index("static BOOL cia_wait_req(")]
    wait_code += "".join(extract_function(tasks, name) for name in (
        "cia_wait_req", "timer_reap", "m68k_ts_timers_free",
        "m68k_task_removed",
        "wait_cycle",
        "wait_core", "m68k_wait_sigs", "m68k_ts_drop",
        "m68k_chipset_wait_armed", "delay_native", "m68k_delay_ticks",
    ))
    wait_code += extract_function(tasks, "m68k_program_stop")
    (output / "wait.inc").write_text(wait_code)
    reuse_code = "".join(
        extract_function(tasks, name) for name in ("m68k_forget_entry", "m68k_process_forget")
    )
    (output / "reuse.inc").write_text(reuse_code)

    runner = tasks_text[tasks_text.index("struct M68KExecTask\n{"):
                        tasks_text.index("/* An engine waiter normally joins the GIL queue")]
    (output / "exec_task.inc").write_text(
        extract_function(thunks, "shadow_remove") + runner
    )

    removal = "".join(extract_function(tasks, name) for name in (
        "exec_task_waiting_for_gil",
        "exec_task_wake", "exec_task_wait_removal", "m68k_exec_RemTask",
    ))
    (output / "removal.inc").write_text(
        extract_struct(tasks, "M68KExecTask") + removal
    )

    nesting_code = "".join(
        extract_function(shadow, name)
        for name in ("m68k_nest_counts_at", "m68k_nest_counts")
    )
    (output / "nesting.inc").write_text(nesting_code)

    thunk_code = "".join(
        extract_function(thunks, name)
        for name in (
            "thunk_exec_Forbid",
            "thunk_exec_Disable_m",
            "thunk_exec_Enable_m",
            "thunk_exec_Permit",
            "thunk_exec_Cause",
            "thunk_exec_RemTask_m",
            "thunk_exec_AllocEntry_m",
        )
    )
    (output / "thunks.inc").write_text(thunk_code)
    (output / "exit.inc").write_text(extract_function(thunks, "thunk_dos_Exit_m"))
    write_waitport(output, tasks, tasks_text, thunks)


    signal_code = "".join(
        extract_function(thunks, name)
        for name in ("m68k_native_task", "thunk_exec_Signal")
    )
    (output / "signal.inc").write_text(signal_code)
    write_port_thunks(bridge, thunks, output)


def run(args, output):
    root = args.source_root.resolve()
    bridge = root / BRIDGE
    prepare(bridge, output)
    if args.prepare_only:
        print(f"Prepared engine-busy fixture in {output}")
        return 0

    moira = (args.moira_root or bridge / "Moira").resolve()
    if not (moira / "Moira/Moira.cpp").is_file():
        raise SystemExit(
            f"Moira source missing in {moira}. Use --moira-root to select the checkout."
        )

    binary = output / "test_engine_busy"
    native_object = output / "test_engine_busy_native.o"
    build_flags = [
        "-g",
        "-O0",
        "-pthread",
        "-I" + str(output),
        "-I" + str(bridge),
        "-I" + str(HERE.parent / "stubs"),
        "-idirafter",
        str(root / "compiler/include"),
    ]
    if args.sanitize:
        build_flags.extend(
            ["-fsanitize=address,undefined", "-fno-sanitize-recover=all"]
        )

    native_command = (
        shlex.split(args.cc)
        + ["-std=c11", "-Wall", "-Wextra", "-Wno-unused-function"]
        + build_flags
        + ["-c", str(HERE / "test_engine_busy_native.c"), "-o", str(native_object)]
    )
    subprocess.run(native_command, check=True)  # nosec B603

    command = (
        shlex.split(args.cxx)
        + ["-std=c++20", "-Wall", "-Wextra", "-Wno-unused-parameter", "-isystem", str(moira)]
        + build_flags
        + [
            str(HERE / "test_engine_busy.cpp"),
            str(moira / "Moira/Moira.cpp"),
            str(moira / "Moira/MoiraDebugger.cpp"),
            str(native_object),
            "-o",
            str(binary),
        ]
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
    parser.add_argument("--cc", default=os.environ.get("CC", "cc"))
    parser.add_argument("--cxx", default=os.environ.get("CXX", "c++"))
    parser.add_argument("--sanitize", action="store_true")
    parser.add_argument("--prepare-only", action="store_true")
    args = parser.parse_args()
    if args.prepare_only and args.build_dir is None:
        parser.error("--prepare-only requires --build-dir")
    if args.build_dir:
        return run(args, args.build_dir.resolve())
    with tempfile.TemporaryDirectory(prefix="m68kemu-engine-busy-") as output:
        return run(args, Path(output))


if __name__ == "__main__":
    raise SystemExit(main())
