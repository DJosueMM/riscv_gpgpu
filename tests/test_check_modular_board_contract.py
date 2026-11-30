"""Synthetic offline fixtures only: no board, live maps or build tools."""

import contextlib
import hashlib
import importlib.util
import io
import json
import os
from pathlib import Path
import subprocess
import sys
import tempfile
import unittest
from unittest import mock


ROOT = Path(__file__).resolve().parents[1]
SCRIPT = ROOT / "scripts/check_modular_board_contract.py"
SPEC = importlib.util.spec_from_file_location("board_preflight", SCRIPT)
checker = importlib.util.module_from_spec(SPEC)
SPEC.loader.exec_module(checker)


def runtime_fixture(digest):
    return {
        "schema_version": 1, "platform": "kv260_modular", "experimental_abi": True,
        "expected_ids": {"id": 1296257793, "version": 65536, "caps": 31},
        "control_base": "0xA0000000", "data_base": "0x60000000", "data_limit": "0x63ffffff",
        "exclusive_owner_confirmed": True, "boot_ps_configuration_verified": True,
        "fpga_image_identity_verified": True, "mapping_policy_verified": True,
        "transport_calls_bounded": True, "cpu_mapping": "uncached",
        "reset_policy": "startup_or_drained_only", "bitstream_sha256": digest,
    }


def reserved_fixture():
    return {"schema_version": 1, "ranges": [
        {"base": "0x60000000", "size": "0x04000000", "no_map": True, "owner": "modular_gpgpu"}
    ]}


IOMEM = "40000000-7fffffff : System RAM\n  60000000-63ffffff : Reserved\n"


