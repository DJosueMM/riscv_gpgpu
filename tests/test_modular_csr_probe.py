"""Executable tests with anonymous files only; never open devices or SSH."""
import json
import os
import struct
import subprocess
import unittest

PROBE = os.environ.get("MODULAR_CSR_PROBE")


@unittest.skipUnless(PROBE, "MODULAR_CSR_PROBE executable required")
class ProbeTests(unittest.TestCase):
    def run_probe(self, fd, *, offset=0, base=0xA0000000, extra=None):
        args = [PROBE, "--fd", str(fd), "--offset", str(offset), "--bytes", "65536",
                "--base", str(base), "--timeout-ms", "1000"]
        if extra:
            args = extra(args)
        return subprocess.run(args, pass_fds=(fd,), capture_output=True, text=True, timeout=10)

    def fixture(self, offset=0):
        fd = os.memfd_create("csr-probe-fixture")
        self.addCleanup(os.close, fd)
        os.ftruncate(fd, offset + 65536)
        for address, value in {0: 0x4D435301, 4: 0x10000, 8: 15,
                               0x18: 0x10000, 0x100: 0x4C445231}.items():
            os.pwrite(fd, struct.pack("<I", value), offset + address)
        return fd

    def test_identity_and_no_writes(self):
        fd = self.fixture()
        before = os.pread(fd, 65536, 0)
        result = self.run_probe(fd)
        self.assertEqual(result.returncode, 0, result.stderr)
        data = json.loads(result.stdout)
        self.assertEqual(data["result"], "CSR_IDENTITY_MATCH")
        self.assertFalse(data["runtime_approval"])
        self.assertFalse(data["uncertain"])
        self.assertEqual(data["id"], 0x4D435301)
        self.assertEqual(os.pread(fd, 65536, 0), before)

    def test_busy_is_reported_not_reset(self):
        fd = self.fixture()
        os.pwrite(fd, struct.pack("<I", 1), 12)
        result = self.run_probe(fd)
        self.assertEqual(result.returncode, 0, result.stderr)
        self.assertEqual(json.loads(result.stdout)["status"], 1)
        self.assertEqual(os.pread(fd, 4, 12), struct.pack("<I", 1))

    def test_explicit_file_offset_and_high_bus_base(self):
        offset = os.sysconf("SC_PAGESIZE")
        result = self.run_probe(self.fixture(offset), offset=offset, base=0x100000000)
        self.assertEqual(result.returncode, 0, result.stderr)

    def test_identity_mismatches(self):
        for address in (0, 4, 0x100):
            with self.subTest(address=address):
                fd = self.fixture()
                os.pwrite(fd, b"\0" * 4, address)
                result = self.run_probe(fd)
                self.assertEqual(result.returncode, 3)
                data = json.loads(result.stdout)
                self.assertFalse(data["uncertain"])
                self.assertEqual(data["identity_valid_mask"], 15)
                key = {0: "observed_id", 4: "observed_version", 0x100: "observed_loader_id"}[address]
                self.assertEqual(data[key], 0)
                self.assertEqual(data["observed_capabilities"], 15)

    def test_missing_capabilities(self):
        fd = self.fixture()
        os.pwrite(fd, b"\0" * 4, 8)
        self.assertEqual(self.run_probe(fd).returncode, 3)

    def test_bad_arguments(self):
        fd = self.fixture()
        for index, value in ((2, "-1"), (2, "2147483648"), (4, "0x"),
                             (6, "256"), (8, "3"), (8, "0xffffffffffff0001"),
                             (10, "0"), (10, "1001"), (10, "3garbage"),
                             (10, "18446744073709551616"), (1, "--base")):
            with self.subTest(index=index, value=value):
                def change(args):
                    args[index] = value
                    return args
                self.assertEqual(self.run_probe(fd, extra=change).returncode, 2)

    def test_missing_arguments(self):
        result = subprocess.run([PROBE], capture_output=True, timeout=10)
        self.assertEqual(result.returncode, 2)

    def test_help_does_not_map(self):
        result = subprocess.run([PROBE, "--help"], capture_output=True, timeout=10)
        self.assertEqual(result.returncode, 0)

    def test_closed_descriptor(self):
        fd = self.fixture()
        result = self.run_probe(fd, extra=lambda args: args[:2] + ["2147483647"] + args[3:])
        self.assertEqual(result.returncode, 4)

    def test_unaligned_mapping_rejected(self):
        self.assertEqual(self.run_probe(self.fixture(), offset=1).returncode, 4)

    def test_sigbus_preserves_uncertainty(self):
        fd = self.fixture()
        os.ftruncate(fd, 0)
        result = self.run_probe(fd)
        self.assertEqual(result.returncode, 3)
        data = json.loads(result.stdout)
        self.assertTrue(data["uncertain"])
        self.assertTrue(data["may_have_outstanding"])
        self.assertEqual(data["identity_valid_mask"], 0)
        self.assertEqual(data["last_address"], 0xA0000000)


if __name__ == "__main__":
    unittest.main()