#!/usr/bin/env python3
"""Offline negative CLI and mock JSON tests. Never open a character device."""
import json
import os
from pathlib import Path
import subprocess
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[1]
BINARY = Path(os.environ.get(
    "MODULAR_BOARD_RELAUNCH_BIN",
    ROOT / "build/modular_board_relaunch/modular_board_relaunch_native"))
TEST_BINARY = Path(os.environ.get(
    "MODULAR_BOARD_RELAUNCH_TEST_BIN",
    ROOT / "build/modular_board_relaunch/test_modular_board_relaunch"))
IMAGE = ("00001537\n12350513\n600005b7\n00a5a023\n"
         "0005a503\n00a5a223\n0000302b\n")


class RelaunchCli(unittest.TestCase):
    def setUp(self):
        directory = tempfile.TemporaryDirectory()
        self.addCleanup(directory.cleanup)
        self.image = Path(directory.name) / "sentinel.hex"
        self.image.write_text(IMAGE, encoding="ascii")

    def args(self):
        return ["--control-fd", "2147483646", "--ddr-fd", "2147483647",
                "--image", str(self.image), "--timeout-ms", "1", "--poll-budget", "1"]

    def invoke(self, args=None, pass_fds=()):
        p = subprocess.run([str(BINARY), *(self.args() if args is None else args)],
                           pass_fds=pass_fds, text=True, capture_output=True,
                           timeout=5, check=False)
        self.assertEqual(p.returncode, 2, p.stderr)
        self.assertEqual(len(p.stdout.splitlines()), 1)
        r = json.loads(p.stdout)
        self.assertEqual(r["result"], "FAIL")
        self.assertEqual(r["sessions"], [])
        for field in ("gpu_may_be_running", "uncertain", "may_have_outstanding",
                      "initial_valid", "reset_valid", "epoch_observed"):
            self.assertFalse(r[field], field)
        for field in ("old_memory_mask", "poison_valid_mask", "memory_valid_mask"):
            self.assertEqual(r[field], 0)
        return r

    def test_help(self):
        p = subprocess.run([str(BINARY), "--help"], text=True,
                           capture_output=True, timeout=5, check=False)
        self.assertEqual(p.returncode, 0)
        self.assertEqual(p.stdout, "")
        self.assertIn("pending9 ACKseq2", p.stderr)

    def test_missing_options(self):
        self.assertEqual(self.invoke([])["phase"], "arguments")

    def test_unknown_and_bypasses(self):
        for option in ("--device", "--ddr-offset", "--ddr-base", "--fixture", "--test",
                       "--force", "--reset", "--expected-pending"):
            with self.subTest(option=option):
                args = self.args(); args[0] = option
                self.assertEqual(self.invoke(args)["phase"], "arguments")

    def test_duplicate_and_equal_fds(self):
        for index, value in ((2, "--control-fd"), (3, "2147483646")):
            args = self.args(); args[index] = value
            self.assertEqual(self.invoke(args)["phase"], "arguments")

    def test_invalid_numbers(self):
        for index, value in ((1, "-1"), (1, "2147483648"), (1, "+3"), (1, "0x"),
                             (7, "0"), (7, "1001"), (7, "18446744073709551616"),
                             (9, "0"), (9, "1000001"), (9, "2junk")):
            with self.subTest(index=index, value=value):
                args = self.args(); args[index] = value
                self.assertEqual(self.invoke(args)["phase"], "arguments")

    def test_missing_and_extra_values(self):
        self.assertEqual(self.invoke(self.args()[:-1])["phase"], "arguments")
        self.assertEqual(self.invoke(self.args() + ["extra"])["phase"], "arguments")

    def test_missing_image_before_fds(self):
        self.image.unlink()
        self.assertEqual(self.invoke()["phase"], "image")

    def test_wrong_image_before_fds(self):
        self.image.write_text(IMAGE.replace("600005b7", "000015b7"), encoding="ascii")
        self.assertEqual(self.invoke()["phase"], "image")

    def test_malformed_images_before_fds(self):
        for image in ("", "garbage\n", IMAGE + "\n", IMAGE + "00000000\n",
                      IMAGE.replace("\n", "\r\n"), IMAGE[:-10]):
            with self.subTest(image=image):
                self.image.write_text(image, encoding="ascii")
                self.assertEqual(self.invoke()["phase"], "image")

    def test_exact_image_bad_fds(self):
        self.assertEqual(self.invoke()["phase"], "descriptors")

    def test_reordered_hex_options(self):
        args = self.args()
        args[1] = "0x7ffffffe"; args[3] = "0x7fffffff"
        args[7] = "0x1"; args[9] = "0x1"
        pairs = [args[i:i + 2] for i in range(0, len(args), 2)]
        self.assertEqual(self.invoke(sum(reversed(pairs), []))["phase"], "descriptors")

    def test_regular_fds_rejected_without_mapping(self):
        control = os.memfd_create("relaunch-control-negative", os.MFD_CLOEXEC)
        ddr = os.memfd_create("relaunch-ddr-negative", os.MFD_CLOEXEC)
        try:
            args = self.args(); args[1] = str(control); args[3] = str(ddr)
            self.assertEqual(self.invoke(args, (control, ddr))["phase"], "descriptors")
            self.assertEqual(os.fstat(control).st_size, 0)
            self.assertEqual(os.fstat(ddr).st_size, 0)
        finally:
            os.close(control); os.close(ddr)

    def test_built_image(self):
        self.assertEqual((ROOT / "build/modular_sentinel_ddr/modular_sentinel.hex")
                         .read_text(encoding="ascii"), IMAGE)

    def test_mock_json(self):
        p = subprocess.run([str(TEST_BINARY), "--json-fixtures"], text=True,
                           capture_output=True, timeout=5, check=False)
        self.assertEqual(p.returncode, 0, p.stderr)
        good, timeout, transport, poison = [json.loads(s) for s in p.stdout.splitlines()]
        self.assertEqual(good["result"], "PASS")
        self.assertEqual(good["initial_tuple"], [6, 9, 0x20000, 1, 0, 7])
        self.assertEqual(good["reset_tuple"], [0, 0, 0x30000, 1, 0, 7])
        self.assertEqual(good["old_snapshot_mask"], 15)
        self.assertEqual(good["old_snapshot_sequence"], 2)
        self.assertEqual(good["old_retired"], 7)
        self.assertEqual(good["old_memory_mask"], 3)
        self.assertEqual(good["old_memory"], [0x1123] * 2)
        self.assertEqual(good["poison"], [0xdeadc0de, 0xcafebabe])
        self.assertEqual(good["memory"], [0x1123] * 2)
        self.assertEqual(good["snapshot_sequence"], 5)
        self.assertEqual(good["retired"], 7)
        self.assertEqual(good["completion_status"], 6)
        self.assertEqual(good["completion_pending"], 1)
        self.assertFalse(good["epoch_observed"])
        self.assertEqual(len(good["sessions"]), 6)
        self.assertEqual([s["writes"] for s in good["sessions"]], [0, 0, 1, 2, 32, 0])
        self.assertTrue(all(s["suppressed_irq_clears"] == 0 for s in good["sessions"]))
        self.assertEqual(sum(s["reads"] for s in good["sessions"]), 116)
        self.assertEqual(timeout["phase"], "wait")
        self.assertTrue(timeout["gpu_may_be_running"])
        self.assertFalse(timeout["uncertain"])
        self.assertFalse(timeout["may_have_outstanding"])
        self.assertEqual(timeout["memory_valid_mask"], 0)
        self.assertEqual(len(timeout["sessions"]), 5)
        self.assertTrue(transport["uncertain"])
        self.assertTrue(transport["may_have_outstanding"])
        self.assertEqual(transport["phase"], "old_memory")
        self.assertEqual(transport["sessions"][-1]["reads"], 2)
        self.assertEqual(poison["phase"], "poison")
        self.assertEqual(poison["sessions"][-1]["writes"], 1)


if __name__ == "__main__":
    unittest.main()