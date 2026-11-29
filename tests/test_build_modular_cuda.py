"""Hermetic structural fixtures plus actual CUDA compiler smoke tests."""

import importlib.util
import json
import os
from pathlib import Path
import subprocess
import tempfile
import unittest
from unittest import mock

ROOT = Path(__file__).resolve().parents[1]
SPEC = importlib.util.spec_from_file_location(
    "build_modular_cuda", ROOT / "scripts/build_modular_cuda.py")
builder = importlib.util.module_from_spec(SPEC)
SPEC.loader.exec_module(builder)
FIXTURE = (ROOT / "tests/compiler/modular_cuda/vector_add_fixture.ptx").read_text()


class FixtureTests(unittest.TestCase):
    def test_inventory(self):
        info = builder.inspect_ptx(FIXTURE)
        self.assertEqual(info["parameter_widths"], [64, 64, 64, 32])
        self.assertEqual(info["instruction_count"], 22)
        self.assertEqual(info["opcode_inventory"]["ret"], 1)
        self.assertEqual(info["opcode_inventory"]["bra"], 1)
        self.assertEqual(info["opcode_inventory"]["ld.global.b32"], 2)

    def test_reject_mutations(self):
        mutations = [
            (".version 6.0", ""), (".target sm_70", ".target sm_80"),
            (".address_size 64", ".address_size 32"),
            (".entry vector_add", ".func vector_add"),
            (".entry vector_add", ".entry serial_add"),
            (".param .u32 vector_add_param_3", ".param .u64 vector_add_param_3"),
            (".param .u32 vector_add_param_3", ".param .u32 vector_add_param_3,"),
            (".ptr .align 1 vector_add_param_0", "vector_add_param_0"),
            ("%tid.x", "%r0"), ("%ctaid.x", "%r0"), ("%ntid.x", "%r0"),
            ("mov.u32 %r4, %tid.x;", "// mov.u32 %r4, %tid.x;"),
            ("ld.param.b32", "ld.param.b64"),
            ("ld.global.b32", "ld.global.b64"),
            ("st.global.b32", "st.global.b64"),
            ("add.s32", "sub.s32"), ("setp.ge.u32", "mov.u32"),
            ("@%p1 bra $done;", ""), ("ret;", ""),
        ]
        for old, new in mutations:
            with self.subTest(old=old, new=new):
                with self.assertRaises(builder.ValidationError):
                    builder.inspect_ptx(FIXTURE.replace(old, new))
        with self.assertRaises(builder.ValidationError):
            builder.inspect_ptx(FIXTURE + FIXTURE)
        with self.assertRaises(builder.ValidationError):
            builder.inspect_ptx(FIXTURE.replace("$done:", "ld.global.b32 %r0, [%rd1];\n$done:"))

    def test_comments_do_not_supply_evidence(self):
        with self.assertRaises(builder.ValidationError):
            builder.inspect_ptx("/*" + FIXTURE + "*/")

    def test_command_is_actual_cuda_not_cxx(self):
        command = builder.compiler_command(builder.DEFAULT_COMPILER, builder.SOURCE, "out.ptx")
        for flag in ("--cuda-device-only", "cuda", "-nocudainc", "-nocudalib",
                     "--cuda-gpu-arch=sm_70", "-m64", "-S"):
            self.assertIn(flag, command)
        self.assertIn("-m32", builder.compiler_command("clang", "in.cu", "out", 32))
        with self.assertRaises(builder.ValidationError):
            builder.compiler_command("clang", "in.cu", "out", 16)

    def test_environment_allowlist(self):
        with mock.patch.dict(os.environ, {"LD_PRELOAD": "/bad.so", "LD_LIBRARY_PATH": "/bad",
                                          "CPATH": "/bad", "CUDA_PATH": "/bad",
                                          "PYTHONPATH": "/bad"}):
            self.assertEqual(builder.sanitized_environment(),
                             {"PATH": "/usr/bin:/bin", "LC_ALL": "C", "LANG": "C"})

    def test_failure_never_publishes_ptx(self):
        with tempfile.TemporaryDirectory() as directory:
            with mock.patch.object(builder, "compiler_info", return_value=("clang", "version", "targets")), \
                 mock.patch.object(builder, "run", side_effect=builder.ValidationError("failed")):
                with self.assertRaises(builder.ValidationError):
                    builder.build(directory)
            self.assertEqual(list(Path(directory).iterdir()), [])

    def test_missing_compiler_fails(self):
        with self.assertRaises(builder.ValidationError):
            builder.compiler_info("/nonexistent/modular-clang")


class RealCompilerTests(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        # Missing tools may skip; an installed NVPTX compiler must pass, not skip.
        compiler = Path(builder.DEFAULT_COMPILER)
        if not compiler.is_file():
            raise unittest.SkipTest("Clang 21 not installed")
        targets = builder.run([str(compiler), "--print-targets"]).stdout
        if "nvptx64" not in targets:
            raise unittest.SkipTest("NVPTX backend not installed")

    def compile_and_check(self, bits):
        with tempfile.TemporaryDirectory() as directory:
            metadata = builder.build(directory, pointer_bits=bits)
            ptx = (Path(directory) / "vector_add.ptx").read_bytes()
            saved = json.loads((Path(directory) / "vector_add.meta.json").read_text())
            self.assertEqual(saved, metadata)
            self.assertEqual(saved["ptx_sha256"], builder.sha256(ptx))
            self.assertEqual(saved["inspection"], builder.inspect_ptx(ptx.decode(), bits))
            for path, digest in saved["inputs"].items():
                self.assertEqual(digest, builder.sha256((ROOT / path).read_bytes()))
            self.assertFalse(saved["executed_on_gpu_or_fpga"])
            self.assertEqual(saved["first_bridge_launch_contract"]["n"], 4)
            self.assertEqual(saved["inspection"]["address_size"], bits)
            self.assertIn("clang version 21", saved["compiler_version"])

    def test_real_cuda_nvptx64(self):
        self.compile_and_check(64)

    def test_real_cuda_nvptx32(self):
        self.compile_and_check(32)

    def test_plain_cxx_cannot_compile_header(self):
        with tempfile.TemporaryDirectory() as directory:
            result = subprocess.run(
                [builder.DEFAULT_COMPILER, "-x", "c++", "-fsyntax-only", str(builder.SOURCE)],
                env=builder.sanitized_environment(), capture_output=True, text=True, timeout=120)
            self.assertNotEqual(result.returncode, 0)
            self.assertIn("requires Clang CUDA device compilation", result.stderr)


if __name__ == "__main__":
    unittest.main()