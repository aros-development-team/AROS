#!/usr/bin/env python3
"""Exercise ESP32-P4 build profiles and the Guition OTA partition table."""
import contextlib
import csv
import importlib.util
import io
import json
import tempfile
import unittest
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
TOOLS = ROOT / "tools"
PROFILE_PATH = TOOLS / "check-build-profile.py"
TABLE = ROOT / "bootloader/boards/jc1060p470c/partition-table-ab.csv"
BOARD = "jc1060p470c-v2"


def load_tool(name, path):
    spec = importlib.util.spec_from_file_location(name, path)
    module = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(module)
    return module


PROFILE_TOOL = load_tool("check_build_profile", PROFILE_PATH)


class BuildProfileTests(unittest.TestCase):
    def invoke(self, build, *arguments):
        with contextlib.redirect_stdout(io.StringIO()), contextlib.redirect_stderr(io.StringIO()):
            try:
                PROFILE_TOOL.main([str(build), BOARD, *arguments])
            except SystemExit as error:
                return error.code
        return 0

    def test_legacy_invocation_and_profile_means_16_mib(self):
        with tempfile.TemporaryDirectory() as temporary:
            build = Path(temporary)
            self.assertEqual(self.invoke(build), 0)
            self.assertNotEqual(self.invoke(Path(temporary) / "alt", "--flash-mib", "8"), 0)
            identity = json.loads((build / "config/esp32p4-build-profile.json").read_text())
            self.assertEqual(identity, {"board": BOARD, "flash_mib": 16})

    def test_legacy_markers_match_only_the_16_mib_default(self):
        with tempfile.TemporaryDirectory() as temporary:
            build = Path(temporary)
            marker = build / "config/esp32p4-build-profile.json"
            marker.parent.mkdir()
            marker.write_text(json.dumps({"board": BOARD}))
            self.assertEqual(self.invoke(build), 0)
            self.assertNotEqual(self.invoke(build, "--flash-mib", "8"), 0)

            marker.write_text(json.dumps({"board": BOARD, "flash_layout": "ab"}))
            self.assertEqual(self.invoke(build, "ab"), 0)
            self.assertNotEqual(self.invoke(build, "ab", "--flash-mib", "32"), 0)

    def test_ab_flash_capacity_is_part_of_build_identity(self):
        for capacity in (8, 16, 32):
            with self.subTest(capacity=capacity), tempfile.TemporaryDirectory() as temporary:
                build = Path(temporary)
                self.assertEqual(self.invoke(build, "ab", "--flash-mib", str(capacity)), 0)
                identity = json.loads((build / "config/esp32p4-build-profile.json").read_text())
                self.assertEqual(identity, {
                    "board": BOARD, "flash_layout": "ab", "flash_mib": capacity})
                changed = 32 if capacity != 32 else 8
                self.assertNotEqual(
                    self.invoke(build, "ab", "--flash-mib", str(changed)), 0)


class OtaLayoutTests(unittest.TestCase):
    def test_distribution_ota_slots_and_persistent_volumes(self):
        with TABLE.open() as stream:
            partitions = list(csv.reader(line for line in stream if not line.startswith("#")))
        entries = {row[0].strip(): (row[1].strip(), row[2].strip(),
                                    int(row[3], 0), int(row[4], 0))
                   for row in partitions}
        self.assertEqual(len(entries), len(partitions))
        self.assertEqual([entry for entry in entries.values() if entry[0] == "app"],
                         [("app", "ota_0", 0x40000, 0x480000),
                          ("app", "ota_1", 0x4c0000, 0x480000)])
        self.assertEqual(entries["otadata"][2:], (0x28000, 0x2000))
        self.assertEqual(entries["recovery"], ("0x41", "0x00", 0x940000, 0x640000))
        self.assertEqual(sum(entries["ota_1"][2:]), entries["recovery"][2])
        self.assertNotIn("DEVELOP", entries)
        self.assertEqual(entries["arosenv"][2:], (0xf80000, 0x80000))
        self.assertFalse(any(entry[0] == "0x40" for entry in entries.values()))
        ranges = sorted((offset, offset + size) for _, _, offset, size in entries.values())
        self.assertLessEqual(ranges[-1][1], 16 * 1024 * 1024)
        for (_, end), (start, _) in zip(ranges, ranges[1:]):
            self.assertLessEqual(end, start)

if __name__ == "__main__":
    unittest.main()
