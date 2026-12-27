#!/usr/bin/env python3
"""Compile production DWMAC lifecycle functions with the host DMA model."""

from pathlib import Path
import os
import re
import shlex
# This host test runs the developer's compiler and its generated test binary.
import subprocess  # nosec B404
import tempfile


TESTS = Path(__file__).resolve().parent
DWMAC = TESTS.parent

UNIT_FUNCTIONS = (
    "gmac3_dma_range_fits",
    "dwmac_next_index",
    "dwmac_transmit",
    "DWMAC_TXIntF",
    "DWMAC_TXComplete",
    "DWMAC_IntHandlerF",
    "DWMAC_GoOnline",
    "DWMAC_GoOffline",
    "DWMAC_DeleteUnit",
)


def extract_function(source: str, name: str) -> str:
    """Take a column-zero production definition through its closing brace."""
    for line_match in re.finditer(
        rf"(?m)^[^\n]*\b{name}\s*(?:\(|,)[^\n]*$", source
    ):
        start = line_match.start()
        line = line_match.group()
        if line.startswith(("/*", "*", "//")):
            continue
        if line.rstrip().endswith(";"):
            continue
        if not line.startswith(("static ", "void ", "BOOL ", "ULONG ")):
            continue
        opening = source.find("{", line_match.end())
        semicolon = source.find(";", line_match.end())
        if opening < 0 or (semicolon >= 0 and semicolon < opening):
            continue
        end = source.find("\n}\n", opening)
        if end < 0:
            end = source.find("\n}", opening)
        if end < 0:
            raise ValueError(f"unclosed production function {name}")
        return source[start : end + 2]
    raise ValueError(f"could not locate production function {name}")


def main() -> None:
    unit_source = (DWMAC / "dwmac_unit.c").read_text()
    unit = "\n\n".join(
        extract_function(unit_source, name) for name in UNIT_FUNCTIONS
    )
    handler = (DWMAC / "dwmac_handler.c").read_text()
    commands = "\n\n".join(extract_function(handler, name) for name in ("CmdWrite", "CmdOnline"))
    wrappers = """
BOOL lifecycle_check_dma_range(IPTR address, ULONG bytes)
{
    return gmac3_dma_range_fits(address, bytes);
}
BOOL lifecycle_cmd_write(struct DWMACBase *base, struct IOSana2Req *req)
{
    return CmdWrite(base, req);
}
BOOL lifecycle_cmd_online(struct DWMACBase *base, struct IOSana2Req *req)
{
    return CmdOnline(base, req);
}
void lifecycle_run_tx_softint(struct DWMACUnit *unit)
{
    (void)DWMAC_TXIntF(unit);
}
void lifecycle_run_irq(struct DWMACUnit *unit)
{
    (void)DWMAC_IntHandlerF(unit);
}
"""

    with tempfile.TemporaryDirectory(prefix="dwmac-lifecycle-") as temp_dir:
        temp = Path(temp_dir)
        unit_c = temp / "lifecycle_unit.c"
        binary = temp / "lifecycle_test"
        unit_c.write_text(
            '#include "lifecycle_harness.h"\n\n'
            + '#include "dwmac_gmac3.c"\n\n'
            + unit
            + "\n\n"
            + commands
            + "\n\n"
            + wrappers
        )
        compiler = shlex.split(os.environ.get("CC", "cc"))
        subprocess.run(  # nosec B603
            compiler
            + [
                "-std=c11",
                "-O1",
                "-Wall",
                "-Wextra",
                "-Wno-unused-parameter",
                "-I",
                str(TESTS),
                "-I",
                str(DWMAC),
                str(unit_c),
                str(TESTS / "lifecycle_harness.c"),
                "-o",
                str(binary),
            ],
            check=True,
        )
        subprocess.run([str(binary)], check=True)  # nosec B603


if __name__ == "__main__":
    main()
