"""Stdlib tests for the documented parse_elf/validate_program APIs and CLI."""

import contextlib
import importlib.util
import io
import json
from pathlib import Path
import shutil
import struct
import sys
import tempfile
import unittest
from unittest import mock


ROOT = Path(__file__).resolve().parents[1]
SPEC = importlib.util.spec_from_file_location(
    "build_modular_sentinel", ROOT / "scripts/build_modular_sentinel.py")
builder = importlib.util.module_from_spec(SPEC)
sys.modules[SPEC.name] = builder
SPEC.loader.exec_module(builder)

# A synthetic legal program, not the expected byte-for-byte compiler output.
WORDS = (0x00001537, 0x12350593, 0x00B52023, 0x00052583, 0x00B52223, builder.HALT)


def words_at(data_base):
    """Synthetic program with independent address/value materialization."""
    upper = (data_base + 0x800) & 0xfffff000
    lower = data_base & 0xfff
    return (upper | 0x537, (lower << 20) | 0x50513,
            0x000015b7, 0x12358593, 0x00b52023,
            0x00052583, 0x00b52223, builder.HALT)


def elf_fixture(words=WORDS, segments=None, entry=0):
    """Return ELF32 bytes with real ELF32 offsets: phoff=28, phnum=44."""
    code = struct.pack(f"<{len(words)}I", *words)
    if segments is None:
        segments = [(1, 0x100, 0, 0, len(code), len(code), 5, 4)]
    data = bytearray(max(0x100 + len(code), 52 + 32 * len(segments)))
    ident = b"\x7fELF\x01\x01\x01" + bytes(9)
    builder.ELF_HEADER.pack_into(data, 0, ident, 2, 243, 1, entry,
                                52, 0, 0, 52, 32, len(segments), 0, 0, 0)
    for index, segment in enumerate(segments):
        builder.PROGRAM_HEADER.pack_into(data, 52 + index * 32, *segment)
    data[0x100:0x100 + len(code)] = code
    return bytes(data)


def patch_field(data, offset, value, fmt="I"):
    data = bytearray(data)
    struct.pack_into("<" + fmt, data, offset, value)
    return bytes(data)


