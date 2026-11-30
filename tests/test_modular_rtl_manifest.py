"""Isolated stdlib tests; never depend on the real build directory or HLS tools."""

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


ROOT = Path(__file__).resolve().parents[1]
SPEC = importlib.util.spec_from_file_location(
    "modular_rtl_manifest", ROOT / "scripts/modular_rtl_manifest.py")
manifest = importlib.util.module_from_spec(SPEC)
SPEC.loader.exec_module(manifest)

# Independent of the implementation's expected-contract table.
INPUTS = {
    "ap_clk": 1, "ap_rst": 1, "ap_start": 1, "hard_reset": 1,
    "csr_valid": 1, "csr_write": 1, "csr_address": 32, "csr_data": 32,
    "csr_strobes": 4, "instruction_valid": 1, "instruction": 32,
    "instruction_fault": 1, "memory_ready": 1, "response_valid": 1, "response": 128,
}
OUTPUTS = {
    "ap_done": 1, "ap_idle": 1, "ap_ready": 1, "csr_response": 35,
    "csr_response_ap_vld": 1, "fetch_valid": 1, "fetch_valid_ap_vld": 1,
    "fetch_address": 32, "fetch_address_ap_vld": 1, "memory_valid": 1,
    "memory_valid_ap_vld": 1, "memory_request": 160, "memory_request_ap_vld": 1,
    "response_ready": 1, "response_ready_ap_vld": 1, "irq": 1, "irq_ap_vld": 1,
    "irq_pending": 4, "irq_pending_ap_vld": 1, "status": 128, "status_ap_vld": 1,
}


def top_fixture():
    lines = [
        '(* CORE_GENERATION_INFO="modular_system_tick,{'
        'HLS_INPUT_PART=xck26-sfvc784-2LV-c,HLS_INPUT_CLOCK=10.000000}" *)',
        "module modular_system_tick (" + ",\n".join([*INPUTS, *OUTPUTS]) + ");",
        "parameter state = 264'd1;",
    ]
    for direction, ports in (("input", INPUTS), ("output", OUTPUTS)):
        for name, width in ports.items():
            # Exercise actual scalar control and vector bool forms.
            width_text = "" if name.startswith("ap_") or name.endswith("_ap_vld") else f"[{width - 1}:0] "
            lines.append(f"{direction} {width_text}{name};")
    lines.append("endmodule")
    return "\n".join(lines) + "\n"