class PreflightTests(unittest.TestCase):
    def setUp(self):
        self.temp = tempfile.TemporaryDirectory()
        self.addCleanup(self.temp.cleanup)
        self.root = Path(self.temp.name)
        self.artifact = self.root / "fixture.bit"
        # Deliberately not a .bit parser fixture: bytes are only hashed.
        self.artifact.write_bytes(b"synthetic offline artifact, not a deployable bitstream\n")
        self.digest = hashlib.sha256(self.artifact.read_bytes()).hexdigest()
        self.runtime = runtime_fixture(self.digest)
        self.reserved = reserved_fixture()
        self.summary = (
            "result=PASS_IMPLEMENTED\nimplementation=PASS_ROUTED\nbitstream=GENERATED\n"
            "part=xck26-sfvc784-2LV-c\ncontrol_base=0xA0000000\n"
            "memory_base=0x60000000\nmemory_limit=0x63ffffff\n"
            f"bitstream_sha256={self.digest}\nboard_access=NONE\n"
        )
        self.args = []
        for flag, name, text in (
            ("--iomem", "iomem.txt", IOMEM),
            ("--reserved-memory-json", "reserved.json", json.dumps(self.reserved)),
            ("--platform-summary", "summary.txt", self.summary),
            ("--runtime-contract-json", "runtime.json", json.dumps(self.runtime)),
        ):
            path = self.root / name
            path.write_text(text)
            self.args.extend((flag, str(path)))
        self.args.extend(("--bitstream", str(self.artifact)))

    def run_check(self, args=None):
        output = io.StringIO()
        with contextlib.redirect_stdout(output):
            code = checker.main(self.args if args is None else args)
        result = json.loads(output.getvalue())
        self.assertTrue(result["hardware_validation_required"])
        self.assertIs(result["board_operation_approved"], False)
        self.assertIn("self-reported", result["runtime_assertions"])
        return code, result

    def reject(self, callback, value):
        with self.assertRaises(checker.ContractError):
            callback(value)

    def test_consistent_package_is_never_ready_or_approved(self):
        code, report = self.run_check()
        self.assertEqual(code, 0)
        self.assertEqual(report["status"], "OFFLINE_CONTRACT_CONSISTENT")
        self.assertEqual(report["blockers"], [])
        self.assertIn("do not authenticate provenance", report["scope"])

    def test_iomem_valid_roots_enclosing_ranges_and_unrelated_children(self):
        for text in (
            "60000000-63ffffff : reserved\n",
            IOMEM,
            IOMEM + "  64000000-640000ff : unrelated device\n",
            "40000000-7fffffff : System RAM\n    5fffffff-64000000 : Reserved\n",
            "00000000-00000fff : Reserved\n" + IOMEM,
            IOMEM + "100000000-1ffffffff : System RAM\n",
            "\n" + IOMEM.upper() + "\n",
        ):
            with self.subTest(text=text):
                checker.check_iomem(text)

    def test_iomem_fails_closed(self):
        for text in (
            "", "not an iomem map", "00000000-00000000 : System RAM\n",
            "00000000-00000000 : Reserved\n" + IOMEM,
            "40000000-7fffffff : System RAM\n",
            "60000000-61ffffff : Reserved\n62000000-63ffffff : Reserved\n",
            "60000001-63ffffff : Reserved\n", "60000000-63fffffe : Reserved\n",
            IOMEM + "    60001000-60001fff : driver\n",
            IOMEM + "    60001000-60001fff : Reserved\n",
            IOMEM + "    60000000-63ffffff : Reserved\n",
            IOMEM + "60000000-63ffffff : alias\n",
            "40000000-7fffffff : driver\n  60000000-63ffffff : Reserved\n",
            "60000000-63ffffff : Reserved\n  5fffffff-60000000 : bad\n",
            "  60000000-63ffffff : Reserved\n",
            "40000000-7fffffff : System RAM\n\t60000000-63ffffff : Reserved\n",
            "63ffffff-60000000 : Reserved\n",
            "60000000-10000000000000000 : Reserved\n",
            "60000000-63ffffff : Reserved\n60000000-63ffffff : Reserved\n",
            "40000000-7fffffff : System RAM\n  50000000-64000000 : Reserved\n"
            "  60000000-63ffffff : Reserved\n",
        ):
            with self.subTest(text=text):
                self.reject(checker.check_iomem, text)

    def test_address_types_bounds_and_hex(self):
        for value in (True, False, 1.0, None, [], {}, -1, 0x100000000,
                      "60000000", "-0x1", "0x", "0x100000000", " 0x1", "0x1 "):
            with self.subTest(value=value):
                self.reject(checker.address, value)
        for value in (0, 0xFFFFFFFF, "0XFFFFFFFF", "0x60000000"):
            self.assertIs(type(checker.address(value)), int)

    def test_reserved_exact_and_integer_addresses(self):
        checker.check_reserved(self.reserved)
        item = self.reserved["ranges"][0]
        item.update(base=0x60000000, size=0x04000000)
        checker.check_reserved(self.reserved)

    def test_reserved_rejects_all_unsafe_ranges(self):
        for field, value in (
            ("base", "0x5fffffff"), ("base", "0x60000001"),
            ("size", 0), ("size", "0x03ffffff"), ("size", "0x04000001"),
            ("base", True), ("size", True), ("no_map", 1), ("no_map", "true"),
            ("no_map", False), ("owner", "shared"), ("owner", "reserved"), ("owner", None),
        ):
            with self.subTest(field=field, value=value):
                obj = reserved_fixture()
                obj["ranges"][0][field] = value
                self.reject(checker.check_reserved, obj)
        for ranges in (
            [], self.reserved["ranges"] * 2,
            self.reserved["ranges"] + [dict(base=0x61000000, size=4096, no_map=True, owner="other")],
            [dict(base=0x60000000, size=0x02000000, no_map=True, owner="modular_gpgpu"),
             dict(base=0x62000000, size=0x02000000, no_map=True, owner="modular_gpgpu")],
            [dict(base=0xFFFFFFFF, size=2, no_map=True, owner="other")],
        ):
            with self.subTest(ranges=ranges):
                self.reject(checker.check_reserved, {"schema_version": 1, "ranges": ranges})

    def test_reserved_unrelated_range_allowed_but_validated(self):
        self.reserved["ranges"].append(dict(base=0x70000000, size=4096, no_map=False, owner="other"))
        checker.check_reserved(self.reserved)
        self.reserved["ranges"][-1]["size"] = 0
        self.reject(checker.check_reserved, self.reserved)

    def test_every_runtime_boolean_is_strict(self):
        fields = ("experimental_abi", "exclusive_owner_confirmed", "boot_ps_configuration_verified",
                  "fpga_image_identity_verified", "mapping_policy_verified", "transport_calls_bounded")
        for field in fields:
            for value in (False, 0, 1, "true", "false", None, [], {}):
                with self.subTest(field=field, value=value):
                    obj = runtime_fixture(self.digest)
                    obj[field] = value
                    self.reject(checker.check_runtime, obj)

    def test_runtime_policy_identity_and_addresses(self):
        for field, value in (
            ("platform", "legacy"), ("cpu_mapping", "kernel_sync"),
            ("cpu_mapping", "devmem"), ("cpu_mapping", "cached"),
            ("reset_policy", "anytime"), ("control_base", "0xA0010000"),
            ("data_base", "0x1000"), ("data_limit", "0x64000000"),
            ("bitstream_sha256", "a" * 63), ("bitstream_sha256", "z" * 64),
            ("bitstream_sha256", True),
        ):
            with self.subTest(field=field, value=value):
                obj = runtime_fixture(self.digest)
                obj[field] = value
                self.reject(checker.check_runtime, obj)
        for name in ("id", "version", "caps"):
            for value in (True, 0, "0xdeadbeef"):
                obj = runtime_fixture(self.digest)
                obj["expected_ids"][name] = value
                self.reject(checker.check_runtime, obj)

    def test_schemas_reject_missing_unknown_and_alias_keys(self):
        for callback, baseline in ((checker.check_runtime, self.runtime),
                                   (checker.check_reserved, self.reserved)):
            for key in baseline:
                obj = dict(baseline)
                del obj[key]
                self.reject(callback, obj)
            self.reject(callback, dict(baseline, schema=1))
            for value in (True, "1", 1.0, 0, 2):
                self.reject(callback, dict(baseline, schema_version=value))
            for value in ([], None, True):
                self.reject(callback, value)
        for nested, callback, baseline in (("expected_ids", checker.check_runtime, self.runtime),
                                            ("ranges", checker.check_reserved, self.reserved)):
            obj = json.loads(json.dumps(baseline))
            target = obj[nested][0] if nested == "ranges" else obj[nested]
            target["alias"] = 1
            self.reject(callback, obj)

    def test_json_duplicate_keys_nested_and_nonstandard_constants(self):
        path = self.root / "duplicate.json"
        for text in ('{"schema_version":1,"schema_version":1}',
                     '{"ranges":[{"base":1,"base":2}]}',
                     '{"expected_ids":{"id":1,"id":2}}',
                     '{"value":NaN}', '{"value":Infinity}', '{"value":-Infinity}', '{bad'):
            with self.subTest(text=text):
                path.write_text(text)
                with self.assertRaises(ValueError):
                    checker.load_json(path)

    def test_summary_rejections(self):
        for before, after in (
            ("PASS_IMPLEMENTED", "PASS"), ("PASS_ROUTED", "FAIL"),
            ("GENERATED", "NOT_REQUESTED"), ("GENERATED", "UNKNOWN"),
            ("xck26-sfvc784-2LV-c", "wrong-part"), ("0xA0000000", "0x0"),
            ("0x60000000", "0x1000"), ("0x63ffffff", "0x64000000"),
            (self.digest, "invalid-hash"),
        ):
            with self.subTest(before=before):
                self.reject(checker.check_summary, self.summary.replace(before, after))
        self.reject(checker.check_summary, self.summary + "bitstream=GENERATED\n")
        self.reject(checker.check_summary, self.summary + "malformed\n")
        self.reject(checker.check_summary, self.summary.replace(f"bitstream_sha256={self.digest}\n", ""))

    def test_current_summary_shape_blocks_without_claiming_a_real_artifact(self):
        # Synthetic reproduction, not a read of the workspace's mutable build.
        (self.root / "summary.txt").write_text(
            "result=PASS_IMPLEMENTED\nimplementation=PASS_ROUTED\nbitstream=NOT_REQUESTED\n"
        )
        code, report = self.run_check(self.args[:-2])
        self.assertEqual(code, 1)
        self.assertEqual(report["status"], "BLOCKED")
        self.assertIn("No bitstream generated; platform build not deployable", "\n".join(report["blockers"]))
        self.assertIn("Missing --bitstream", "\n".join(report["blockers"]))

    def test_missing_empty_corrupt_artifact_and_hash_disagreement(self):
        code, _ = self.run_check(self.args[:-2])
        self.assertEqual(code, 1)
        for data in (b"", b"corrupt artifact"):
            self.artifact.write_bytes(data)
            code, report = self.run_check()
            self.assertEqual(code, 1)
            self.assertTrue(report["blockers"])
        self.artifact.unlink()
        self.assertEqual(self.run_check()[0], 1)

    def test_runtime_summary_hash_disagreement(self):
        self.runtime["bitstream_sha256"] = "0" * 64
        (self.root / "runtime.json").write_text(json.dumps(self.runtime))
        code, report = self.run_check()
        self.assertEqual(code, 1)
        self.assertIn("SHA-256 mismatch", report["blockers"][-1])

    def test_hash_case_normalization(self):
        self.assertEqual(checker.check_runtime(runtime_fixture(self.digest.upper())), self.digest)
        self.assertEqual(checker.check_summary(self.summary.replace(self.digest, self.digest.upper())), self.digest)

    def test_multiple_input_errors_are_reported_without_tracebacks(self):
        (self.root / "iomem.txt").write_text("redacted")
        (self.root / "runtime.json").write_bytes(b"\xff")
        code, report = self.run_check()
        self.assertEqual(code, 1)
        self.assertEqual(len(report["blockers"]), 2)

    def test_explicit_files_required_and_help_has_no_side_effects(self):
        for args, expected in ((["--help"], 0), ([], 2)):
            with contextlib.redirect_stdout(io.StringIO()), contextlib.redirect_stderr(io.StringIO()):
                with self.assertRaises(SystemExit) as caught:
                    checker.main(args)
            self.assertEqual(caught.exception.code, expected)

    def test_no_live_paths_even_before_stat_or_open(self):
        with mock.patch.object(Path, "lstat", side_effect=AssertionError("must not inspect live paths")), \
                mock.patch.object(checker.os, "open", side_effect=AssertionError("must not open live paths")):
            for path in ("/proc/iomem", "/sys/firmware/fdt", "/dev/mem", "/dev/zero"):
                self.reject(checker.read_capture, path)

    def test_symlinks_directories_and_fifos_rejected(self):
        link = self.root / "link"
        link.symlink_to(self.artifact)
        self.reject(checker.read_capture, link)
        directory_link = self.root / "linked-directory"
        directory_link.symlink_to(self.root, target_is_directory=True)
        self.reject(checker.read_capture, directory_link / self.artifact.name)
        live_link = self.root / "live-link"
        live_link.symlink_to("/proc/iomem")
        self.reject(checker.read_capture, live_link)
        self.reject(checker.read_capture, self.root)
        fifo = self.root / "fifo"
        os.mkfifo(fifo)
        self.reject(checker.read_capture, fifo)

    def test_read_only_no_network_process_or_write_operations(self):
        before = {p.name: (p.read_bytes(), p.stat().st_mtime_ns) for p in self.root.iterdir()}
        original_open = os.open

        def readonly_open(path, flags, *args, **kwargs):
            self.assertEqual(flags & (os.O_WRONLY | os.O_RDWR | os.O_CREAT | os.O_TRUNC | os.O_APPEND), 0)
            return original_open(path, flags, *args, **kwargs)

        with mock.patch.object(checker.os, "open", side_effect=readonly_open), \
                mock.patch("socket.socket", side_effect=AssertionError("network access")), \
                mock.patch.object(subprocess, "Popen", side_effect=AssertionError("process launch")):
            self.assertEqual(self.run_check()[0], 0)
        after = {p.name: (p.read_bytes(), p.stat().st_mtime_ns) for p in self.root.iterdir()}
        self.assertEqual(before, after)

    def test_cli_process_exit_and_json(self):
        result = subprocess.run([sys.executable, "-B", str(SCRIPT), *self.args],
                                capture_output=True, text=True, check=False)
        self.assertEqual(result.returncode, 0, result.stderr)
        self.assertEqual(json.loads(result.stdout)["status"], "OFFLINE_CONTRACT_CONSISTENT")
        self.assertEqual(result.stderr, "")


if __name__ == "__main__":
    unittest.main()