class ElfTests(unittest.TestCase):
    def reject(self, data):
        with self.assertRaises(builder.ValidationError):
            builder.parse_elf(data)

    def test_valid_elf32_offsets(self):
        data = elf_fixture()
        self.assertEqual(struct.unpack_from("<I", data, 28)[0], 52)
        self.assertEqual(struct.unpack_from("<H", data, 44)[0], 1)
        image = builder.parse_elf(data)
        self.assertEqual(image.entry, 0)
        self.assertEqual(image.words, WORDS)

    def test_all_truncations(self):
        data = elf_fixture()
        for length in range(len(data)):
            with self.subTest(length=length):
                self.reject(data[:length])

    def test_header_fields(self):
        changes = [(0, 0, "I"), (4, 2, "B"), (5, 2, "B"), (6, 2, "B"),
                   (7, 3, "B"), (16, 1, "H"), (18, 62, "H"), (20, 2, "I"),
                   (24, 2, "I"), (24, 4, "I"), (24, 24, "I"),
                   (28, 0, "I"), (28, 53, "I"), (28, 0xfffffffc, "I"),
                   (36, 1, "I"), (40, 64, "H"), (42, 56, "H"),
                   (44, 0, "H"), (44, 0xffff, "H"), (44, 500, "H"),
                   (32, 0x100, "I"), (50, 0xffff, "H")]
        for offset, value, fmt in changes:
            with self.subTest(offset=offset, value=value):
                self.reject(patch_field(elf_fixture(), offset, value, fmt))

    def test_load_fields(self):
        # Offsets within an Elf32_Phdr, not the incompatible Elf64 layout.
        changes = [(0, 2), (4, 0xfffffff0), (4, 52), (8, 4), (12, 4),
                   (16, 0), (16, 25), (16, 2048), (20, 28), (20, 0),
                   (24, 7), (24, 6), (24, 1), (24, 4), (28, 3), (28, 512)]
        for offset, value in changes:
            with self.subTest(offset=offset, value=value):
                self.reject(patch_field(elf_fixture(), 52 + offset, value))

    def test_bss_and_address_overflow(self):
        self.reject(patch_field(elf_fixture(), 52 + 20, len(WORDS) * 4 + 4))
        segment = (1, 0x100, 0xfffffff0, 0xfffffff0, 24, 24, 5, 4)
        self.reject(elf_fixture(segments=[segment]))

    def test_multiple_executables_and_load_overlaps(self):
        text = (1, 0x100, 0, 0, 24, 24, 5, 4)
        variants = [text, (1, 0x104, 0x1004, 0x1004, 4, 4, 4, 4),
                    (1, 0, 0, 0, 52, 52, 4, 4)]
        for extra in variants:
            with self.subTest(extra=extra):
                self.reject(elf_fixture(segments=[text, extra]))

    def test_readonly_headers_only(self):
        text = (1, 0x100, 0, 0, 24, 24, 5, 4)
        header = (1, 0, 0x1000, 0x1000, 116, 116, 4, 4)
        self.assertEqual(builder.parse_elf(elf_fixture(segments=[header, text])).words, WORDS)
        # A separate R-only runtime payload is never silently discarded.
        self.reject(elf_fixture(segments=[text, (1, 0xf0, 0x1000, 0x1000, 4, 4, 4, 4)]))

    def test_section_table_bounds(self):
        data = bytearray(elf_fixture())
        data.extend(bytes(40))
        shoff = len(data) - 40
        data = patch_field(data, 32, shoff)
        data = patch_field(data, 46, 40, "H")
        data = patch_field(data, 48, 1, "H")
        self.assertEqual(builder.parse_elf(data).words, WORDS)
        self.reject(data[:-1])
        self.reject(patch_field(data, 32, 52))
        self.reject(patch_field(data, 46, 64, "H"))
        self.reject(patch_field(data, 50, 1, "H"))
        data = patch_field(data, shoff + 4, 1)  # SHT_PROGBITS
        data = patch_field(data, shoff + 16, len(data))
        self.reject(patch_field(data, shoff + 20, 4))

    def test_size_limit(self):
        self.assertEqual(len(builder.parse_elf(elf_fixture((0x13,) * 256)).words), 256)
        self.reject(elf_fixture((0x13,) * 257))
        self.reject(elf_fixture(()))

    def test_executable_cannot_overlap_section_table(self):
        data = elf_fixture()
        data = patch_field(data, 32, 0x100)
        data = patch_field(data, 46, 40, "H")
        data = patch_field(data, 48, 1, "H")
        # Null section header overlays instructions: all ranges are in bounds.
        data = data[:0x100] + bytes(40)
        self.reject(data)

    def test_optional_non_load_headers(self):
        text = (1, 0x100, 0, 0, 24, 24, 5, 4)
        stack = (0x6474e551, 0, 0, 0, 0, 0, 6, 0)
        self.assertEqual(builder.parse_elf(elf_fixture(segments=[text, stack])).words, WORDS)
        self.reject(elf_fixture(segments=[text, stack[:6] + (7, 0)]))
        self.reject(elf_fixture(segments=[text, (6, 0xfffffff0, 0, 0, 32, 32, 4, 4)]))


