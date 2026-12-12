#!/usr/bin/env python3
"""Exercise task trap field preservation, isolation and exception dispatch."""
# Copyright (C) 2026, The AROS Development Team. All rights reserved.

import argparse
import os
from pathlib import Path
import re
import shlex
import subprocess  # nosec B404 - this developer test runs a selected compiler
import sys
import tempfile

sys.dont_write_bytecode = True
from run_process_streams import extract_function

HERE = Path(__file__).resolve().parent
BRIDGE = Path("rom/m68kemu")


def prepare(bridge, output):
    output.mkdir(parents=True, exist_ok=True)
    (output / "exec").mkdir(exist_ok=True)
    (output / "dos").mkdir(exist_ok=True)
    (output / "exec/tasks.h").write_text(
        "#ifndef EXEC_TASKS_H\n"
        "#define EXEC_TASKS_H\n"
        "#include <exec/ports.h>\n"
        "#define NT_TASK 1\n"
        "#define NT_PROCESS 13\n"
        "struct Task {\n"
        "    struct Node tc_Node;\n"
        "    ULONG tc_SigAlloc;\n"
        "    ULONG tc_SigWait;\n"
        "    ULONG tc_SigRecvd;\n"
        "    APTR tc_TrapData;\n"
        "    APTR tc_TrapCode;\n"
        "};\n"
        "#endif\n"
    )
    (output / "dos/dosextens.h").write_text(
        "#ifndef DOS_DOSEXTENS_H\n"
        "#define DOS_DOSEXTENS_H\n"
        "#include <dos/bptr.h>\n"
        "#include <exec/ports.h>\n"
        "#include <exec/tasks.h>\n"
        "struct Process {\n"
        "    struct Task pr_Task;\n"
        "    struct MsgPort pr_MsgPort;\n"
        "    BPTR pr_CLI;\n"
        "    BPTR pr_CIS;\n"
        "    BPTR pr_COS;\n"
        "    BPTR pr_CES;\n"
        "};\n"
        "#endif\n"
    )
    layouts = (bridge / "m68kemu_shadow_layouts.h").read_text()
    table = re.search(
        r"static const struct M68KFieldMap shadow_fields_Task\[\] = \{\n(.*?)\n\};",
        layouts,
        re.S,
    )
    assert table, "m68kemu_shadow_layouts.h: Task table not found"
    rows = re.findall(r"^    SHADOW_FIELD\(\s*(\d+), ([124]), Task, [\w.]+\),$", table[1], re.M)
    assert rows and len(rows) + 1 == len(table[1].splitlines()), "unexpected Task layout row"
    (output / "task-rows.inc").write_text("".join(f"    {{{off}, {size}}},\n" for off, size in rows))

    eb_table = re.search(
        r"static const struct M68KFieldMap shadow_fields_ExecBase\[\] = \{\n(.*?)\n\};",
        layouts,
        re.S,
    )
    assert eb_table, "m68kemu_shadow_layouts.h: ExecBase table not found"
    eb_rows = re.findall(r"^    SHADOW_FIELD\(\s*(\d+), ([124]), ExecBase, [\w.]+\),$", eb_table[1], re.M)
    assert eb_rows and len(eb_rows) + 1 == len(eb_table[1].splitlines()), "unexpected ExecBase layout row"
    (output / "execbase-rows.inc").write_text("".join(f"    {{{off}, {size}}},\n" for off, size in eb_rows))

    tasks_path = bridge / "m68kemu_tasks.c"
    task_fns = ("m68k_ts_find", "m68k_ts", "m68k_ts_main", "m68k_task_shadow")
    tasks_inc = "".join(extract_function(tasks_path, name) for name in task_fns)
    (output / "tasks.inc").write_text(tasks_inc)

    shadow_path = bridge / "m68kemu_shadow.c"
    stack_fns = ("m68k_task_stack", "m68k_set_child_stack")
    (output / "task-stack.inc").write_text(
        "".join(extract_function(shadow_path, name) for name in stack_fns)
    )
    shadow_text = shadow_path.read_text()
    eb_start = shadow_text.index("    const struct M68KStructLayout *layout = shadow_find_layout(\"ExecBase\");")
    end = shadow_text.index("    /* Library node fields */", eb_start)
    (output / "initial.inc").write_text(
        "static ULONG initial_execbase_projection(struct M68KEmuContext *ctx, ULONG m68k_base, void *native_sysbase)\n{\n"
        + shadow_text[eb_start:end]
        + "    return m68k_base;\n}\n"
    )

    thunks_path = bridge / "m68kemu_thunks.c"
    process_fns = ["shadow_register", "shadow_lookup", "shadow_remove",
                   "m68k_process_of", "thunk_exec_FindTask"]
    (output / "process.inc").write_text("".join(extract_function(thunks_path, name) for name in process_fns))


def run(args, output):
    root = args.source_root.resolve()
    bridge = root / BRIDGE
    prepare(bridge, output)
    if args.prepare_only:
        print(f"Prepared trapcode fixture in {output}")
        return 0

    moira = (args.moira_root or bridge / "Moira").resolve()
    if not (moira / "Moira/Moira.cpp").is_file():
        raise SystemExit(f"Moira source missing in {moira}. Use --moira-root to select the checkout.")

    binary = output / "test_trapcode"
    native_object = output / "test_trapcode_native.o"
    build_flags = [
        "-g", "-O0", "-I" + str(output), "-I" + str(bridge),
        "-I" + str(HERE.parent / "stubs"), "-idirafter", str(root / "compiler/include"),
    ]
    if args.sanitize:
        build_flags.extend(["-fsanitize=address,undefined", "-fno-sanitize-recover=all"])
    native_command = shlex.split(args.cc) + [
        "-std=c11", "-Wall", "-Wextra", "-Wno-unused-parameter", "-Wno-unused-function",
    ] + build_flags + [
        "-c", str(HERE / "test_trapcode_native.c"), "-o", str(native_object),
    ]
    subprocess.run(native_command, check=True)  # nosec B603 - developer-selected compiler argv
    command = shlex.split(args.cxx) + [
        "-std=c++20", "-Wall", "-Wextra", "-Wno-unused-parameter",
        "-isystem", str(moira),
    ] + build_flags + [
        str(HERE / "test_trapcode.cpp"), str(moira / "Moira/Moira.cpp"),
        str(moira / "Moira/MoiraDebugger.cpp"), str(native_object), "-o", str(binary),
    ]
    subprocess.run(command, check=True)  # nosec B603 - developer-selected compiler argv
    env = os.environ.copy()
    env.setdefault("ASAN_OPTIONS", "detect_leaks=0")
    return subprocess.run([str(binary)], env=env, timeout=20).returncode  # nosec B603 - just built above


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
    with tempfile.TemporaryDirectory(prefix="m68kemu-trapcode-") as output:
        return run(args, Path(output))


if __name__ == "__main__":
    raise SystemExit(main())
