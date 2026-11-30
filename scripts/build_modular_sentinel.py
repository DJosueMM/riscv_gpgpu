#!/usr/bin/env python3
"""Compile the isolated modular sentinel; validate ELF and fail-closed ROM assets.

Public test APIs: parse_elf(bytes) -> Image (entry, words tuples),
validate_program(words, data_base=0x1000) -> execution metadata dict;
both raise ValidationError.
Only a conservative straight-line core subset (LUI/ADDI/LW/SW/HALT) is accepted.
--check never rebuilds: it re-parses ELF and compares ALL metadata and hex bytes,
including source/linker hashes and the current compiler command/version.
"""

import argparse
from dataclasses import dataclass
import hashlib
import json
from pathlib import Path
import shutil
import struct
import subprocess
import sys


ROOT = Path(__file__).resolve().parents[1]
SOURCE = ROOT / "tests/fpga/kernels/modular_sentinel.c"
LINKER = ROOT / "tests/fpga/kernels/modular_sentinel.ld"
HALT = 0x0000302B
MAX_WORDS = 256
ELF_HEADER = struct.Struct("<16sHHIIIIIHHHHHH")
PROGRAM_HEADER = struct.Struct("<IIIIIIII")
SECTION_HEADER = struct.Struct("<IIIIIIIIII")


class ValidationError(ValueError):
    """Untrusted, stale, or unsupported sentinel artifact."""


@dataclass(frozen=True)
class Image:
    entry: int
    words: tuple


def require(condition, message):
    if not condition:
        raise ValidationError(message)


def region(data, offset, size, label):
    require(0 <= offset <= len(data) and 0 <= size <= len(data) - offset,
            f"truncated/out-of-bounds {label}")
    return data[offset:offset + size]


def overlaps(a, b):
    return a[0] < b[1] and b[0] < a[1]


def parse_elf(data):
    """Parse ELF32 LE ET_EXEC/RISC-V; return a contiguous PC-zero ROM image.

    One RX PT_LOAD is required, without BSS. Optional R-only PT_LOADs may
    contain only ELF/program headers, never runtime data. Load file/memory
    ranges cannot overlap. Extended ELF numbering is intentionally rejected.
    Section tables, when present, must also be structurally bounded.
    """
    region(data, 0, ELF_HEADER.size, "ELF header")
    (ident, kind, machine, version, entry, phoff, shoff, flags, ehsize,
     phentsize, phnum, shentsize, shnum, shstrndx) = ELF_HEADER.unpack_from(data)
    require(ident[:7] == b"\x7fELF\x01\x01\x01", "expected ELF32 little-endian v1")
    require(ident[7:] == bytes(9), "unsupported ELF ABI/ident padding")
    require(kind == 2 and machine == 243 and version == 1, "expected RISC-V ET_EXEC v1")
    require(flags == 0, "expected RV32I soft-float flags (no compressed ISA)")
    require(ehsize == 52 and phentsize == 32, "invalid ELF/program header size")
    require(0 < phnum < 0xffff and phoff >= ehsize and phoff % 4 == 0,
            "invalid program table offset/count")
    phend = phoff + phnum * phentsize
    region(data, phoff, phnum * phentsize, "program table")
    if shnum:
        require(shnum < 0xff00 and shentsize == 40 and shoff >= ehsize and shoff % 4 == 0,
                "invalid section table")
        require(shstrndx < shnum, "invalid section string table index")
        region(data, shoff, shnum * shentsize, "section table")
        require(not overlaps((shoff, shoff + shnum * 40), (0, phend)),
                "overlapping header tables")
        for i in range(shnum):
            section = SECTION_HEADER.unpack_from(data, shoff + i * 40)
            if section[1] not in (0, 8):  # SHT_NULL/SHT_NOBITS have no file payload.
                region(data, section[4], section[5], "section data")
    else:
        require(shoff == 0 and shstrndx == 0 and shentsize in (0, 40),
            "unsupported extended section numbering/header size")
    loads = []
    executable = []
    for i in range(phnum):
        (ptype, offset, vaddr, paddr, filesz, memsz, permissions,
         align) = PROGRAM_HEADER.unpack_from(data, phoff + i * phentsize)
        region(data, offset, filesz, "segment data")
        if ptype != 1:
            require(ptype in (0, 6, 0x6474e551), "unsupported program header type")
            require(ptype != 0x6474e551 or permissions == 6,
                    "executable/invalid stack declaration")
            continue
        require(filesz > 0 and filesz == memsz, "empty load or BSS is unsupported")
        require(vaddr == paddr and vaddr + memsz <= 0x100000000,
                "invalid load address")
        require(align in (0, 1) or (align & (align - 1) == 0 and
                vaddr % align == offset % align), "invalid segment alignment")
        require(permissions in (4, 5), "writable/invalid PT_LOAD permissions")
        file_range, memory_range = (offset, offset + filesz), (vaddr, vaddr + memsz)
        for previous_file, previous_memory in loads:
            require(not overlaps(file_range, previous_file) and
                    not overlaps(memory_range, previous_memory), "overlapping PT_LOADs")
        loads.append((file_range, memory_range))
        if permissions == 5:
            require(not overlaps(file_range, (0, phend)), "executable overlaps ELF headers")
            require(not shnum or not overlaps(file_range, (shoff, shoff + shnum * 40)),
                    "executable overlaps section table")
            require(vaddr == 0 and filesz % 4 == 0 and filesz <= MAX_WORDS * 4,
                    "executable must be word-aligned at PC zero, <=256 words")
            require(entry % 4 == 0 and vaddr <= entry < vaddr + filesz,
                    "entry outside/alignment of executable")
            executable.append(region(data, offset, filesz, "executable"))
        else:
            require(offset + filesz <= phend and (offset + filesz <= ehsize or
                    offset >= phoff or phoff == ehsize), "non-header R-only runtime data")
    require(len(executable) == 1, "expected exactly one executable PT_LOAD")
    require(entry == 0, "entry must equal PC zero (no skipped instructions)")
    code = executable[0]
    return Image(entry, struct.unpack(f"<{len(code) // 4}I", code))