class ProgramTests(unittest.TestCase):
    def reject(self, words):
        with self.assertRaises(builder.ValidationError):
            builder.validate_program(words)

    def test_semantics_and_retirement(self):
        metadata = builder.validate_program(WORDS)
        self.assertEqual(metadata["first_store_retired"], 2)
        self.assertEqual(metadata["retired_count"], 6)
        self.assertEqual(metadata["expected_memory_requests"], 12)
        self.assertEqual(metadata["lanes"], 4)
        self.assertEqual(metadata["data_base"], 0x1000)
        self.assertEqual(metadata["memory_addresses"], [0x1000, 0x1004])
        self.assertEqual(metadata["expected_value"], 0x1123)
        self.assertEqual(metadata, builder.validate_program(WORDS, 0x1000))

    def test_configured_addresses_and_boundaries(self):
        for base in (0, 4, 0x1000, 0x60000000, 0x7ffffffc, 0x80000000,
                     0xfffff7fc, 0xfffffff8):
            with self.subTest(base=hex(base)):
                metadata = builder.validate_program(words_at(base), base)
                self.assertEqual(metadata["data_base"], base)
                self.assertEqual(metadata["memory_addresses"], [base, base + 4])
                self.assertEqual(metadata["first_store_retired"], 4)
                self.assertEqual(metadata["expected_value"], 0x1123)
                self.assertEqual(metadata["expected_memory_requests"], 12)
                self.assertEqual(metadata["expected_memory_responses"], 12)

    def test_wrong_base_and_relocated_provenance(self):
        for actual, expected in ((0x1000, 0x60000000), (0x60000000, 0x1000),
                                 (0xfffffff8, 0xfffffff4)):
            with self.subTest(actual=actual, expected=expected):
                with self.assertRaises(builder.ValidationError):
                    builder.validate_program(words_at(actual), expected)
        words = words_at(0x60000000)
        variants = (words[:5] + words[6:],  # Missing load.
                    words[:6] + words[2:4] + words[6:],  # Constant, not loaded value.
                    words[:6] + (0x00058593,) + words[6:],  # ADDI cannot forge provenance.
                    words[:5] + (0x00452583,) + words[6:],  # Load wrong word.
                    words[:6] + (0x00b52023,) + words[7:])  # Store wrong word.
        for variant in variants:
            with self.subTest(words=variant):
                with self.assertRaises(builder.ValidationError):
                    builder.validate_program(variant, 0x60000000)

    def test_invalid_data_bases(self):
        for base in (True, False, None, "0x1000", 4096.0, -4, -1, 1, 2,
                     0x1001, 0xfffffffc, 0xffffffff, 0x100000000, 0x100001000):
            with self.subTest(base=base):
                with self.assertRaises(builder.ValidationError):
                    builder.validate_program(WORDS, base)
                with self.assertRaises(builder.ValidationError):
                    builder.compiler_command("clang", "ld.lld", ROOT, base)

    def test_signed_address_offset(self):
        # Address 0x1004 then SW/LW at -4; second store uses offset zero.
        words = (0x00001537, 0x00450513, 0x11F50593,
                 0xFEB52E23, 0xFFC52583, 0x00B52023, builder.HALT)
        self.assertEqual(builder.validate_program(words)["first_store_retired"], 3)

    def test_illegal_and_control_flow(self):
        for word in (0, 1, 0x0000006f, 0x00008067, 0x00000063, 0x00000073,
                     0x02050533, 0x0000000f, 0x00153593, 0x00051083,
                     0x00151593, 0x0000300b, 0x100000003):
            with self.subTest(word=hex(word)):
                self.reject((word,) + WORDS)

    def test_final_halt_and_early_halt(self):
        for words in ((), WORDS[:-1], WORDS + (builder.HALT,), (builder.HALT,),
                      WORDS[:-1] + (0x0010302b,)):
            self.reject(words)

    def test_memory_contract_and_no_stack(self):
        for index, word in ((0, 0x00002537),  # Wrong memory base.
                            (1, 0x12450593),  # Wrong first store value.
                            (1, 0x12360593),  # Unknown register read.
                            (0, 0x00001137),  # Stack register write.
                            (0, 0x000010b7),  # Return register write.
                            (2, 0x00b51023),  # SH instead of SW.
                            (3, 0x00452583),  # LW wrong address.
                            (4, 0x00b52023)):  # Second store wrong address.
            words = list(WORDS)
            words[index] = word
            with self.subTest(index=index, word=hex(word)):
                self.reject(words)
        self.reject(WORDS[:3] + WORDS[4:])  # Missing load.
        self.reject(WORDS[:4] + (WORDS[1],) + WORDS[4:])  # Replace loaded value with constant.
        self.reject(WORDS[:3] + (WORDS[3], WORDS[3]) + WORDS[4:])
        self.reject((0x13,) * 257 + WORDS)


