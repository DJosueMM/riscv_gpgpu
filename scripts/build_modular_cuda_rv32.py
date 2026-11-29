#!/usr/bin/env python3
"""Independent, fail-closed PTX32 -> RV32I experimental core-only bridge."""
import argparse
from collections import Counter
from dataclasses import dataclass
import hashlib
import json
from pathlib import Path
import re
import struct
import subprocess
import sys
import tempfile

ROOT = Path(__file__).resolve().parents[1]
HALT = 0x302b
PARAM_BASE = 0x60000300
POOL = tuple(range(5, 23))  # 18 registers; never gp, sp, ra or scratch/base.
LINKER = """OUTPUT_ARCH(riscv)
ENTRY(_start)
PHDRS { code PT_LOAD FLAGS(5); }
SECTIONS {
 . = 0;
 .text : { *(.text) } :code
 .symtab 0 : { *(.symtab) } :NONE
 .shstrtab 0 : { *(.shstrtab) } :NONE
 .strtab 0 : { *(.strtab) } :NONE
 /DISCARD/ : { *(.riscv.attributes) *(.comment) }
}
"""


class ValidationError(ValueError):
    pass


def require(ok, message):
    if not ok:
        raise ValidationError(message)


def sha(data):
    return hashlib.sha256(data).hexdigest()


def lex(text):
    require(len(text.encode()) <= 65536, "PTX too large")
    # Consume EVERY character, including comments. No regex-search skipping.
    pattern = re.compile(r"\s+|//[^\n]*|/\*.*?\*/|0[xX][0-9a-fA-F]+|"
                         r"[0-9]+(?:\.[0-9]+)?|[%.$]?[A-Za-z_][A-Za-z_0-9.]*|"
                         r"[(){}\[\]<>,;:@!+-]", re.S)
    tokens, pos = [], 0
    while pos < len(text):
        m = pattern.match(text, pos)
        require(m is not None, f"invalid PTX character at offset {pos}")
        token = m.group()
        if not (token.isspace() or token.startswith(("//", "/*"))):
            tokens.append(token)
        pos = m.end()
    return tokens


@dataclass(frozen=True)
class Instruction:
    op: str
    args: tuple


@dataclass(frozen=True)
class Kernel:
    entry: str
    params: tuple
    registers: frozenset
    predicates: frozenset
    instructions: tuple
    label: str | None


class Parser:
    def __init__(self, text):
        self.tokens = lex(text)
        self.pos = 0

    def pop(self):
        require(self.pos < len(self.tokens), "unexpected end of PTX")
        token = self.tokens[self.pos]
        self.pos += 1
        return token

    def peek(self):
        return self.tokens[self.pos] if self.pos < len(self.tokens) else None

    def expect(self, token):
        require(self.pop() == token, f"expected {token}")

    def name(self):
        name = self.pop()
        require(re.fullmatch(r"[A-Za-z_][A-Za-z_0-9]*", name), "invalid identifier")
        return name

    def parse(self):
        for key, value in ((".version", "6.0"), (".target", "sm_70"),
                           (".address_size", "32")):
            self.expect(key)
            self.expect(value)
        if self.peek() == ".visible":
            self.pop()
        self.expect(".entry")
        entry = self.name()
        self.expect("(")
        params = []
        for i in range(4):
            self.expect(".param")
            self.expect(".u32")
            if i < 3:
                self.expect(".ptr")
                self.expect(".align")
                self.expect("1")
            params.append(self.name())
            self.expect("," if i < 3 else ")")
        require(len(set(params)) == 4, "duplicate parameters")
        self.expect("{")
        regs, preds = set(), set()
        while self.peek() == ".reg":
            self.pop()
            kind = self.pop()
            require(kind in (".b32", ".u32", ".s32", ".pred"), "unsupported register type")
            name = self.pop()
            require(re.fullmatch(r"%[A-Za-z_][A-Za-z_0-9]*", name), "invalid register")
            names = [name]
            if self.peek() == "<":
                self.pop()
                count = self.pop()
                require(count.isdecimal() and 0 < int(count) <= 128, "invalid register count")
                self.expect(">")
                names = [name + str(i) for i in range(int(count))]
            self.expect(";")
            for n in names:
                require(n not in regs | preds, "duplicate register declaration")
                (preds if kind == ".pred" else regs).add(n)
        code, label = [], None
        while self.peek() != "}":
            token = self.pop()
            if self.peek() == ":":
                require(re.fullmatch(r"\$?[A-Za-z_][A-Za-z_0-9]*", token), "invalid label")
                require(label is None, "only one exit label supported")
                label = token
                self.pop()
                require(self.peek() == "ret", "label must precede final ret")
                continue
            if token == "@":
                pred = self.pop()
                require(pred in preds, "unknown/negated predicate")
                self.expect("bra")
                target = self.pop()
                self.expect(";")
                code.append(Instruction("bra", (pred, target)))
                continue
            args, current = [], []
            while self.peek() != ";":
                part = self.pop()
                if part == ",":
                    require(current, "empty operand")
                    args.append(tuple(current))
                    current = []
                else:
                    current.append(part)
            self.pop()
            if current:
                args.append(tuple(current))
            elif args:
                raise ValidationError("trailing comma")
            code.append(Instruction(token, tuple(args)))
            require(len(code) <= 128, "too many instructions")
        self.expect("}")
        require(self.peek() is None, "trailing PTX/module content")
        require(code and code[-1] == Instruction("ret", ()), "final ret required")
        return Kernel(entry, tuple(params), frozenset(regs), frozenset(preds), tuple(code), label)


