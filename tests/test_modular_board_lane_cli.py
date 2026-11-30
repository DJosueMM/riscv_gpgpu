"""Offline only: help/preflight rejection, rejected regular memfds, fixture JSON."""
import json
import os
from pathlib import Path
import subprocess
import unittest

ROOT = Path(__file__).resolve().parents[1]
BIN = Path(os.environ.get("MODULAR_BOARD_LANE_BIN", ROOT / "build/modular_board_lane/modular_board_lane_native"))
TEST = Path(os.environ.get("MODULAR_BOARD_LANE_TEST_BIN", ROOT / "build/modular_board_lane/test_modular_board_lane"))


class LaneCLI(unittest.TestCase):
    def run_cli(self, args, pass_fds=()):
        p = subprocess.run([str(BIN), *args], capture_output=True, text=True,
                           pass_fds=pass_fds, timeout=30)
        self.assertEqual(p.returncode, 2, p.stderr)
        r = json.loads(p.stdout)
        self.assertEqual(r["result"], "FAIL")
        self.assertFalse(r["epoch_observed"])
        self.assertFalse(r["lane_distinct_proven"])
        self.assertEqual(r["sessions"], [])
        return r

    def args(self):
        return ["--control-fd", "99998", "--ddr-fd", "99999", "--timeout-ms", "1", "--poll-budget", "3"]

    def test_help(self):
        p = subprocess.run([str(BIN), "--help"], capture_output=True, text=True, timeout=10)
        self.assertEqual(p.returncode, 0)
        self.assertIn("NOT lane-distinct", p.stdout)

    def test_missing(self):
        for n in range(8):
            with self.subTest(n=n): self.assertEqual(self.run_cli(self.args()[:n])["phase"], "arguments")

    def test_options(self):
        for option in ["--image", "--mapping", "--fixture", "--force", "--ddr-fd"]:
            a = self.args(); a[0] = option
            with self.subTest(option=option): self.assertEqual(self.run_cli(a)["phase"], "arguments")

    def test_numbers(self):
        for index in [1, 3, 5, 7]:
            for value in ["-1", "+1", "", " 1", "1x", "0X1", "18446744073709551616"]:
                a = self.args(); a[index] = value
                with self.subTest(index=index, value=value): self.run_cli(a)

    def test_bounds(self):
        for index, values in [(1,["2147483648"]),(3,["2147483648","99998"]),
                              (5,["0","1001"]),(7,["0","1000001"])]:
            for value in values:
                a = self.args(); a[index] = value
                self.assertEqual(self.run_cli(a)["phase"], "arguments")

    def test_closed_descriptors(self):
        self.assertEqual(self.run_cli(self.args())["phase"], "descriptors")

    def test_regular_descriptors_never_mapped(self):
        a = os.memfd_create("lane-rejected-control")
        b = os.memfd_create("lane-rejected-ddr")
        try:
            args = self.args(); args[1] = str(a); args[3] = str(b)
            self.assertEqual(self.run_cli(args, (a,b))["phase"], "descriptors")
        finally:
            os.close(a); os.close(b)

    def fixtures(self):
        p = subprocess.run([str(TEST), "--json-fixtures"], capture_output=True, text=True, timeout=30)
        self.assertEqual(p.returncode, 0, p.stderr)
        return [json.loads(s) for s in p.stdout.splitlines()]

    def test_pass_fixture(self):
        r = self.fixtures()[0]
        self.assertEqual(r["result"], "PASS")
        self.assertEqual(r["initial_tuple"], [6,9,5<<16,1,0,7])
        self.assertEqual((r["old_snapshot_sequence"],r["old_retired"]), (5,7))
        self.assertEqual(r["old_memory"], [0x1123]*2)
        self.assertFalse(r["gpu_may_be_running"])
        self.assertEqual(len(r["sessions"]), 30)
        self.assertFalse(r["lane_distinct_proven"])
        self.assertEqual(r["mode"], "shared_address_mask_only")
        for n, mask in enumerate([1,2,4,8,5,10,15]):
            v = r["runs"][n]
            self.assertTrue(v["ok"])
            self.assertEqual(v["mask"], mask)
            self.assertEqual((v["snapshot_sequence"],v["retired"]), (8+3*n,8))
            self.assertEqual(v["expected"],v["actual"])
            self.assertEqual(v["actual_valid"], 0x3fff)
            self.assertEqual(v["actual"][:2], [0x1123]*2)
            self.assertEqual((v["actual"][6],v["actual"][10]), (0x321,0x322))
            for i in range(2,14):
                self.assertEqual(v["poisoned"][i], 0xd0000000 | (n<<16) | (i*0x101))
                if i not in (6,10): self.assertEqual(v["actual"][i],v["poisoned"][i])

    def test_failure_fixtures(self):
        _, timeout, transport, guard = self.fixtures()
        for r in [timeout,transport,guard]: self.assertEqual(r["result"], "FAIL")
        self.assertTrue(timeout["gpu_may_be_running"])
        self.assertFalse(timeout["runs"][0]["snapshot_valid"])
        self.assertTrue(transport["uncertain"])
        self.assertTrue(transport["may_have_outstanding"])
        self.assertFalse(guard["gpu_may_be_running"])
        self.assertEqual(guard["runs"][0]["actual_valid"],7)


if __name__ == "__main__":
    unittest.main()