def signed12(value):
    return (value & 0x7ff) - (value & 0x800)


def validate_data_base(data_base):
    """Require two aligned unsigned-32-bit words without address wraparound."""
    require(type(data_base) is int and 0 <= data_base <= 0xfffffff8 and
            data_base % 4 == 0,
            "data base must be a 4-byte-aligned unsigned 32-bit integer "
            "with room for two words (maximum 0xfffffff8)")
    return data_base


def parse_data_base(value):
    try:
        return validate_data_base(int(value, 0))
    except ValueError as exc:
        raise argparse.ArgumentTypeError(str(exc)) from exc


def validate_program(words, data_base=0x1000):
    """Validate and symbolically execute the narrow sentinel contract.

    Registers start UNKNOWN, not zero (except x0); any use of sp/ra is rejected.
    The load has a provenance token so storing a constant instead of the loaded
    value cannot masquerade as a load/store sentinel. first_store_retired is the
    zero-based first SW index: retired instructions while its B response stalls.
    """
    validate_data_base(data_base)
    loaded = f"loaded:{data_base:#x}"
    require(0 < len(words) <= MAX_WORDS, "invalid word count")
    require(words[-1] == HALT, "final instruction must be exact custom HALT")
    registers = [None] * 32
    registers[0] = 0
    accesses = []
    for index, word in enumerate(words):
        require(0 <= word <= 0xffffffff and word & 3 == 3, "compressed/non-word instruction")
        if word == HALT:
            require(index == len(words) - 1, "early HALT")
            continue
        op, rd, f3 = word & 127, (word >> 7) & 31, (word >> 12) & 7
        rs1, rs2 = (word >> 15) & 31, (word >> 20) & 31
        require(op in (0x37, 0x13, 0x03, 0x23), "unsupported instruction/control flow")
        used = [rd] if op == 0x37 else ([rs1, rs2] if op == 0x23 else [rd, rs1])
        require(not any(reg in (1, 2) for reg in used), "stack/return-address register used")
        value = None
        if op == 0x37:
            value = word & 0xfffff000
        else:
            require(f3 == (0 if op == 0x13 else 2), "only ADDI/LW/SW supported")
            base = registers[rs1]
            require(isinstance(base, int), "unknown/nonconstant register operand")
            imm = signed12(((word >> 25) << 5 | ((word >> 7) & 31))
                           if op == 0x23 else word >> 20)
            address = (base + imm) & 0xffffffff
            if op == 0x13:
                value = address
            elif op == 0x03:
                require(len(accesses) == 1 and address == data_base, "unexpected LW")
                accesses.append(("LW", address, index))
                value = loaded
            else:
                expected = 0x1123 if not accesses else loaded
                require(len(accesses) in (0, 2) and
                    address == (data_base if not accesses else data_base + 4) and
                        registers[rs2] == expected, "unexpected SW address/value/order")
                accesses.append(("SW", address, index))
        if op != 0x23 and rd:
            registers[rd] = value
    require([a[0] for a in accesses] == ["SW", "LW", "SW"], "expected exactly SW/LW/SW")
    return {"instruction_count": len(words), "retired_count": len(words),
            "first_store_retired": accesses[0][2], "lanes": 4,
            "expected_memory_requests": 12, "expected_memory_responses": 12,
            "expected_value": 0x1123, "data_base": data_base,
            "memory_addresses": [data_base, data_base + 4]}


