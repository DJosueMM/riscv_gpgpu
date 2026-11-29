"""Strict syntax/semantics and actual assembled ELF tests; no legacy emitter."""
import importlib.util
import json
from pathlib import Path
import struct
import sys
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[1]
spec = importlib.util.spec_from_file_location("modular_ptx32", ROOT / "scripts/build_modular_cuda_rv32.py")
m = importlib.util.module_from_spec(spec)
sys.modules[spec.name] = m
spec.loader.exec_module(m)
PTX = ROOT / "build/modular_cuda_32/vector_add.ptx"


def module(body, registers=32):
    return (".version 6.0\n.target sm_70\n.address_size 32\n"
            ".visible .entry arbitrary(.param .u32 .ptr .align 1 a,"
            ".param .u32 .ptr .align 1 b,.param .u32 .ptr .align 1 c,.param .u32 n)"
            f"{{.reg .b32 %v<{registers}>;.reg .pred %p<2>;{body}ret;}}")


def execute(words, lane):
    """Independent tiny RV32I word oracle for arbitrary straight-line ALU tests."""
    regs, pc = [0] * 32, 0
    regs[3] = lane
    for _ in range(1024):
        w = words[pc // 4]
        if w == m.HALT:
            return regs
        op, rd, f3, s, t = w & 127, (w >> 7) & 31, (w >> 12) & 7, (w >> 15) & 31, (w >> 20) & 31
        imm = ((w >> 20) ^ 2048) - 2048
        if op == 0x37:
            val = w & 0xfffff000
        elif op == 0x13:
            val = regs[s] + imm if f3 == 0 else regs[s] << ((w >> 20) & 31)
        elif op == 0x33:
            val = regs[s] + regs[t]
        else:
            raise AssertionError("oracle only executes ALU programs")
        if rd:
            regs[rd] = val & 0xffffffff
        regs[0] = 0
        pc += 4
    raise AssertionError("bounded oracle timeout")


class StrictPTXTests(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.actual = PTX.read_text()

    def reject(self, text):
        with self.assertRaises(m.ValidationError):
            m.lower(text)

    def test_actual_frontend(self):
        asm, meta = m.lower(self.actual)
        self.assertEqual(meta["ptx_instruction_count"], 22)
        self.assertEqual(meta["word_count"], 24)
        self.assertEqual(meta["guard_word_index"], 14)
        self.assertIn("x3, 0", asm)
        self.assertIn("slli x31", asm)
        self.assertNotIn("$L__BB", asm)
        self.assertEqual(len(meta["register_pool"]), 18)

    def test_u32_memory_aliases(self):
        m.lower(self.actual.replace("ld.param.b32", "ld.param.u32")
                .replace("ld.global.b32", "ld.global.u32").replace("st.global.b32", "st.global.u32"))

    def test_unsupported_operations(self):
        for op in ("mul.lo.s32", "mad.wide.s32", "add.f32", "div.u32", "bar.sync", "atom.global.add.u32",
                   "ld.global.u64", "ld.shared.b32", "st.local.b32", "cvt.u32.f32", "call", "trap",
                   "shfl.sync.bfly.b32", "vote.ballot.b32", "setp.ge.s32", "add.s64", "cvta.to.global.u64"):
            with self.subTest(op=op):
                self.reject(module(op + " %v1, %v2;"))

    def test_malformed_lexical(self):
        for bad in ("/* unterminated", "\"injection\"", "`whoami`", "#", "\\", "\x00", "*/", ".file 1 abc"):
            with self.subTest(bad=bad):
                self.reject(self.actual + bad)
        self.reject(self.actual.replace("%r4, [", "%r4,, [", 1))
        self.reject(self.actual.replace("ret;", "ret,;"))
        self.reject(self.actual.replace("ret;", "ret"))
        self.reject(self.actual.replace("ret;", "ret; junk;"))
        self.reject(self.actual[:-3])

    def test_headers_parameters_and_declarations(self):
        for old, new in ((".address_size 32", ".address_size 64"), (".version 6.0", ".version 7.0"),
                         ("sm_70", "sm_80"), (".u32 .ptr", ".u64 .ptr"), (".align 1", ".align 4"),
                         ("%r<19>", "%r<0>"), ("%r<19>", "%r<129>"), (".reg .b32", ".reg .f32"),
                         ("vector_add_param_1,", "vector_add_param_0,")):
            with self.subTest(new=new):
                self.reject(self.actual.replace(old, new, 1))
        self.reject(module("", 0))
        self.reject(module("").replace(".reg .pred", ".reg .b32 %v0;.reg .pred"))
        self.reject(module("") + module(""))

    def test_unknown_register_param_special_and_address(self):
        for old, new in (("%r17, %r16", "%r0, %r16"), ("%r4, [", "%unknown, ["),
                         ("[vector_add_param_0]", "[unknown]"), ("%tid.x", "%tid.y"),
                         ("[%r3]", "[%r3+4]"), ("[%r3]", "[0x60000400]"),
                         ("[%r3]", "[%r0]"), ("%p1, %r14", "%p9, %r14")):
            with self.subTest(new=new):
                self.reject(self.actual.replace(old, new, 1))

    def test_guard_restrictions(self):
        for old, new in (("@%p1", "@!%p1"), ("@%p1", "@%p0"), ("@%p1 bra", "bra"),
                         ("$L__BB0_2;", "$missing;"), ("$L__BB0_2:", "$L__BB0_2: mov.u32 %r0,0;"),
                         ("ret;", "ret; ret;")):
            with self.subTest(new=new):
                self.reject(self.actual.replace(old, new, 1))
        self.reject(module("mov.u32 %v1,0; $unused: "))
        self.reject(self.actual.replace("@%p1 bra", "mov.u32 %r0,0; @%p1 bra"))
        self.reject(self.actual.replace("$L__BB0_2:", "$L__BB0_2:\n$another:"))

    def test_integer_and_shift_edges(self):
        for value in ("-2147483648", "4294967295", "0xffffffff", "0", "001"):
            m.lower(module(f"mov.u32 %v1,{value}; shl.b32 %v2,%v1,31;"))
        for value in ("4294967296", "-2147483649", "1.5", "0x", "+1"):
            with self.subTest(value=value):
                self.reject(module(f"mov.u32 %v1,{value};"))
        for value in ("32", "33", "-1", "%v1"):
            self.reject(module(f"mov.u32 %v1,1; shl.b32 %v2,%v1,{value};"))

    def test_mad_proved_multiplier_only(self):
        for value in (0, 1, 2, 4, 8, 0x80000000):
            m.lower(module(f"mov.u32 %v1,%tid.x; mov.u32 %v2,{value}; mad.lo.s32 %v3,%v1,%v2,%v1;"))
        for value in (3, 5, 0xffffffff):
            self.reject(module(f"mov.u32 %v1,%tid.x; mov.u32 %v2,{value}; mad.lo.s32 %v3,%v1,%v2,%v1;"))
        self.reject(module("mov.u32 %v1,%tid.x; mad.lo.s32 %v2,%v1,%v1,%v1;"))
        # An overwritten constant must not survive unknown parameter load.
        self.reject(module("mov.u32 %v1,4; ld.param.u32 %v1,[n]; mov.u32 %v2,%tid.x; mad.lo.s32 %v3,%v1,%v2,%v2;"))

    def test_allocator_liveness_and_exhaustion(self):
        body = "".join(f"mov.u32 %v{i},{i};" for i in range(1, 20))
        body += "".join(f"add.u32 %v0,%v{i},1;" for i in range(1, 20))
        self.reject(module(body))
        # >18 virtual registers is legal if <=18 are simultaneously live.
        m.lower(module("".join(f"mov.u32 %v{i},{i}; add.u32 %v{i},%v{i},1;" for i in range(1, 30))))

    def test_size_limits(self):
        self.reject(" " * 65537)
        self.reject(module("mov.u32 %v1,0;" * 129))
        self.reject(module("mov.u32 %v1,0x12345678;" * 128))


class ActualELFTests(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.temp = tempfile.TemporaryDirectory(dir=ROOT / "build", prefix="ptx32_unit_")
        cls.out = Path(cls.temp.name)
        cls.meta = m.build(PTX, cls.out)
        cls.elf = (cls.out / "vector_add.elf").read_bytes()
        cls.words = m.parse_elf(cls.elf)

    @classmethod
    def tearDownClass(cls):
        cls.temp.cleanup()

    def test_machine_and_hashes(self):
        self.assertEqual(len(self.words), 24)
        self.assertEqual(self.meta["sha256"]["ptx"], m.sha(PTX.read_bytes()))
        self.assertEqual(self.meta["sha256"]["elf"], m.sha(self.elf))
        self.assertEqual(self.meta["sha256"]["hex"], m.sha((self.out / "vector_add.hex").read_bytes()))
        self.assertEqual(self.meta["machine_inventory"], {"ADD": 5, "ADDI": 7, "BGEU": 1, "HALT": 1,
                                                         "LUI": 1, "LW": 6, "SLLI": 2, "SW": 1})
        self.assertFalse(self.meta["integrated_system_abi_proven"])
        self.assertFalse(self.meta["hardware_executed"])

    def test_all_truncations(self):
        for length in range(len(self.elf)):
            with self.subTest(length=length), self.assertRaises(m.ValidationError):
                m.parse_elf(self.elf[:length])

    def test_invalid_elf_header_fields(self):
        for offset, fmt, values in ((0, "B", [0]), (4, "B", [2]), (5, "B", [2]), (7, "B", [3]),
                                    (16, "H", [1, 3]), (18, "H", [62]), (20, "I", [0, 2]),
                                    (24, "I", [4]), (28, "I", [0, 53, 0xffffffff]),
                                    (32, "I", [0, 53, 0xffffffff]), (36, "I", [1, 2, 4]),
                                    (40, "H", [0]), (42, "H", [0]), (44, "H", [0, 2]),
                                    (46, "H", [0]), (48, "H", [0, 0xffff]), (50, "H", [0, 0xffff])):
            for value in values:
                data = bytearray(self.elf)
                struct.pack_into("<" + fmt, data, offset, value)
                with self.subTest(offset=offset, value=value), self.assertRaises(m.ValidationError):
                    m.parse_elf(data)

    def test_invalid_segments_and_sections(self):
        ph = struct.unpack_from("<I", self.elf, 28)[0]
        sh = struct.unpack_from("<I", self.elf, 32)[0]
        for offset, value in ((ph, 2), (ph + 4, 0), (ph + 8, 4), (ph + 12, 4),
                              (ph + 16, 1024), (ph + 20, 1000), (ph + 24, 7), (ph + 28, 3),
                              (sh + 40, 0xffffffff), (sh + 44, 4), (sh + 48, 7),
                              (sh + 56, 0), (sh + 60, 0xffffffff)):
            data = bytearray(self.elf)
            struct.pack_into("<I", data, offset, value)
            with self.subTest(offset=offset), self.assertRaises(m.ValidationError):
                m.parse_elf(data)

    def test_illegal_machine_words_even_inside_valid_elf(self):
        ph = struct.unpack_from("<I", self.elf, 28)[0]
        code = struct.unpack_from("<I", self.elf, ph + 4)[0]
        for word in (0, 0xffffffff, 0x025282b3, 0x40029293, 0x00000073,
                     0x00002183, 0x0000302b, 0x0000006f, 0x600001b7):
            data = bytearray(self.elf)
            struct.pack_into("<I", data, code, word)
            with self.subTest(word=hex(word)), self.assertRaises(m.ValidationError):
                m.parse_elf(data)
        for index in (14, 23):
            data = bytearray(self.elf)
            struct.pack_into("<I", data, code + index * 4, 0x00000013)
            if index == 23:
                with self.assertRaises(m.ValidationError):
                    m.parse_elf(data)
        bad = list(self.words)
        bad[14] ^= 1 << 8
        with self.assertRaises(m.ValidationError):
            m.validate_words(bad)

    def test_generic_not_vector_add_template(self):
        body = ("mov.u32 %v1,%tid.x; mov.u32 %v2,8; mad.lo.s32 %v3,%v1,%v2,%v1;"
                "shl.b32 %v4,%v3,1; add.u32 %v4,%v4,0xfffffff9;"
                "mov.u32 %v5,0x80000000; add.s32 %v6,%v5,%v4;")
        ptx = self.out / "generic.ptx"
        ptx.write_text(module(body))
        out = self.out / "generic"
        meta = m.build(ptx, out)
        words = m.parse_elf((out / "vector_add.elf").read_bytes())
        # Last ADD destination discovered from machine code, never a fixed register mapping.
        rd = (words[-2] >> 7) & 31
        for lane in range(4):
            self.assertEqual(execute(words, lane)[rd], (0x80000000 + lane * 18 - 7) & 0xffffffff)
        self.assertEqual(meta["entry_name"], "arbitrary")
        self.assertNotEqual(words, self.words)

    def test_sanitized_names_and_rebuild_failure(self):
        ptx = self.out / "renamed.ptx"
        text = PTX.read_text().replace("vector_add", "not_a_template").replace("$L__BB0_2", "$exit_7")
        ptx.write_text(text)
        out = self.out / "rename"
        meta = m.build(ptx, out)
        self.assertEqual(tuple(meta["words"]), self.words)
        ptx.write_text(text + " invalid")
        with self.assertRaises(m.ValidationError):
            m.build(ptx, out)
        self.assertFalse((out / "vector_add.meta.json").exists())
        with self.assertRaises(m.ValidationError):
            m.build(PTX, Path("/tmp/outside_modular_workspace"))
        ptx.write_text(text.replace("$exit_7", "$exit_7; .word 0xffffffff"))
        with self.assertRaises(m.ValidationError):
            m.lower(ptx.read_text())


if __name__ == "__main__":
    unittest.main()