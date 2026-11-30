#!/usr/bin/env python3
"""Negative executable fixtures ONLY: no character devices, mmap, fork workers or board.

Set MODULAR_BOARD_SENTINEL_BIN to the independently built native executable.
"""
import json
import os
from pathlib import Path
import subprocess
import tempfile
import unittest


ROOT = Path(__file__).resolve().parents[1]
BINARY = Path(os.environ.get(
    "MODULAR_BOARD_SENTINEL_BIN",
    ROOT / "build/modular_board_sentinel/modular_board_sentinel_native"))
TEST_BINARY = Path(os.environ.get(
    "MODULAR_BOARD_SENTINEL_TEST_BIN",
    ROOT / "build/modular_board_sentinel/test_modular_board_sentinel"))
IMAGE = ("00001537\n12350513\n600005b7\n00a5a023\n"
         "0005a503\n00a5a223\n0000302b\n")


class SentinelCli(unittest.TestCase):
    def setUp(self):
        self.directory = tempfile.TemporaryDirectory()
        self.addCleanup(self.directory.cleanup)
        self.image = Path(self.directory.name) / "sentinel.hex"
        self.image.write_text(IMAGE, encoding="ascii")

    def args(self):
        return ["--control-fd", "2147483646", "--ddr-fd", "2147483647",
                "--image", str(self.image), "--timeout-ms", "1", "--poll-budget", "1"]

    def invoke(self, args=None, *, pass_fds=()):
        process = subprocess.run([str(BINARY), *(self.args() if args is None else args)],
                                 pass_fds=pass_fds, text=True, capture_output=True,
                                 timeout=5, check=False)
        self.assertEqual(process.returncode, 2, process.stderr)
        self.assertEqual(len(process.stdout.splitlines()), 1)
        result = json.loads(process.stdout)
        self.assertEqual(result["result"], "FAIL")
        self.assertEqual(result["sessions"], [])
        self.assertFalse(result["gpu_may_be_running"])
        self.assertFalse(result["uncertain"])
        self.assertEqual(result["memory_valid_mask"], 0)
        return result, process.stderr

    def test_help(self):
        p = subprocess.run([str(BINARY), "--help"], text=True, capture_output=True,
                           timeout=5, check=False)
        self.assertEqual(p.returncode, 0)
        self.assertEqual(p.stdout, "")
        self.assertIn("--ddr-fd", p.stderr)

    def test_missing_options(self):
        result, _ = self.invoke([])
        self.assertEqual(result["phase"], "arguments")

    def test_unknown_option(self):
        args = self.args(); args[0] = "--device"
        result, _ = self.invoke(args)
        self.assertEqual(result["phase"], "arguments")

    def test_no_offset_or_fixture_bypass(self):
        for option in ("--ddr-offset", "--ddr-base", "--test", "--fixture"):
            with self.subTest(option=option):
                args = self.args(); args[0] = option
                self.assertEqual(self.invoke(args)[0]["phase"], "arguments")

    def test_duplicate(self):
        args = self.args(); args[2] = "--control-fd"
        self.assertEqual(self.invoke(args)[0]["phase"], "arguments")

    def test_invalid_numeric(self):
        for index, value in ((1, "-1"), (1, "2147483648"), (7, "0"),
                             (7, "1001"), (9, "1000001"), (9, "2junk")):
            with self.subTest(index=index, value=value):
                args = self.args(); args[index] = value
                self.assertEqual(self.invoke(args)[0]["phase"], "arguments")

    def test_missing_image_before_bad_fds(self):
        self.image.unlink()
        self.assertEqual(self.invoke()[0]["phase"], "image")

    def test_malformed_image_before_bad_fds(self):
        self.image.write_text("not hex\n", encoding="ascii")
        self.assertEqual(self.invoke()[0]["phase"], "image")

    def test_unexpected_image_before_bad_fds(self):
        self.image.write_text(IMAGE.replace("600005b7", "000015b7"), encoding="ascii")
        self.assertEqual(self.invoke()[0]["phase"], "image")

    def test_exact_image_then_bad_fds(self):
        result, stderr = self.invoke()
        self.assertEqual(result["phase"], "descriptors")
        self.assertIn("character device", stderr)

    def test_memfd_rejected_without_mapping(self):
        control = os.memfd_create("sentinel-control-negative", os.MFD_CLOEXEC)
        ddr = os.memfd_create("sentinel-ddr-negative", os.MFD_CLOEXEC)
        try:
            args = self.args(); args[1] = str(control); args[3] = str(ddr)
            result, stderr = self.invoke(args, pass_fds=(control, ddr))
            self.assertEqual(result["phase"], "descriptors")
            self.assertIn("character device", stderr)
            self.assertEqual(os.fstat(control).st_size, 0)
            self.assertEqual(os.fstat(ddr).st_size, 0)
        finally:
            os.close(control)
            os.close(ddr)

    def test_built_artifact_exact(self):
        # Offline regular-file read; never opens a device or invokes the runner.
        self.assertEqual((ROOT / "build/modular_sentinel_ddr/modular_sentinel.hex")
                         .read_text(encoding="ascii"), IMAGE)

    def test_mock_result_json(self):
        p = subprocess.run([str(TEST_BINARY), "--json-fixtures"], text=True,
                           capture_output=True, timeout=5, check=False)
        self.assertEqual(p.returncode, 0, p.stderr)
        success, timeout, failed_transport, failed_poison = [
            json.loads(line) for line in p.stdout.splitlines()]
        self.assertEqual(success["result"], "PASS")
        self.assertEqual(success["retired"], 7)
        self.assertEqual(success["snapshot_sequence"], 2)
        self.assertEqual(success["memory"], [0x1123, 0x1123])
        self.assertEqual(success["poison"], [0xdead, 0xbeef])
        self.assertEqual(len(success["sessions"]), 4)
        self.assertEqual(success["sessions"][0]["observed"],
                         [0x4d435301, 0x10000, 15, 0x4c445231, 0, 0, 0, 0, 0, 0])
        self.assertEqual(success["sessions"][2]["suppressed_irq_clears"], 1)
        self.assertTrue(timeout["gpu_may_be_running"])
        self.assertFalse(timeout["uncertain"])
        self.assertFalse(timeout["may_have_outstanding"])
        self.assertEqual(timeout["phase"], "wait")
        self.assertEqual(len(timeout["sessions"]), 3)
        self.assertEqual(timeout["memory_valid_mask"], 0)
        self.assertTrue(failed_transport["uncertain"])
        self.assertTrue(failed_transport["may_have_outstanding"])
        self.assertGreater(failed_transport["sessions"][-1]["worker_pid"], 0)
        self.assertEqual(failed_transport["phase"], "poison")
        self.assertEqual(failed_poison["error"], "poison_readback_mismatch")
        self.assertEqual(failed_poison["sessions"][-1]["writes"], 1)


if __name__ == "__main__":
    unittest.main()