def sha256(data):
    return hashlib.sha256(data).hexdigest()


def tool_path(name):
    found = shutil.which(name)
    require(found is not None, f"tool not found: {name}")
    return str(Path(found).absolute())


def compiler_command(compiler, linker, output, data_base=0x1000):
    validate_data_base(data_base)
    return [compiler, "--target=riscv32-unknown-elf", "-march=rv32i", "-mabi=ilp32",
            "-O2", "-std=c11", "-ffreestanding", "-nostdlib", "-fno-builtin",
            "-fno-stack-protector", "-fno-unwind-tables", "-fno-asynchronous-unwind-tables",
            "-fno-pic", "-fno-pie", "-mno-relax", "-msmall-data-limit=0",
            f"-DMODULAR_SENTINEL_DATA_BASE={data_base:#x}u",
            f"--ld-path={linker}", "-Wl,--no-relax,--build-id=none,--orphan-handling=error",
            f"-Wl,-T,{LINKER}", str(SOURCE), "-o", str(output / "modular_sentinel.elf")]


def artifacts(output, compiler, linker, command, data_base=0x1000):
    elf = (output / "modular_sentinel.elf").read_bytes()
    image = parse_elf(elf)
    execution = validate_program(image.words, data_base)
    hex_data = "".join(f"{word:08x}\n" for word in image.words).encode("ascii")
    metadata = {"schema_version": 1, "target": "riscv32-unknown-elf",
                "march": "rv32i", "mabi": "ilp32", "optimization": "-O2",
                "pc_base": 0, "entry": image.entry, "max_words": MAX_WORDS,
                "words": list(image.words), "word_count": len(image.words), **execution,
                "compiler_command": command,
                "compiler_version": subprocess.check_output([compiler, "--version"], text=True).strip(),
                "linker_version": subprocess.check_output([linker, "--version"], text=True).strip(),
                "sha256": {"source": sha256(SOURCE.read_bytes()),
                           "linker": sha256(LINKER.read_bytes()),
                           "elf": sha256(elf), "hex": sha256(hex_data)}}
    return hex_data, metadata


def main(argv=None):
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--output-dir", type=Path, default=ROOT / "build/modular_sentinel")
    parser.add_argument("--data-base", type=parse_data_base, default=0x1000,
                        help="aligned two-word data base (base-0 integer; default: 0x1000)")
    parser.add_argument("--compiler", default="/usr/bin/clang")
    parser.add_argument("--linker", default="/usr/bin/ld.lld")
    parser.add_argument("--check", action="store_true", help="validate existing assets without rebuilding")
    args = parser.parse_args(argv)
    try:
        output = args.output_dir.resolve()
        compiler, linker = tool_path(args.compiler), tool_path(args.linker)
        command = compiler_command(compiler, linker, output, args.data_base)
        if not args.check:
            output.mkdir(parents=True, exist_ok=True)
            # A failed rebuild must never leave apparently current metadata.
            (output / "metadata.json").unlink(missing_ok=True)
            subprocess.run(command, check=True)
        hex_data, metadata = artifacts(output, compiler, linker, command, args.data_base)
        hex_path, meta_path = output / "modular_sentinel.hex", output / "metadata.json"
        expected_meta = (json.dumps(metadata, indent=2, sort_keys=True) + "\n").encode()
        if args.check:
            require(hex_path.read_bytes() == hex_data, "stale/tampered hex")
            require(meta_path.read_bytes() == expected_meta, "stale/tampered metadata or source/configuration")
        else:
            hex_path.write_bytes(hex_data)
            meta_path.write_bytes(expected_meta)
        print(f"{'Validated' if args.check else 'Built'} {output}: "
              f"{metadata['instruction_count']} words, first_store_retired={metadata['first_store_retired']}")
        return 0
    except (OSError, ValueError, subprocess.SubprocessError) as exc:
        print(f"sentinel: {exc}", file=sys.stderr)
        return 1


if __name__ == "__main__":
    sys.exit(main())