def literal(token):
    require(re.fullmatch(r"-?(?:0[xX][0-9a-fA-F]+|[0-9]+)", token), "invalid integer")
    value = int(token, 16 if "x" in token.lower() else 10)
    require(-0x80000000 <= value <= 0xffffffff, "integer outside 32 bits")
    return value & 0xffffffff


def scalar(arg):
    if len(arg) == 2 and arg[0] == "-":
        return "-" + arg[1]
    require(len(arg) == 1, "expected scalar operand")
    return arg[0]


def memory(arg):
    require(len(arg) == 3 and arg[0] == "[" and arg[-1] == "]", "only [register/param] addresses supported")
    return arg[1]


def lower(text):
    k = Parser(text).parse()
    # Exact op/type allowlist; predicate operations are fused into one branch.
    arities = {"ld.param.b32": 2, "ld.param.u32": 2, "mov.u32": 2,
               "cvta.to.global.u32": 2, "shl.b32": 3, "add.s32": 3,
               "add.u32": 3, "mad.lo.s32": 4, "setp.ge.u32": 3,
               "bra": 2, "ld.global.b32": 2, "ld.global.u32": 2,
               "st.global.b32": 2, "st.global.u32": 2, "ret": 0}
    code = k.instructions
    for i, ins in enumerate(code):
        require(ins.op in arities and len(ins.args) == arities.get(ins.op),
                f"unsupported opcode/arity: {ins.op}")
        require(ins.op != "ret" or i == len(code) - 1, "early ret")
        if ins.op == "setp.ge.u32":
            require(i + 1 < len(code) and code[i + 1].op == "bra" and
                    scalar(ins.args[0]) == code[i + 1].args[0], "predicate must feed immediate branch")
        if ins.op == "bra":
            require(i > 0 and code[i - 1].op == "setp.ge.u32" and
                    ins.args[1] == k.label, "only forward guard to final ret supported")
    require(sum(x.op == "bra" for x in code) <= 1, "multiple guards unsupported")
    require((k.label is not None) == any(x.op == "bra" for x in code), "unused/missing exit label")
    # Linear liveness is valid here: the only join has no register reads (HALT).
    last = {}
    for i, ins in enumerate(code):
        for arg in ins.args if ins.op != "bra" else ():
            for token in arg:
                if token in k.registers:
                    last[token] = i
    allocated, defined, known, free = {}, set(), {}, list(POOL)
    lines = [".option norvc", ".option norelax", ".text", ".globl _start", "_start:"]
    counts, ranges = [], []
    guard = None
    word_count = 0

    def emit(line):
        nonlocal word_count
        lines.append("  " + line)
        word_count += 1

    def constant(reg, value):
        value &= 0xffffffff
        signed = value if value < 0x80000000 else value - 0x100000000
        if -2048 <= signed <= 2047:
            emit(f"addi x{reg}, x0, {signed}")
        else:
            hi = ((value + 0x800) >> 12) & 0xfffff
            lo = ((value & 0xfff) ^ 0x800) - 0x800
            emit(f"lui x{reg}, {hi}")
            if lo:
                emit(f"addi x{reg}, x{reg}, {lo}")

    def dest(arg):
        name = scalar(arg)
        require(name in k.registers, "destination is not declared 32-bit register")
        if name not in allocated:
            require(free, "18-register allocator exhausted (no spilling)")
            allocated[name] = free.pop(0)
        return name, allocated[name]

    def source(arg, scratch):
        name = scalar(arg)
        if name.startswith("%"):
            require(name in defined and name in allocated, "undefined/unsupported register read: " + name)
            return allocated[name], known.get(name)
        value = literal(name)
        constant(scratch, value)
        return scratch, value

    constant(30, PARAM_BASE)  # uniform parameter-block base, NOT lane input.
    prologue = word_count
    for i, ins in enumerate(code):
        begin, op, a = word_count, ins.op, ins.args
        name, d, value = None, None, None
        if op.startswith("ld.param."):
            name, d = dest(a[0])
            param = memory(a[1])
            require(param in k.params, "unknown parameter")
            emit(f"lw x{d}, {k.params.index(param) * 4}(x30)")
        elif op == "mov.u32":
            name, d = dest(a[0])
            special = scalar(a[1])
            if special == "%tid.x":
                emit(f"addi x{d}, x3, 0")
            elif special in ("%ctaid.x", "%ntid.x"):
                value = 0 if special == "%ctaid.x" else 4
                constant(d, value)
            else:
                s, value = source(a[1], 31)
                emit(f"addi x{d}, x{s}, 0")
        elif op == "cvta.to.global.u32":
            name, d = dest(a[0])
            s, value = source(a[1], 31)
            emit(f"addi x{d}, x{s}, 0")
        elif op.startswith("add.") or op == "shl.b32":
            name, d = dest(a[0])
            s, v = source(a[1], 31)
            if op == "shl.b32":
                shift = literal(scalar(a[2]))
                require(shift <= 31, "PTX shift >=32 differs from RV masking; unsupported")
                emit(f"slli x{d}, x{s}, {shift}")
                value = None if v is None else (v << shift) & 0xffffffff
            else:
                t, w = source(a[2], 29)
                emit(f"add x{d}, x{s}, x{t}")
                value = None if v is None or w is None else (v + w) & 0xffffffff
        elif op == "mad.lo.s32":
            name, d = dest(a[0])
            s, v = source(a[1], 31)
            t, w = source(a[2], 29)
            u, z = source(a[3], 28)
            # Only a proved constant 0 or power-of-two multiplier. No RV32M.
            if w is not None and w > 0 and w & (w - 1) == 0:
                emit(f"slli x31, x{s}, {w.bit_length() - 1}")
            elif v is not None and v > 0 and v & (v - 1) == 0:
                emit(f"slli x31, x{t}, {v.bit_length() - 1}")
            elif v == 0 or w == 0:
                emit("addi x31, x0, 0")
            else:
                raise ValidationError("mad requires known zero/power-of-two multiplier")
            emit(f"add x{d}, x31, x{u}")
            value = None if None in (v, w, z) else (v * w + z) & 0xffffffff
        elif op == "setp.ge.u32":
            require(scalar(a[0]) in k.predicates, "undeclared predicate")
            s, _ = source(a[1], 31)
            t, _ = source(a[2], 29)
            guard = word_count
            emit(f"bgeu x{s}, x{t}, .Lexit")
        elif op == "bra":
            pass  # Fused with previous setp; PTX label never reaches assembler.
        elif op.startswith("ld.global."):
            name, d = dest(a[0])
            address = memory(a[1])
            require(address in k.registers, "global address must be declared register")
            s, _ = source((address,), 31)
            emit(f"lw x{d}, 0(x{s})")
        elif op.startswith("st.global."):
            address = memory(a[0])
            require(address in k.registers, "global address must be declared register")
            s, _ = source((address,), 31)
            t, _ = source(a[1], 29)
            emit(f"sw x{t}, 0(x{s})")
        elif op == "ret":
            if k.label:
                lines.append(".Lexit:")
            emit(f".word {HALT:#x}")
        if name:
            defined.add(name)
            known[name] = value
        counts.append(word_count - begin)
        ranges.append([begin, word_count])
        for r in list(allocated):
            if last[r] == i:
                free.append(allocated.pop(r))
                free.sort()
    require(0 < word_count < 256, "text must be <256 words")
    return "\n".join(lines) + "\n", {
        "entry_name": k.entry, "ptx_instruction_count": len(code),
        "opcode_inventory": dict(sorted(Counter(x.op for x in code).items())),
        "lowered_words_per_ptx_instruction": counts, "prologue_words": prologue,
        "word_count": word_count, "retired_if_guard_not_taken": word_count,
        "retired_before_guard_fault": guard, "guard_word_index": guard,
        "register_pool": list(POOL), "reserved_registers": [0, 1, 2, 3, 28, 29, 30, 31],
    }