class ManifestTests(unittest.TestCase):
    def setUp(self):
        self.temp = tempfile.TemporaryDirectory()
        self.addCleanup(self.temp.cleanup)
        self.root = Path(self.temp.name)
        self.put(manifest.GENERATOR, (ROOT / manifest.GENERATOR).read_bytes())
        for name in manifest.REQUIRED_HEADERS:
            self.put(manifest.HEADER_DIR + "/" + name, b"// synthetic header\n")
        for name in manifest.FIXED_SOURCES:
            self.put(name, b"{}\n" if name.endswith(".json") else b"// fixture\n")
        self.top = manifest.RTL_DIR + "/modular_system_tick.v"
        self.ram = manifest.RTL_DIR + "/ram.dat"
        self.helper = manifest.RTL_DIR + "/helper.v"
        self.put(self.top, top_fixture().encode())
        self.put(self.ram, b"00000000\n12345678\n")
        self.put(self.helper, b"module helper; endmodule\n")
        self.output = self.root / manifest.DEFAULT_MANIFEST

    def put(self, relative, data):
        path = self.root / relative
        path.parent.mkdir(parents=True, exist_ok=True)
        path.write_bytes(data)
        return path

    def write(self):
        return manifest.write_manifest(self.root)

    def check(self):
        return manifest.check_manifest(self.root)

    def reject_check(self):
        with self.assertRaises(manifest.ValidationError):
            self.check()

    def test_roundtrip_exact_hashes_contract_and_determinism(self):
        expected = self.write()
        original = self.output.read_bytes()
        self.assertEqual(expected, self.check())
        self.assertEqual(self.write(), expected)
        self.assertEqual(self.output.read_bytes(), original)
        self.assertEqual(expected["schema_version"], 1)
        self.assertEqual(expected["target"], {
            "part": "xck26-sfvc784-2LV-c", "clock_period_ns": 10,
            "top": "modular_system_tick"})
        self.assertEqual(len(expected["ports"]), 36)
        self.assertIn("does not prove", expected["provenance_limit"])
        for section in ("sources", "artifacts"):
            for name, digest in expected[section].items():
                self.assertEqual(digest, hashlib.sha256((self.root / name).read_bytes()).hexdigest())
        self.assertEqual(expected["generator"]["sha256"],
                         hashlib.sha256((self.root / manifest.GENERATOR).read_bytes()).hexdigest())
        self.assertNotIn(str(self.root), original.decode())

    def test_all_sources_artifacts_and_generator_mutated_or_missing(self):
        baseline = self.write()
        paths = [*baseline["sources"], *baseline["artifacts"], manifest.GENERATOR]
        for name in paths:
            path = self.root / name
            original = path.read_bytes()
            for data in (original + b"\n", None):
                with self.subTest(path=name, missing=data is None):
                    if data is None:
                        path.unlink()
                    else:
                        path.write_bytes(data)
                    self.reject_check()
                    path.write_bytes(original)
        self.check()

    def test_new_header_or_artifact_requires_new_snapshot(self):
        self.write()
        for name in (manifest.HEADER_DIR + "/new_module.h",
                     manifest.RTL_DIR + "/new.v", manifest.RTL_DIR + "/new.dat",
                     manifest.RTL_DIR + "/nested/new.v"):
            with self.subTest(path=name):
                path = self.put(name, b"extra\n")
                self.reject_check()
                path.unlink()
        # Unrelated report files are not .v/.dat assets.
        self.put(manifest.RTL_DIR + "/notes.txt", b"ignored\n")
        self.check()

    def test_missing_manifest_and_no_implicit_write(self):
        self.reject_check()
        with contextlib.redirect_stderr(io.StringIO()):
            self.assertEqual(manifest.main(["--root", str(self.root)]), 1)
        self.assertFalse(self.output.exists())

    def test_check_is_read_only(self):
        self.write()
        original = (self.output.read_bytes(), self.output.stat().st_mtime_ns)
        self.check()
        self.assertEqual(original, (self.output.read_bytes(), self.output.stat().st_mtime_ns))
        self.put(self.ram, b"changed")
        self.reject_check()
        self.assertEqual(original, (self.output.read_bytes(), self.output.stat().st_mtime_ns))

    def test_invalid_json_and_duplicate_keys(self):
        for data in (b"", b"{", b"[]", b"null", b"\xff", b'{"sources":{},"sources":{}}',
                     b'{"x":NaN}', b'{"x":Infinity}', b'{"x":-Infinity}',
                     b'{"x":1e9999}', b'{"x":' + b'9' * 5000 + b'}'):
            with self.subTest(data=data):
                self.put(manifest.DEFAULT_MANIFEST, data)
                self.reject_check()

    def test_unknown_missing_and_wrong_typed_manifest_fields(self):
        baseline = self.write()
        variants = []
        for key in baseline:
            item = json.loads(json.dumps(baseline))
            del item[key]
            variants.append(item)
        for key, value in (("unknown", 0), ("schema_version", True),
                           ("schema_version", 1.0), ("sources", []),
                           ("artifacts", "bad"), ("provenance_limit", "synthesis proved")):
            variants.append(dict(baseline, **{key: value}))
        for section in ("target", "generator", "ports"):
            item = json.loads(json.dumps(baseline))
            item[section]["unknown"] = 1
            variants.append(item)
        item = json.loads(json.dumps(baseline))
        item["ports"]["ap_clk"]["width"] = True
        variants.append(item)
        for item in variants:
            with self.subTest(item=item):
                self.output.write_text(json.dumps(item))
                self.reject_check()

    def test_manifest_traversal_and_fabricated_inventory(self):
        baseline = self.write()
        for name in ("../outside.v", "/tmp/outside.v", "a/../../outside.v",
                     "a/./b.v", "a//b.v", "a\\b.v", ".", ""):
            for section in ("sources", "artifacts"):
                with self.subTest(path=name, section=section):
                    item = json.loads(json.dumps(baseline))
                    item[section][name] = "0" * 64
                    self.output.write_text(json.dumps(item))
                    self.reject_check()
        item = json.loads(json.dumps(baseline))
        item["artifacts"].pop(self.helper)
        self.output.write_text(json.dumps(item))
        self.reject_check()

    def test_symlink_files_and_parent_directories(self):
        baseline = self.write()
        outside = self.put("outside", b"external")
        for name in [*baseline["sources"], *baseline["artifacts"], manifest.GENERATOR,
                     manifest.DEFAULT_MANIFEST]:
            path = self.root / name
            original = path.read_bytes()
            for target in (outside, self.root / "missing-target"):
                with self.subTest(path=name, target=target):
                    path.unlink()
                    path.symlink_to(target)
                    self.reject_check()
                    with self.assertRaises(manifest.ValidationError):
                        self.write()
                    path.unlink()
                    path.write_bytes(original)
        # Renaming then linking back to identical bytes must still fail.
        for name in (manifest.RTL_DIR, manifest.HEADER_DIR, "tests/hls", "scripts"):
            with self.subTest(directory=name):
                path = self.root / name
                moved = path.with_name(path.name + "_real")
                path.rename(moved)
                path.symlink_to(moved, target_is_directory=True)
                self.reject_check()
                path.unlink()
                moved.rename(path)

    def test_added_symlinks_and_nonregular_assets(self):
        self.write()
        for name in ("extra.v", "extra.dat", "unrelated", "nested"):
            path = self.root / manifest.RTL_DIR / name
            path.symlink_to(self.root / "missing")
            self.reject_check()
            path.unlink()
        for name in ("directory.v", "directory.dat"):
            path = self.root / manifest.RTL_DIR / name
            path.mkdir()
            self.reject_check()
            path.rmdir()
        path = self.root / manifest.RTL_DIR / "fifo.v"
        os.mkfifo(path)
        self.reject_check()  # Must reject without blocking on FIFO read.

    def test_missing_write_inputs(self):
        for name in (*manifest.FIXED_SOURCES, self.top,
                     manifest.HEADER_DIR + "/csr_offsets.h", manifest.GENERATOR):
            with self.subTest(path=name):
                path = self.root / name
                original = path.read_bytes()
                path.unlink()
                with self.assertRaises(manifest.ValidationError):
                    self.write()
                path.write_bytes(original)

    def test_top_target_and_port_mutations_rejected_even_on_write(self):
        original = top_fixture()
        variants = [
            original.replace("xck26-sfvc784-2LV-c", "wrong-part"),
            original.replace("10.000000", "5.000000"),
            original.replace("10.000000", "NaN"),
            original.replace("10.000000", "oops"),
            original.replace("HLS_INPUT_PART=", "HLS_INPUT_PART=duplicate,HLS_INPUT_PART="),
            original.replace("CORE_GENERATION_INFO", "WRONG_METADATA"),
            original.replace("module modular_system_tick", "module wrong_top"),
            original.replace("[159:0] memory_request", "[158:0] memory_request"),
            original.replace("[159:0] memory_request", "[WIDTH:0] memory_request"),
            original.replace("[159:0] memory_request", "[159:1] memory_request"),
            original.replace("[159:0] memory_request", "[0:159] memory_request"),
            original.replace("[159:0] memory_request", "[159] memory_request"),
            original.replace("input ap_clk;", "output ap_clk;"),
            original.replace("input ap_clk;", "inout ap_clk;"),
            original.replace("input ap_clk;", "input ap_clk; input ap_clk;"),
            original.replace("input ap_clk;", ""),
            original.replace("output status_ap_vld;", ""),
            original.replace("status_ap_vld);", ");"),
            original.replace("status_ap_vld);", "status);").replace("output status_ap_vld;", ""),
            original.replace("ap_clk,", "ap_clk,ap_clk,"),
            original.replace("endmodule", "input extra; endmodule"),
            original.replace("ap_clk,", "extra,ap_clk,").replace("endmodule", "input extra; endmodule"),
            original.replace("input ap_clk;", "input ap_clk"),
            original.replace("input ap_clk;", "`ifdef MAYBE\ninput ap_clk;\n`endif"),
            original + "module other; endmodule\n",
            original.replace("endmodule", ""),
        ]
        self.write()
        before = self.output.read_bytes()
        for index, text in enumerate(variants):
            with self.subTest(variant=index):
                self.put(self.top, text.encode())
                self.reject_check()
                with self.assertRaises(manifest.ValidationError):
                    self.write()
                self.assertEqual(before, self.output.read_bytes())
        self.put(self.top, b"\xff")
        self.reject_check()

    def test_comments_do_not_supply_ports_or_modules(self):
        text = top_fixture().replace("input ap_clk;", "/* input ap_clk; */")
        with self.assertRaises(manifest.ValidationError):
            manifest.parse_top(text.encode())
        ports = manifest.parse_top(("// module fake;\n/* output fake; */\n" + top_fixture()).encode())
        self.assertEqual(ports, manifest.EXPECTED_PORTS)

    def test_unsafe_output_and_input_overwrite_rejected(self):
        for name in ("../outside.json", "/tmp/outside.json", "a/../out.json",
                     "a//out.json", "a\\out.json", manifest.GENERATOR,
                     manifest.FIXED_SOURCES[-1], self.top):
            with self.subTest(path=name):
                with self.assertRaises(manifest.ValidationError):
                    manifest.write_manifest(self.root, name)
        self.assertFalse(self.output.exists())

    def test_cli_from_unrelated_cwd(self):
        # Execute the fixture's own copy: default root must come from __file__.
        script = self.root / manifest.GENERATOR
        for mode in (["--write"], [], ["--check"]):
            completed = subprocess.run([sys.executable, str(script), *mode],
                                       cwd="/", capture_output=True, text=True)
            self.assertEqual(completed.returncode, 0, completed.stderr)
            self.assertIn("36 ports", completed.stdout)
            if mode == ["--write"]:
                self.assertIn("NOT proof", completed.stdout)
        self.put(self.ram, b"drift\n")
        completed = subprocess.run([sys.executable, str(script), "--check"],
                                   cwd="/", capture_output=True, text=True)
        self.assertEqual(completed.returncode, 1)
        self.assertIn("artifacts", completed.stderr)


if __name__ == "__main__":
    unittest.main()