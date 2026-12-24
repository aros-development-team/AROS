#!/usr/bin/env python3

import os
import pathlib
# This host test runs the developer's compiler and local tools.
import subprocess  # nosec B404
import tempfile


TEST_DIR = pathlib.Path(__file__).resolve().parent
REPO = TEST_DIR.parents[5]
DWMAC = REPO / "workbench/devs/networks/dwmac"
FDT_DIR = REPO / "arch/all-native/linklibs/fdt"
INCLUDE = TEST_DIR / "include"


def run(command, cwd=None):
    subprocess.run(command, check=True, cwd=cwd)  # nosec B603


def main():
    compiler = os.environ.get("CC", "clang")
    fixtures = [
        "p4_baseline",
        "two_phys",
        "ambiguous_phys",
        "disabled_phy_fallback",
        "invalid_phy_address",
        "bad_irq_cells",
        "bad_p4_irq_parent",
        "bad_p4_clic_cells",
        "dwmac4",
        "dwmac4_phy_fallback",
        "dwmac4_no_irq",
        "dwmac5",
        "disabled_5_to_4_fallback",
        "generic_gmac3",
        "invalid_phy_handle",
        "phy_handle_not_mdio",
        "disabled_phy_handle",
        "bad_p4_range",
        "short_p4_range",
        "dwmac4_external_phy_handle",
        "dwmac4_malformed_phy_handle",
        "p4_mii_default_speed",
        "p4_nested_bus",
        "p4_nested_short_window",
    ]

    with tempfile.TemporaryDirectory(prefix="dwmac-discovery-") as temp_name:
        temp = pathlib.Path(temp_name)
        output = temp / "discovery_test"
        run([
            compiler,
            "-std=gnu99",
            "-Wall",
            "-Wextra",
            "-Wno-unused-variable",
            "-I", str(INCLUDE),
            "-I", str(FDT_DIR / "include"),
            "-I", str(TEST_DIR),
            "-include", str(TEST_DIR / "support.h"),
            str(DWMAC / "dwmac_dt.c"),
            str(FDT_DIR / "fdt.c"),
            str(TEST_DIR / "discovery_test.c"),
            "-o", str(output),
        ])

        compiled = []
        for fixture in fixtures:
            dtb = temp / f"{fixture}.dtb"
            run(["dtc", "-I", "dts", "-O", "dtb",
                 "-i", str(TEST_DIR), "-o", str(dtb),
                 str(TEST_DIR / f"{fixture}.dts")], cwd=TEST_DIR)
            compiled.append(str(dtb))

        run([str(output), *compiled])


if __name__ == "__main__":
    main()
