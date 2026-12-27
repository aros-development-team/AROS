#!/usr/bin/env python3
"""Exercise guest child IRQs with Moira and a deterministic E-clock."""
# Copyright (C) 2026, The AROS Development Team. All rights reserved.
# Author: Michele Dipace (@kaffeine1)

import argparse
import os
from pathlib import Path
import shlex
import subprocess  # nosec B404 - this developer test runs a selected compiler
import sys
import tempfile

sys.dont_write_bytecode = True
from run_memory_bounds import extract_function

HERE = Path(__file__).resolve().parent
BRIDGE = Path("rom/m68kemu")

def prepare(bridge, output):
    output.mkdir(parents=True, exist_ok=True)
    tasks = bridge / "m68kemu_tasks.c"
    task_code = tasks.read_text()
    wait_functions = ["cia_wait_req", "m68k_ts_timers_free", "m68k_chipset_wait_armed",
                      "wait_core", "m68k_wait_sigs", "m68k_delay_ticks"]
    for helper in ("timer_reap", "chipset_fire_due"):
        if f"static void {helper}(" in task_code:
            wait_functions.insert(wait_functions.index("m68k_ts_timers_free"), helper)
    wait_functions.insert(wait_functions.index("wait_core"), "m68k_task_removed")
    wait_functions.insert(wait_functions.index("m68k_delay_ticks"), "delay_native")
    wait_functions.insert(wait_functions.index("wait_core"), "wait_cycle")
    wait_functions.insert(wait_functions.index("wait_core"), "m68k_wait_timer")
    wait_code = "".join(extract_function(tasks, name) for name in ("m68k_ts_find", "m68k_ts"))
    wait_code += task_code[task_code.index("void m68k_ts_main("):
                           task_code.index("static BOOL cia_wait_req(")]
    wait_code += "".join(extract_function(tasks, name) for name in wait_functions)
    thunks = bridge / "m68kemu_thunks.c"
    wait_code += "".join(
        extract_function(thunks, name)
        for name in ("thunk_exec_Wait_m", "thunk_dos_Delay_m", "blit_wait_idle")
    )
    # Route window synchronization in the extracted code to the fixture hook.
    (output / "wait.inc").write_text(
        "#define m68k_window_flags_in window_flags_in\n" + wait_code
        + "#undef m68k_window_flags_in\n")

    devices = (bridge / "m68kemu_devices.c").read_text()
    (output / "timer_layout.inc").write_text(
        devices[devices.index("#define IO_MSGTYPE"):devices.index("/* m68k IOAudio")])
    # Keep the request helpers in source order so the console goes through
    # the real dispatch, even when it shares that dispatch with audio.device.
    device_code = devices[devices.index("#define IO_MSGTYPE"):
                          devices.index("static IPTR dev_BeginIO(")]
    device_code += devices[devices.index("IPTR m68k_OpenDevice("):
                           devices.index("void m68k_audio_cleanup(")]
    for name in ("port_targets_other", "input_reply_may_be_linked",
                 "io_disarm_reply_ports", "io_drain_bounded", "m68k_CloseDevice"):
        device_code += extract_function(bridge / "m68kemu_devices.c", name)
    device_code += extract_function(bridge / "m68kemu_devices.c", "io_do_request")
    device_code += devices[devices.index("IPTR m68k_DoIO("):]
    (output / "devices.inc").write_text(device_code)


def run(args, output):
    root = args.source_root.resolve()
    bridge = root / BRIDGE
    prepare(bridge, output)
    if args.prepare_only:
        print(f"Prepared child IRQ fixture in {output}")
        return 0

    moira = (args.moira_root or bridge / "Moira").resolve()
    if not (moira / "Moira/Moira.cpp").is_file():
        raise SystemExit(f"Moira source missing in {moira}. Use --moira-root to select the checkout.")

    binary = output / "test_child_irq"
    native_object = output / "test_child_irq_native.o"
    build_flags = [
        "-g", "-O0", "-I" + str(output), "-I" + str(bridge),
        "-I" + str(HERE.parent / "stubs"), "-idirafter", str(root / "compiler/include"),
    ]
    if args.sanitize:
        build_flags.extend(["-fsanitize=address,undefined", "-fno-sanitize-recover=all"])
    native_command = shlex.split(args.cc) + ["-std=c11"] + build_flags + [
        "-c", str(HERE / "test_child_irq_native.c"), "-o", str(native_object),
    ]
    subprocess.run(native_command, check=True)  # nosec B603 - developer-selected compiler argv
    command = shlex.split(args.cxx) + [
        "-std=c++20", "-isystem", str(moira),
    ] + build_flags + [
        str(HERE / "test_child_irq.cpp"), str(moira / "Moira/Moira.cpp"),
        str(moira / "Moira/MoiraDebugger.cpp"), str(native_object), "-o", str(binary),
    ]
    subprocess.run(command, check=True)  # nosec B603 - developer-selected compiler argv
    return subprocess.run([binary, args.suite], timeout=15).returncode  # nosec B603 - just built above


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--source-root", default=HERE.parents[4], type=Path)
    parser.add_argument("--moira-root", type=Path)
    parser.add_argument("--build-dir", type=Path)
    parser.add_argument("--cc", default=os.environ.get("CC", "cc"))
    parser.add_argument("--cxx", default=os.environ.get("CXX", "c++"))
    parser.add_argument("--sanitize", action="store_true")
    parser.add_argument("--suite", choices=("all", "child-irq", "wait-arm"), default="all")
    parser.add_argument("--prepare-only", action="store_true")
    args = parser.parse_args()
    if args.prepare_only and args.build_dir is None:
        parser.error("--prepare-only requires --build-dir")
    if args.build_dir:
        return run(args, args.build_dir.resolve())
    with tempfile.TemporaryDirectory(prefix="m68kemu-child-irq-") as output:
        return run(args, Path(output))


if __name__ == "__main__":
    raise SystemExit(main())
