"""Negative and positive tests of independent fixed-vector build verification."""
import importlib.util
from pathlib import Path
import struct
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[1]
spec = importlib.util.spec_from_file_location("lane_verify", ROOT / "scripts/verify_modular_lane_vector.py")
verify = importlib.util.module_from_spec(spec)
spec.loader.exec_module(verify)
OBJECT = ROOT / "build/modular_board_lane/modular_lane_mask.o"


class VectorVerification(unittest.TestCase):
    def check_bad(self, data):
        with tempfile.TemporaryDirectory() as tmp:
            path = Path(tmp) / "bad.o"
            path.write_bytes(data)
            with self.assertRaises(ValueError): verify.verify(path)

    def test_exact(self):
        self.assertEqual(len(verify.verify(OBJECT)),8)

    def test_truncated_header(self):
        self.check_bad(OBJECT.read_bytes()[:20])

    def test_wrong_machine(self):
        data = bytearray(OBJECT.read_bytes()); struct.pack_into("<H",data,18,62)
        self.check_bad(data)

    def test_wrong_endian(self):
        data = bytearray(OBJECT.read_bytes()); data[5] = 2; self.check_bad(data)

    def test_wrong_table(self):
        data = bytearray(OBJECT.read_bytes()); struct.pack_into("<I",data,32,len(data)+40)
        self.check_bad(data)

    def text_section(self, data):
        shoff = struct.unpack_from("<I",data,32)[0]
        size, count, names_index = struct.unpack_from("<HHH",data,46)
        names = struct.unpack_from("<10I",data,shoff+size*names_index)
        strings = data[names[4]:names[4]+names[5]]
        for i in range(count):
            pos = shoff+size*i; section = struct.unpack_from("<10I",data,pos)
            if strings[section[0]:].split(b"\0",1)[0] == b".text": return pos, section[4]
        self.fail("missing text")

    def test_arbitrary_instruction(self):
        data = bytearray(OBJECT.read_bytes()); _, pos = self.text_section(data)
        struct.pack_into("<I",data,pos,0x13); self.check_bad(data)

    def test_relocation(self):
        data = bytearray(OBJECT.read_bytes()); pos, _ = self.text_section(data)
        struct.pack_into("<I",data,pos+4,4); self.check_bad(data)

    def test_wrong_text_size(self):
        data = bytearray(OBJECT.read_bytes()); pos, _ = self.text_section(data)
        struct.pack_into("<I",data,pos+20,28); self.check_bad(data)


if __name__ == "__main__": unittest.main()