def region(data, offset, size):
    require(0 <= offset <= len(data) and 0 <= size <= len(data) - offset, "ELF region out of bounds")
    return data[offset:offset + size]


def validate_words(words):
    """Machine-word allowlist, NOT trusting assembler ISA flags/assembly text."""
    require(0 < len(words) < 256 and words[-1] == HALT, "invalid text size/final HALT")
    used = Counter()
    defined = {0, 3}  # Only architectural zero and the explicit lane test input.
    allowed = set(POOL) | {0, 3, 28, 29, 30, 31}
    for i, w in enumerate(words):
        require(type(w) is int and 0 <= w <= 0xffffffff and w & 3 == 3, "non-RV32 word")
        op, f3, f7 = w & 127, (w >> 12) & 7, w >> 25
        rd, s, t = (w >> 7) & 31, (w >> 15) & 31, (w >> 20) & 31
        if w == HALT:
            require(i == len(words) - 1, "early HALT")
            used["HALT"] += 1
            continue
        if op == 0x37:
            name, reads, writes = "LUI", (), (rd,)
        elif op == 0x13 and (f3 == 0 or f3 == 1 and f7 == 0):
            name, reads, writes = "ADDI" if f3 == 0 else "SLLI", (s,), (rd,)
        elif op == 0x33 and f3 == 0 and f7 == 0:
            name, reads, writes = "ADD", (s, t), (rd,)
        elif op == 3 and f3 == 2:
            name, reads, writes = "LW", (s,), (rd,)
        elif op == 0x23 and f3 == 2:
            name, reads, writes = "SW", (s, t), ()
        elif op == 0x63 and f3 == 7:
            imm = ((w >> 31) << 12) | (((w >> 7) & 1) << 11) | (((w >> 25) & 63) << 5) | (((w >> 8) & 15) << 1)
            imm = (imm ^ 4096) - 4096
            require(i * 4 + imm == (len(words) - 1) * 4 and imm > 0, "branch must target final HALT")
            name, reads, writes = "BGEU", (s, t), ()
        else:
            raise ValidationError(f"illegal/unsupported RV32I word {w:08x} at {i}")
        require(not any(r in (1, 2) for r in reads + writes), "stack/return-address use")
        require(3 not in writes, "lane-input gp overwritten")
        require(set(reads + writes) <= allowed, "register outside allocator/ABI")
        require(set(reads) <= defined, "undefined machine register read")
        defined.update(writes)
        used[name] += 1
    require(used["BGEU"] <= 1, "multiple machine branches")
    return dict(sorted(used.items()))


