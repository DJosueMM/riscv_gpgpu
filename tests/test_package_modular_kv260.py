"""Offline negative tests with temporary fixtures; no Vivado or board needed."""
import importlib.util
import json
from pathlib import Path
import struct
import tempfile
import unittest
from unittest.mock import patch

SPEC = importlib.util.spec_from_file_location(
    "packager", Path(__file__).resolve().parents[1] / "scripts/package_modular_kv260.py")
p = importlib.util.module_from_spec(SPEC)
SPEC.loader.exec_module(p)


class PackageTests(unittest.TestCase):
    def put(self, name, data):
        dest = self.root / name
        dest.parent.mkdir(parents=True, exist_ok=True)
        dest.write_bytes(data.encode() if isinstance(data, str) else data)

    def setUp(self):
        self.temp = tempfile.TemporaryDirectory()
        self.addCleanup(self.temp.cleanup)
        self.root = Path(self.temp.name)
        self.hls = patch.object(p, "hls_check", return_value={
            "sources": {}, "artifacts": {}, "generator": {"path": "scripts/modular_rtl_manifest.py"}})
        self.hls.start()
        self.addCleanup(self.hls.stop)
        self.put("scripts/modular_rtl_manifest.py", "fixture")
        for name in p.OWNED:
            self.put(name, "fixture")
        for name in ("modular_kv260_wrapper", "modular_single_core_top"):
            self.put("fpga/rtl/" + name + ".v", "module " + name + "; endmodule")
            self.put(p.BUILD + "/inputs/physical/" + name + ".v",
                     (self.root / ("fpga/rtl/" + name + ".v")).read_bytes())
        self.put("fpga/scripts/build_modular_kv260.tcl", "fixture builder")
        lines = []
        for name in sorted((self.root / (p.BUILD + "/inputs/physical")).iterdir()):
            lines.append(p.digest(name.read_bytes()) + " " + name.relative_to(self.root / p.BUILD).as_posix())
        lines.append(p.digest(b"fixture builder") + " repo:fpga/scripts/build_modular_kv260.tcl")
        self.put(p.BUILD + "/inputs.sha256", "\n".join(lines) + "\n")
        self.put(p.CHECKPOINT, "fixture routed checkpoint")
        self.put(p.RUN + "/.route_design.end.rst", "")
        self.put(p.RUN + "/.vivado.end.rst", "")
        self.put(p.PROJECT + "/modular_kv260.xpr", '<Project><Run Id="impl_1" Part="' + p.PART +
                 '" SynthRun="synth_1"/><File Path="../inputs/physical/modular_kv260_wrapper.v"/>'
                 '<File Path="../inputs/physical/modular_single_core_top.v"/></Project>')
        self.put(p.BUILD + "/IMPLEMENT.PASS", "PASS_IMPLEMENTED\n")
        self.put(p.BUILD + "/summary.txt", "result=PASS_IMPLEMENTED\nimplementation=PASS_ROUTED\npart=" +
                 p.PART + "\nboard_access=NONE\ncontrol_base=0xA0000000\nmemory_base=0x60000000\n"
                 "memory_limit=0x63ffffff\nrouted_timing_coverage=PASS\ndrc_errors=0\nWNS=1.0\nWHS=0.1\n")
        files = {"elf": "build/modular_sentinel_ddr/modular_sentinel.elf",
                 "hex": "build/modular_sentinel_ddr/modular_sentinel.hex",
                 "source": "tests/fpga/kernels/modular_sentinel.c",
                 "linker": "tests/fpga/kernels/modular_sentinel.ld"}
        for name in files.values():
            self.put(name, name)
        self.put("build/modular_sentinel_ddr/metadata.json", json.dumps({
            "schema_version": 1, "data_base": 0x60000000,
            "sha256": {key: p.record(self.root, name)["sha256"] for key, name in files.items()}}))

    def products(self):
        data = bytes.fromhex("0ff00ff00ff00ff000")
        header = struct.pack(">H", len(data)) + data + b"\x00\x01"
        for tag, value in ((b"a", p.TOP + ";fixture"), (b"b", "xck26"),
                           (b"c", "2026/10/17"), (b"d", "12:00:00")):
            text = value.encode() + b"\0"
            header += tag + struct.pack(">H", len(text)) + text
        payload = b"\xff" * 32 + b"\xaa\x99\x55\x66" + b"\0" * 1024
        self.put(p.BIT, header + b"e" + struct.pack(">I", len(payload)) + payload)
        self.put(p.BIN, b"".join(payload[i:i + 4][::-1] for i in range(0, len(payload), 4)))
        self.put(p.GATES, "part=" + p.PART + "\ntop=" + p.TOP + "\nWNS=1\nWHS=0.1\n"
                 "routable_nets=12\nfully_routed_nets=12\nrouting_errors=0\ndrc_errors=0\n"
                 "drc_findings=0\nblackboxes=0\ncoverage=PASS\n")
        for name in p.REPORTS:
            self.put(p.OUT + "/" + name + ".rpt", "fixture report")

    def packaged(self):
        p.prepare(self.root)
        self.products()
        return p.finalize(self.root)

    def test_round_trip_read_only_and_checker_contract(self):
        result = self.packaged()
        before = {f: (self.root / f).stat().st_mtime_ns for f in p.inventory(self.root, p.OUT)}
        self.assertEqual(p.check(self.root), result)
        self.assertEqual(before, {f: (self.root / f).stat().st_mtime_ns for f in before})
        self.assertFalse(result["runtime_approval"])
        self.assertFalse(result["inputs"]["historical_route_source_attested"])
        self.assertIn("result=PASS_IMPLEMENTED\npackage_result=PASS_PACKAGED", p.read(self.root, p.SUMMARY).decode())

    def test_recorded_current_and_staged_must_match(self):
        self.put("fpga/rtl/modular_kv260_wrapper.v", "changed")
        with self.assertRaisesRegex(p.PackageError, "mismatch"):
            p.prepare(self.root)

    def test_builder_drift_rejected(self):
        self.put("fpga/scripts/build_modular_kv260.tcl", "changed")
        with self.assertRaises(p.PackageError):
            p.prepare(self.root)

    def test_malformed_input_lines(self):
        for text in ("z" * 64 + " inputs/a\n", "bad\n", "a" * 64 + " ../outside\n",
                     "a" * 64 + " repo:../../outside\n", "", "a" * 64 + " /tmp/a\n"):
            with self.subTest(text=text):
                self.put(p.BUILD + "/inputs.sha256", text)
                with self.assertRaises(p.PackageError):
                    p.prepare(self.root)

    def test_added_staged_file_rejected(self):
        self.put(p.BUILD + "/inputs/physical/extra.v", "extra")
        with self.assertRaises(p.PackageError):
            p.prepare(self.root)

    def test_prepare_immutable(self):
        p.prepare(self.root)
        with self.assertRaises(FileExistsError):
            p.prepare(self.root)

    def test_finalize_rejects_drift(self):
        p.prepare(self.root)
        self.products()
        self.put(p.CHECKPOINT, "changed")
        with self.assertRaises(p.PackageError):
            p.finalize(self.root)
        self.assertFalse((self.root / p.MANIFEST).exists())

    def test_missing_route_binding(self):
        p.prepare(self.root)
        data = p.load(self.root, p.PREPARED)
        del data["route_binding"]
        self.put(p.PREPARED, p.encode(data))
        with self.assertRaisesRegex(p.PackageError, "binding"):
            p.prepared(self.root)

    def test_negative_or_nonfinite_gate(self):
        p.prepare(self.root)
        for value in ("-1", "nan", "inf"):
            self.products()
            self.put(p.GATES, p.read(self.root, p.GATES).decode().replace("WNS=1\n", "WNS=" + value + "\n"))
            with self.assertRaises(p.PackageError):
                p.finalize(self.root)

    def test_payload_mismatch(self):
        p.prepare(self.root)
        self.products()
        self.put(p.BIN, b"\xff" * 2048)
        with self.assertRaises(p.PackageError):
            p.finalize(self.root)

    def test_bit_parser_rejects_malformed(self):
        self.products()
        valid = p.read(self.root, p.BIT)
        for data in (b"", b"fake bitstream", valid[:-1], valid + b"extra",
                     valid.replace(b"xck26", b"wrong"), valid.replace(b"\xaa\x99\x55\x66", b"\0" * 4)):
            with self.subTest(size=len(data)), self.assertRaises((p.PackageError, UnicodeError)):
                p.bit_payload(data)

    def test_manifest_malformed_hash_path_schema_and_binding(self):
        result = self.packaged()
        variants = ["{", '{"schema_version":1,"schema_version":1}', "[]", '{"bad":NaN}']
        for change in (lambda x: x.update(schema_version=True),
                       lambda x: x["files"].update({"../../outside": {"sha256": "a" * 64, "size": 1}}),
                       lambda x: x["files"][p.BIN].update(sha256="not-a-hash"),
                       lambda x: x.pop("route_binding"),
                       lambda x: x["files"].pop(p.BIT)):
            obj = json.loads(json.dumps(result))
            change(obj)
            variants.append(json.dumps(obj))
        for text in variants:
            self.put(p.MANIFEST, text)
            with self.subTest(text=text[:60]), self.assertRaises((ValueError, TypeError)):
                p.check(self.root)

    def test_tamper_and_missing_artifacts(self):
        self.packaged()
        for name in (p.BIN, p.OUT + "/timing.rpt", "build/modular_sentinel_ddr/modular_sentinel.hex"):
            original = p.read(self.root, name)
            self.put(name, original + b"tamper")
            with self.assertRaises((p.PackageError, OSError)):
                p.check(self.root)
            self.put(name, original)
        (self.root / p.BIN).unlink()
        with self.assertRaises(OSError):
            p.check(self.root)

    def test_symlink_and_traversal(self):
        for name in ("../outside", "/tmp/file", "a/./b", "a//b", "a\\b"):
            with self.assertRaises(p.PackageError):
                p.read(self.root, name)
        f = self.root / "link"
        f.symlink_to(self.root / "fpga/rtl/modular_kv260_wrapper.v")
        with self.assertRaises(p.PackageError):
            p.read(self.root, "link")


if __name__ == "__main__":
    unittest.main()