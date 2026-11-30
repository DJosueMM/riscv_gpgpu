"""Compare independently assembled RV32I .text to the fixed built-in vector.

Build verification only. This parser cannot pass arbitrary instructions to the
runner: the runner exposes no image input and contains its own constexpr vector.
"""
import argparse
from pathlib import Path
import re
import struct

ROOT = Path(__file__).resolve().parents[1]


def verify(path):
    data = path.read_bytes()
    if len(data) < 52 or data[:7] != b"\x7fELF\x01\x01\x01":
        raise ValueError("expected little-endian ELF32")
    if struct.unpack_from("<HH", data, 16) != (1, 243):
        raise ValueError("expected RISC-V relocatable object")
    shoff = struct.unpack_from("<I", data, 32)[0]
    size, count, strings = struct.unpack_from("<HHH", data, 46)
    if size != 40 or strings >= count or shoff + size * count > len(data):
        raise ValueError("invalid section table")
    sections = [struct.unpack_from("<10I", data, shoff + i * size) for i in range(count)]
    s = sections[strings]
    names = data[s[4]:s[4]+s[5]]
    text = []
    for s in sections:
        name = names[s[0]:].split(b"\0", 1)[0]
        if name == b".text":
            if s[4] + s[5] > len(data) or s[5] != 32:
                raise ValueError("invalid fixed text size")
            text.append(data[s[4]:s[4]+s[5]])
        if s[1] in (4, 9) and s[5]:
            raise ValueError("no relocations permitted")
    if len(text) != 1:
        raise ValueError("exactly one text section required")
    header = (ROOT / "driver/src/modular_board_lane.h").read_text()
    body = header.split("program {",1)[1].split("};",1)[0]
    builtin = [int(w,16) for w in re.findall(r"0x[0-9a-fA-F]+",body)]
    words = list(struct.unpack("<8I", text[0]))
    # Third independent literal contract, not just equality of two generated files.
    expected = [0x600005b7,0x10058593,0x32100513,0x00a5a023,
                0x0005a603,0x00160613,0x04c5a023,0x302b]
    if words != builtin or words != expected:
        raise ValueError("assembled instructions differ from exact approved mask vector")
    return words


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("object",type=Path)
    args = parser.parse_args()
    verify(args.object)
    print("PASS independently assembled RV32I vector: 8 exact words, no relocations")