def parse_elf(data):
    """Strict dedicated ELF32 LE ET_EXEC: one RX load, no BSS/data/relocations."""
    region(data, 0, 52)
    h = struct.unpack_from("<16sHHIIIIIHHHHHH", data)
    ident, kind, machine, version, entry, phoff, shoff, flags, eh, pe, pn, se, sn, ss = h
    require(ident == b"\x7fELF\x01\x01\x01" + bytes(9), "unsupported ELF identity/ABI")
    require((kind, machine, version, entry, flags, eh, pe, pn) == (2, 243, 1, 0, 0, 52, 32, 1), "unsupported ELF header")
    require(phoff >= 52 and phoff % 4 == 0, "bad program table")
    region(data, phoff, 32)
    ptype, offset, va, pa, fs, ms, perm, align = struct.unpack_from("<8I", data, phoff)
    require((ptype, va, pa, perm) == (1, 0, 0, 5) and 0 < fs == ms < 1024 and fs % 4 == 0, "invalid executable segment")
    require(offset >= phoff + 32 and align > 0 and align & (align - 1) == 0 and offset % align == 0, "invalid segment layout")
    code = region(data, offset, fs)
    require(0 < sn < 0xff00 and se == 40 and 0 < ss < sn and shoff % 4 == 0 and shoff >= offset + fs, "invalid section table")
    region(data, shoff, sn * 40)
    sections = [struct.unpack_from("<10I", data, shoff + i * 40) for i in range(sn)]
    require(sections[0] == (0,) * 10, "invalid null section")
    require(sections[ss][1] == 3, "invalid section-name table")
    names = region(data, sections[ss][4], sections[ss][5])
    text_count = 0
    payloads = []
    for i, sec in enumerate(sections[1:], 1):
        n, typ, sf, addr, off, size, link, info, al, ents = sec
        require(n < len(names) and b"\0" in names[n:], "invalid section name")
        name = names[n:names.index(b"\0", n)]
        require(typ in (1, 2, 3) and al in (0, 1, 4), "unsupported section type/alignment")
        region(data, off, size)
        require(off >= phoff + 32 and off + size <= shoff, "section overlaps header/table")
        if size:
            require(all(off + size <= a or b <= off for a, b in payloads), "overlapping sections")
            payloads.append((off, off + size))
        if sf & 2:
            require(name == b".text" and (typ, sf, addr, off, size) == (1, 6, 0, offset, fs), "unexpected allocated section")
            text_count += 1
        else:
            require(name in (b".symtab", b".strtab", b".shstrtab") and sf == 0 and addr == 0, "unexpected ELF section")
            require(off >= offset + fs, "metadata overlaps code")
        if typ == 2:
            require(ents == 16 and size % 16 == 0 and 0 < link < sn and sections[link][1] == 3 and info <= size // 16, "bad symbol table")
            strings = region(data, sections[link][4], sections[link][5])
            for p in range(off, off + size, 16):
                nm, val, sz, si, other, idx = struct.unpack_from("<IIIBBH", data, p)
                symbol_name = strings[nm:].split(bytes(1))[0]
                metadata_symbol = idx == 0xfff1 and val == 0 and sz == 0 and (
                    si == 4 or si == 0 and symbol_name in (b"$d", b"$x"))
                require(nm < len(strings) and b"\0" in strings[nm:] and (idx < sn or metadata_symbol) and other == 0,
                        f"bad symbol: name={strings[nm:].split(bytes(1))[0]!r} index={idx} info={si} value={val} size={sz} visibility={other}")
                require(idx != 0 or nm == 0, "undefined symbol")
    require(text_count == 1, "missing/duplicate .text")
    words = struct.unpack(f"<{fs // 4}I", code)
    validate_words(words)
    return words


def run(command):
    result = subprocess.run(command, env={"PATH": "/usr/bin:/bin", "LC_ALL": "C", "LANG": "C"},
                            capture_output=True, text=True, timeout=120)
    require(result.returncode == 0, f"tool failed: {result.stderr}")
    return result.stdout.strip()


def build(ptx, output, compiler="/usr/bin/clang-21", linker="/usr/bin/ld.lld"):
    output = Path(output).resolve()
    require(output.is_relative_to(ROOT), "output must stay inside workspace")
    output.mkdir(parents=True, exist_ok=True)
    for suffix in ("S", "ld", "elf", "hex", "meta.json"):
        require(not (output / ("vector_add." + suffix)).is_symlink(), "symlink output forbidden")
    # No prior success metadata may survive a failed rebuild.
    (output / "vector_add.meta.json").unlink(missing_ok=True)
    raw = Path(ptx).read_bytes()
    assembly, meta = lower(raw.decode("utf-8"))
    for tool in (compiler, linker):
        require(Path(tool).is_absolute() and Path(tool).is_file(), "tools must be absolute executable paths")
    with tempfile.TemporaryDirectory(prefix="modular_ptx32_", dir=output) as tmp:
        tmp = Path(tmp)
        (tmp / "kernel.S").write_text(assembly)
        (tmp / "kernel.ld").write_text(LINKER)
        command = [compiler, "--target=riscv32-unknown-elf", "-march=rv32i", "-mabi=ilp32",
                   "-mno-relax", "-c", str(tmp / "kernel.S"), "-o", str(tmp / "kernel.o")]
        run(command)
        link_command = [linker, "-m", "elf32lriscv", "--no-relax", "--build-id=none",
                        "--orphan-handling=error", "-T", str(tmp / "kernel.ld"),
                        str(tmp / "kernel.o"), "-o", str(tmp / "kernel.elf")]
        run(link_command)
        elf = (tmp / "kernel.elf").read_bytes()
    words = parse_elf(elf)
    require(len(words) == meta["word_count"], "assembler changed instruction count")
    hexdata = "".join(f"{w:08x}\n" for w in words)
    meta.update({"schema_version": 1, "stage": "ptx32_rv32i_core_only_test_abi",
                 "entry": 0, "words": list(words), "machine_inventory": validate_words(words),
                 "sha256": {"ptx": sha(raw), "translator": sha(Path(__file__).read_bytes()),
                            "assembly": sha(assembly.encode()), "linker_script": sha(LINKER.encode()),
                            "elf": sha(elf), "hex": sha(hexdata.encode())},
                 "tools": {"compiler": compiler, "compiler_version": run([compiler, "--version"]),
                           "linker": linker, "linker_version": run([linker, "--version"])},
                 "commands": [command, link_command],
                 "launch_contract": {"grid": [1, 1, 1], "block": [4, 1, 1], "n": 4,
                                     "active_mask": 15, "lane_input_register": 3,
                                     "lane_seed": "core config interface; TEST ONLY",
                                     "parameter_base": PARAM_BASE,
                                     "parameter_words": [0x60000400, 0x60000500, 0x60000600, 4]},
                 "integrated_system_abi_proven": False, "hardware_executed": False})
    output.mkdir(parents=True, exist_ok=True)
    for suffix, data in (("S", assembly.encode()), ("ld", LINKER.encode()), ("elf", elf),
                         ("hex", hexdata.encode()), ("meta.json", (json.dumps(meta, indent=2, sort_keys=True) + "\n").encode())):
        (output / ("vector_add." + suffix)).write_bytes(data)
    return meta


def main(argv=None):
    p = argparse.ArgumentParser(description=__doc__)
    p.add_argument("ptx", type=Path, nargs="?", default=ROOT / "build/modular_cuda_32/vector_add.ptx")
    p.add_argument("--output-dir", type=Path, default=ROOT / "build/modular_cuda_rv32")
    p.add_argument("--compiler", default="/usr/bin/clang-21")
    p.add_argument("--linker", default="/usr/bin/ld.lld")
    args = p.parse_args(argv)
    try:
        meta = build(args.ptx, args.output_dir, args.compiler, args.linker)
        print(f"PTX32_RV32I_PASS: {meta['ptx_instruction_count']} PTX instructions -> {meta['word_count']} words; CORE-ONLY TEST ABI, no board")
    except (OSError, ValueError, UnicodeError, subprocess.SubprocessError) as e:
        print(f"PTX32_RV32I_FAILED: {e}", file=sys.stderr)
        return 1
    return 0


if __name__ == "__main__":
    sys.exit(main())