#!/usr/bin/env python3
"""Exercise the graphics pen thunks and context teardown against native stubs."""
# Copyright (C) 2026, The AROS Development Team. All rights reserved.
# Author: Michele Dipace (@kaffeine1)

import argparse
import os
from pathlib import Path
import re
import shlex
import subprocess  # nosec B404 - the developer selects the compiler
import tempfile

from run_openlibrary_versions import extract_function


def extract_sources(bridge):
    parts = []
    routes = {}
    for suffix, filename in (("_gen", "m68kemu_thunks_gen.c"), ("_manual", "m68kemu_thunks.c")):
        source = (bridge / filename).read_text()
        for library in ("graphics", "intuition"):
            table = re.search(r"^const struct M68KThunkEntry m68kemu_thunks_" + library
                              + suffix + r"\[\] = \{(.*?)^\};", source, re.M | re.S)
            routes.update({(library, int(slot)): (name, source, filename)
                           for slot, name in re.findall(r"\{\s*(\d+),\s*(\w+)\s*\}", table[1])})
        if suffix == "_manual":
            parts.extend(extract_function(source, name, filename)
                         for name in ("pens_forget", "pen_obtained", "m68k_pens_cleanup")
                         if re.search(r"^(?:static )?void " + name + r"\(", source, re.M))

    names = []
    for route in (("graphics", 840), ("graphics", 948), ("graphics", 954), ("graphics", 576),
                  ("intuition", 66), ("intuition", 78)):
        name, source, filename = routes[route]
        parts.append(extract_function(source, name, filename))
        names.append(name)
    memory = "m68kemu_memory.c"
    parts.append(extract_function((bridge / memory).read_text(), "M68KEmu_DestroyContext", memory))
    parts.append("static IPTR (*const fixture_thunks[])(struct M68KEmuContext *, void *) = {"
                 + ", ".join(names) + "};")
    return "\n".join(parts)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--source-root", type=Path, default=Path(__file__).resolve().parents[5])
    parser.add_argument("--cc", default=os.environ.get("CC", "cc"))
    parser.add_argument("--sanitize", action="store_true")
    args = parser.parse_args()
    with tempfile.TemporaryDirectory(prefix="m68kemu-release-pens-") as directory:
        out = Path(directory)
        header_text = (args.source_root / "rom/m68kemu/m68kemu_intern.h").read_text()
        m = re.search(r"^[ \t]*#define[ \t]+M68KEMU_MAX_PENS[ \t]+(\d+)", header_text, re.M)
        max_pens = int(m.group(1)) if m else 32
        (out / "release_pens_defs.inc").write_text(f"#define M68KEMU_MAX_PENS {max_pens}\n")
        (out / "release_pens.inc").write_text(extract_sources(args.source_root / "rom/m68kemu"))
        executable = out / "test_release_pens"
        command = shlex.split(args.cc) + ["-std=gnu11", "-Wall", "-Wextra", "-Werror",
                                         "-Wno-unused-parameter", "-Wno-unused-function",
                                         "-g", "-O1", "-I", str(out),
                                         str(Path(__file__).with_name("test_release_pens.c")),
                                         "-o", str(executable)]
        if args.sanitize:
            command += ["-fsanitize=address,undefined", "-fno-sanitize-recover=all"]
        subprocess.run(command, check=True)  # nosec B603
        return subprocess.run([str(executable)]).returncode  # nosec B603


if __name__ == "__main__":
    raise SystemExit(main())