class CliTests(unittest.TestCase):
    def test_base_zero_integer_parsing(self):
        for value, expected in (("0x60000000", 0x60000000), ("4096", 4096),
                                ("0o10000", 4096), ("0b100", 4),
                                ("0xfffffff8", 0xfffffff8), ("0", 0)):
            with self.subTest(value=value):
                self.assertEqual(builder.parse_data_base(value), expected)

    def test_invalid_cli_bases_fail_before_tools_or_writes(self):
        for value in ("true", "False", "", "0x", "01000", "1.0", "-4", "-1",
                      "1", "0x1002", "0xfffffffc", "0xffffffff", "0x100000000"):
            with self.subTest(value=value), \
                    mock.patch.object(builder, "tool_path") as tool, \
                    mock.patch.object(builder.subprocess, "run") as compile_run, \
                    contextlib.redirect_stderr(io.StringIO()):
                with self.assertRaises(SystemExit) as error:
                    builder.main(["--data-base=" + value])
                self.assertEqual(error.exception.code, 2)
                tool.assert_not_called()
                compile_run.assert_not_called()


@unittest.skipUnless(shutil.which("/usr/bin/clang") and shutil.which("/usr/bin/ld.lld"),
                     "requires clang and lld for real artifact checks")
class ArtifactTests(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.temp = tempfile.TemporaryDirectory()
        cls.addClassCleanup(cls.temp.cleanup)
        cls.directory = Path(cls.temp.name)
        cls.source = cls.directory / "sentinel.c"
        cls.linker = cls.directory / "sentinel.ld"
        cls.source_bytes = builder.SOURCE.read_bytes()
        cls.linker_bytes = builder.LINKER.read_bytes()
        cls.source.write_bytes(cls.source_bytes)
        cls.linker.write_bytes(cls.linker_bytes)
        cls.output = cls.directory / "output"
        cls.flags = ["--output-dir", str(cls.output)]
        with mock.patch.object(builder, "SOURCE", cls.source), \
                mock.patch.object(builder, "LINKER", cls.linker), \
                contextlib.redirect_stdout(io.StringIO()):
            result = builder.main(cls.flags)
        if result != 0:
            raise AssertionError("real sentinel compilation failed")
        cls.baseline = {p.name: p.read_bytes() for p in cls.output.iterdir()}

    def setUp(self):
        self.source.write_bytes(self.source_bytes)
        self.linker.write_bytes(self.linker_bytes)
        for name, data in self.baseline.items():
            (self.output / name).write_bytes(data)

    def check(self, expected, extra=()):
        with mock.patch.object(builder, "SOURCE", self.source), \
                mock.patch.object(builder, "LINKER", self.linker), \
                contextlib.redirect_stdout(io.StringIO()), \
                contextlib.redirect_stderr(io.StringIO()):
            self.assertEqual(builder.main(self.flags + ["--check"] + list(extra)), expected)

    def test_real_build_and_check_does_not_write(self):
        times = {p.name: p.stat().st_mtime_ns for p in self.output.iterdir()}
        self.check(0)
        self.assertEqual(times, {p.name: p.stat().st_mtime_ns for p in self.output.iterdir()})
        metadata = json.loads(self.baseline["metadata.json"])
        self.assertEqual(metadata["instruction_count"], len(metadata["words"]))
        self.assertEqual(metadata["instruction_count"], metadata["word_count"])
        self.assertEqual(metadata["sha256"]["source"], builder.sha256(self.source_bytes))
        self.assertEqual(len(metadata["sha256"]), 4)
        self.assertEqual(metadata["words"][-1], builder.HALT)
        self.assertEqual(metadata["data_base"], 0x1000)
        self.assertEqual(metadata["memory_addresses"], [0x1000, 0x1004])
        self.assertIn("-DMODULAR_SENTINEL_DATA_BASE=0x1000u", metadata["compiler_command"])
        self.check(0, ["--data-base", "0x1000"])

    def test_default_instruction_output_unchanged(self):
        metadata = json.loads(self.baseline["metadata.json"])
        self.assertEqual(metadata["words"], [5431, 4523411, 301303187, 11870243,
                                             337283, 11870755, builder.HALT])
        self.assertEqual(metadata["instruction_count"], 7)
        self.assertEqual(metadata["retired_count"], 7)
        self.assertEqual(metadata["first_store_retired"], 3)
        self.assertEqual(metadata["sha256"]["hex"],
                         "c0f960b5deecf68b43e1c3a0c5be84fcdd3bf57a585437a7a5b5a03384b5699a")

    def test_relocated_build_check_and_compiler_flags(self):
        default_command = json.loads(self.baseline["metadata.json"])["compiler_command"]
        for base in (0, 4, 0x60000000, 0x7ffffffc, 0x80000000, 0xfffffff8):
            with self.subTest(base=hex(base)), \
                    mock.patch.object(builder, "SOURCE", self.source), \
                    mock.patch.object(builder, "LINKER", self.linker), \
                    contextlib.redirect_stdout(io.StringIO()):
                flags = ["--data-base", hex(base)]
                self.assertEqual(builder.main(self.flags + flags), 0)
                metadata = json.loads((self.output / "metadata.json").read_bytes())
                self.assertEqual(metadata["data_base"], base)
                self.assertEqual(metadata["memory_addresses"], [base, base + 4])
                self.assertEqual(metadata["expected_value"], 0x1123)
                self.assertEqual(metadata["word_count"], len(metadata["words"]))
                self.assertEqual(metadata["sha256"]["source"], builder.sha256(self.source_bytes))
                self.assertEqual(metadata["sha256"]["linker"], builder.sha256(self.linker_bytes))
                for name in ("elf", "hex"):
                    self.assertEqual(metadata["sha256"][name], builder.sha256(
                        (self.output / ("modular_sentinel." + name)).read_bytes()))
                expected_command = [flag.replace("DATA_BASE=0x1000u", f"DATA_BASE={base:#x}u")
                                    for flag in default_command]
                self.assertEqual(metadata["compiler_command"], expected_command)
                times = {p.name: p.stat().st_mtime_ns for p in self.output.iterdir()}
                self.check(0, flags)
                self.check(0, ["--data-base", str(base)])
                self.check(1)  # Omitted option still means 0x1000, not metadata's base.
                self.check(1, ["--data-base", "0x2000"])
                self.assertEqual(times, {p.name: p.stat().st_mtime_ns
                                         for p in self.output.iterdir()})

    def test_default_artifacts_reject_wrong_explicit_base(self):
        self.check(1, ["--data-base", "0x60000000"])

    def test_missing_artifacts(self):
        for name in self.baseline:
            with self.subTest(name=name):
                path = self.output / name
                path.unlink()
                self.check(1)
                path.write_bytes(self.baseline[name])

    def test_source_and_linker_freshness(self):
        self.source.write_bytes(self.source_bytes + b"\n/* stale source */\n")
        self.check(1)
        self.source.write_bytes(self.source_bytes)
        self.linker.write_bytes(self.linker_bytes + b"\n/* stale linker */\n")
        self.check(1)

    def test_hex_tamper(self):
        (self.output / "modular_sentinel.hex").write_bytes(b"0000302b\n")
        self.check(1)

    def test_elf_tamper_even_non_code_bytes(self):
        path = self.output / "modular_sentinel.elf"
        path.write_bytes(self.baseline[path.name] + b"tamper")
        self.check(1)
        path.write_bytes(b"\x7fELF")
        self.check(1)

    def test_metadata_tamper_and_configuration(self):
        path = self.output / "metadata.json"
        original = json.loads(self.baseline[path.name])
        changes = {"schema_version": 2, "first_store_retired": 999,
                   "data_base": 0x60000000, "memory_addresses": [0x60000000, 0x60000004],
                   "expected_memory_requests": 8, "entry": 4, "max_words": 512,
                   "march": "rv32im", "words": [], "compiler_version": "fake",
                   "compiler_command": ["false"], "sha256": {}, "extra": True}
        for key, value in changes.items():
            with self.subTest(key=key):
                path.write_text(json.dumps({**original, key: value}, indent=2, sort_keys=True) + "\n")
                self.check(1)
        path.write_text("{invalid json")
        self.check(1)

    def test_incompatible_cli_configuration(self):
        with mock.patch.object(builder, "SOURCE", self.source), \
                mock.patch.object(builder, "LINKER", self.linker), \
                contextlib.redirect_stderr(io.StringIO()):
            self.assertEqual(builder.main(self.flags + ["--check", "--compiler", "/missing/clang"]), 1)


if __name__ == "__main__":
    unittest.main()