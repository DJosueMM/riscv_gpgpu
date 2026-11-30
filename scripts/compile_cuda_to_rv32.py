#!/usr/bin/env python3
"""General Host CUDA (.cu) / PTX32 -> RV32I Compiler for the 4-CU RISC-V GPGPU.

Compiles freestanding CUDA C++ (.cu) or 32-bit PTX (.ptx) kernels into
executable RV32I machine code (.elf, .hex, .json) targeting the 4-Compute-Unit
(16-thread) modular RISC-V GPGPU architecture (`core_verified.h`).

Key features:
  - Invokes Clang CUDA (`--cuda-device-only -m32 --cuda-gpu-arch=sm_70 -O2`)
    when given a `.cu` source file.
  - Supports multi-kernel `.cu` / `.ptx` files via `--kernel <name>`.
  - Supports arbitrary parameter counts (`0x60000300 + idx*4`), pointer and
    scalar parameters, `%tid.x` (`x3` / `gp`), `%ctaid.x`, `%ntid.x`.
  - Supports general 32-bit integer, shift, and bitwise PTX instructions:
    `ld.param.b32/u32/s32`, `cvta.to.global.u32`, `mov.u32/b32/s32`,
    `add.s32/u32`, `sub.s32/u32`, `shl.b32`, `shr.u32`, `shr.s32`,
    `and.b32`, `or.b32`, `xor.b32`, `not.b32`, `neg.s32`,
    `mad.lo.s32/u32` (thread index Idioms & power-of-2 multipliers),
    `mul.lo.s32/u32` (power-of-2 multipliers), `selp.b32/u32/s32`.
  - Supports signed 12-bit base+offset memory addressing `ld.global` and
    `st.global` (`[%r]`, `[%r+imm]`, `[%r+-imm]`).
  - Supports general control flow: multiple basic blocks, forward guards,
    backward loops (`for` / `while` grid-stride loops), `@%p bra`, `@!%p bra`,
    unconditional `bra`, and `setp.{lt,ge,gt,le,eq,ne}.{u32,s32,b32}`.
  - Performs liveness-based linear-scan register allocation over the RV32I
    general-purpose register pool (`x5..x30`), freeing dead virtual registers
    so unrolled multi-round kernels (e.g. 49+ SSA virtual registers) fit
    cleanly without spilling.
"""

from __future__ import annotations

import argparse
from dataclasses import dataclass
import hashlib
import json
import os
from pathlib import Path
import re
import shutil
import struct
import subprocess
import sys
import tempfile
from typing import Dict, List, Optional, Sequence, Set, Tuple

ROOT = Path(__file__).resolve().parents[1]
DEFAULT_HEADER_DIR = ROOT / "tests" / "compiler" / "modular_cuda"
DEFAULT_PARAM_BASE = 0x60000300
MAX_PROGRAM_WORDS = 1024
HALT_INSTRUCTION = 0x0000302B

CLANG_CANDIDATES = (
    "/usr/bin/clang-21",
    "/usr/bin/clang++-21",
    "clang-21",
    "clang",
)
LLD_CANDIDATES = (
    "/usr/bin/ld.lld-21",
    "/usr/bin/ld.lld",
    "ld.lld-21",
    "ld.lld",
)
LINKER_SCRIPT = """OUTPUT_ARCH(riscv)
ENTRY(_start)
PHDRS { code PT_LOAD FLAGS(5); }
SECTIONS {
 . = 0;
 .text : { *(.text) *(.text.*) } :code
 .symtab 0 : { *(.symtab) } :NONE
 .shstrtab 0 : { *(.shstrtab) } :NONE
 .strtab 0 : { *(.strtab) } :NONE
 /DISCARD/ : { *(.riscv.attributes) *(.comment) }
}
"""

# Register pool:
#   x0      : hardwired zero
#   x3 (gp) : hardware thread ID (0..15 or base + cu*4 + lane via CFG_AUTOSEED)
#   x4 (tp) : parameter block base pointer (0x60000300)
#   x31 (t6): scratch register for immediate expansion / comparison synthesis
#   x5..x30 : 26 allocatable general-purpose registers for PTX %r and %p
ALLOCATABLE_RV_REGS: Tuple[str, ...] = (
    "x5", "x6", "x7", "x8", "x9", "x10", "x11", "x12", "x13",
    "x14", "x15", "x16", "x17", "x18", "x19", "x20", "x21", "x22",
    "x23", "x24", "x25", "x26", "x27", "x28", "x29", "x30",
)

ENTRY_HEADER_RE = re.compile(
    r"(?:\.visible\s+)?\.entry\s+([A-Za-z_.$][\w.$]*)\s*\("
)
PARAM_DECL_RE = re.compile(
    r"^\.param\s+\.(u8|s8|b8|u16|s16|b16|u32|b32|s32)(?:\s+\.ptr)?(?:\s+\.align\s+\d+)?\s+([A-Za-z_.$][\w.$]*)\s*,?$"
)
REG_DECL_RE = re.compile(
    r"^\.reg\s+\.(pred|b8|u8|s8|b16|u16|s16|b32|u32|s32)\s+%([A-Za-z_]\w*)<(\d+)>;$"
)
LABEL_RE = re.compile(r"^([A-Za-z0-9_.$]+):$")
MEM_OPERAND_RE = re.compile(
    r"^\[(?P<base>%[A-Za-z_]\w*|[A-Za-z_.$][\w.$]*)(?:(?P<off>[+-]+0x[0-9a-fA-F]+|[+-]+\d+))?\]$"
)
VREG_TOKEN_RE = re.compile(r"%[A-Za-z_]\w*")


class LoweringError(RuntimeError):
    pass


@dataclass(frozen=True)
class KernelParam:
    index: int
    name: str
    ptype: str
    is_ptr: bool
    offset_bytes: int


@dataclass(frozen=True)
class PtxStmt:
    line_no: int
    raw: str
    label: Optional[str] = None
    pred: Optional[str] = None
    pred_neg: bool = False
    op: Optional[str] = None
    operands: Tuple[str, ...] = ()


@dataclass(frozen=True)
class ParsedKernel:
    name: str
    params: Tuple[KernelParam, ...]
    reg_decls: Dict[str, Tuple[str, int]]
    stmts: Tuple[PtxStmt, ...]


def resolve_tool(explicit: Optional[str], candidates: Sequence[str], label: str) -> str:
    items = [explicit] if explicit else list(candidates)
    for item in items:
        if not item:
            continue
        found = shutil.which(item) if "/" not in item else (item if os.access(item, os.X_OK) else None)
        if found:
            return str(Path(found))
    raise LoweringError(f"Required tool {label} not found (tried: {', '.join(str(x) for x in items if x)})")


def sha256_file(path: Path) -> str:
    h = hashlib.sha256()
    with path.open("rb") as f:
        for chunk in iter(lambda: f.read(65536), b""):
            h.update(chunk)
    return h.hexdigest()


def parse_int_literal(token: str) -> int:
    s = token.strip()
    while s.startswith("+-") or s.startswith("-+"):
        s = "-" + s[2:]
    while s.startswith("++"):
        s = "+" + s[2:]
    return int(s, 0)


def to_s32(val: int) -> int:
    v32 = val & 0xFFFFFFFF
    return v32 - 0x100000000 if (v32 & 0x80000000) else v32


def parse_mem_operand(token: str) -> Tuple[str, int]:
    m = MEM_OPERAND_RE.match(token.strip())
    if not m:
        raise LoweringError(f"Unsupported memory operand syntax: {token!r}")
    base = m.group("base")
    off_str = m.group("off")
    offset = parse_int_literal(off_str) if off_str else 0
    return base, offset


def strip_comments(line: str) -> str:
    idx = line.find("//")
    if idx >= 0:
        line = line[:idx]
    return line.strip()


def extract_entries_from_ptx(ptx_text: str) -> Dict[str, Tuple[str, List[str]]]:
    """Return mapping of kernel_name -> (param_block_str, body_lines)."""
    clean_lines: List[Tuple[int, str]] = []
    in_block_comment = False
    for line_no, raw in enumerate(ptx_text.splitlines(), start=1):
        s = raw
        while True:
            if in_block_comment:
                end = s.find("*/")
                if end < 0:
                    s = ""
                    break
                s = s[end + 2 :]
                in_block_comment = False
            else:
                start = s.find("/*")
                if start < 0:
                    break
                end = s.find("*/", start + 2)
                if end < 0:
                    s = s[:start]
                    in_block_comment = True
                    break
                s = s[:start] + " " + s[end + 2 :]
        s = strip_comments(s)
        if s:
            clean_lines.append((line_no, s))

    joined = "\n".join(line for _, line in clean_lines)
    if ".address_size 32" not in joined:
        raise LoweringError("PTX module must declare '.address_size 32'")

    entries: Dict[str, Tuple[str, List[Tuple[int, str]]]] = {}
    i = 0
    n = len(clean_lines)
    while i < n:
        _, line = clean_lines[i]
        m = ENTRY_HEADER_RE.search(line)
        if not m:
            i += 1
            continue
        kname = m.group(1)
        param_lines: List[str] = []
        # Gather until ')'
        if ")" not in line:
            i += 1
            while i < n and ")" not in clean_lines[i][1]:
                param_lines.append(clean_lines[i][1])
                i += 1
            if i >= n:
                raise LoweringError(f"Unterminated parameter list for entry {kname}")
            closing = clean_lines[i][1]
            before_paren = closing.split(")", 1)[0].strip()
            if before_paren:
                param_lines.append(before_paren)
            after_paren = closing.split(")", 1)[1].strip()
        else:
            inside = line.split("(", 1)[1]
            before_paren, after_paren = inside.split(")", 1)
            if before_paren.strip():
                param_lines.append(before_paren.strip())
            after_paren = after_paren.strip()

        # Advance to '{'
        body_lines: List[Tuple[int, str]] = []
        brace_depth = 0
        if "{" in after_paren:
            brace_depth = 1
            rem = after_paren.split("{", 1)[1].strip()
            if rem:
                body_lines.append((clean_lines[i][0], rem))
            i += 1
        else:
            i += 1
            while i < n and "{" not in clean_lines[i][1]:
                i += 1
            if i >= n:
                raise LoweringError(f"Missing '{{' for entry {kname}")
            brace_depth = 1
            rem = clean_lines[i][1].split("{", 1)[1].strip()
            if rem:
                body_lines.append((clean_lines[i][0], rem))
            i += 1

        while i < n and brace_depth > 0:
            lno, b_line = clean_lines[i]
            if "}" in b_line:
                before_close = b_line.split("}", 1)[0].strip()
                if before_close:
                    body_lines.append((lno, before_close))
                brace_depth -= 1
                i += 1
                break
            body_lines.append((lno, b_line))
            i += 1

        if brace_depth != 0:
            raise LoweringError(f"Unterminated body for entry {kname}")
        entries[kname] = ("\n".join(param_lines), body_lines)

    if not entries:
        raise LoweringError("No .entry kernels found in PTX module")
    return entries


def parse_kernel_entry(
    kname: str,
    param_text: str,
    body_lines: Sequence[Tuple[int, str]],
) -> ParsedKernel:
    params: List[KernelParam] = []
    for raw_p in [p.strip() for p in param_text.splitlines() if p.strip()]:
        m = PARAM_DECL_RE.match(raw_p)
        if not m:
            raise LoweringError(f"Unsupported parameter declaration in {kname}: {raw_p!r}")
        ptype, pname = m.group(1), m.group(2)
        is_ptr = ".ptr" in raw_p
        idx = len(params)
        params.append(
            KernelParam(
                index=idx,
                name=pname,
                ptype=ptype,
                is_ptr=is_ptr,
                offset_bytes=idx * 4,
            )
        )

    reg_decls: Dict[str, Tuple[str, int]] = {}
    stmts: List[PtxStmt] = []

    for line_no, line in body_lines:
        # Handle label prefix on the same line or standalone label
        while True:
            m_lbl = LABEL_RE.match(line)
            if m_lbl:
                stmts.append(PtxStmt(line_no=line_no, raw=line, label=m_lbl.group(1)))
                line = ""
                break
            if ":" in line and not line.startswith(".") and not line.startswith("@"):
                maybe_lbl, rest = line.split(":", 1)
                if re.match(r"^[A-Za-z0-9_.$]+$", maybe_lbl.strip()):
                    stmts.append(PtxStmt(line_no=line_no, raw=maybe_lbl.strip() + ":", label=maybe_lbl.strip()))
                    line = rest.strip()
                    if not line:
                        break
                    continue
            break

        if not line:
            continue

        if line.startswith(".reg"):
            m_reg = REG_DECL_RE.match(line)
            if not m_reg:
                raise LoweringError(f"Unsupported .reg declaration at line {line_no}: {line!r}")
            rtype, prefix, count_s = m_reg.group(1), m_reg.group(2), m_reg.group(3)
            reg_decls[prefix] = (rtype, int(count_s))
            continue

        if line.startswith(".loc") or line.startswith(".pragma"):
            continue

        if not line.endswith(";"):
            raise LoweringError(f"Malformed PTX statement at line {line_no}: {line!r}")
        stmt_body = line[:-1].strip()

        pred: Optional[str] = None
        pred_neg = False
        if stmt_body.startswith("@"):
            pred_tok, stmt_body = stmt_body.split(None, 1)
            pred_str = pred_tok[1:]
            if pred_str.startswith("!"):
                pred_neg = True
                pred_str = pred_str[1:]
            if not pred_str.startswith("%"):
                raise LoweringError(f"Invalid predicate {pred_tok!r} at line {line_no}")
            pred = pred_str

        parts = stmt_body.split(None, 1)
        op = parts[0]
        operands_str = parts[1] if len(parts) > 1 else ""
        operands = tuple(opnd.strip() for opnd in operands_str.split(",") if opnd.strip())
        stmts.append(
            PtxStmt(
                line_no=line_no,
                raw=line,
                pred=pred,
                pred_neg=pred_neg,
                op=op,
                operands=operands,
            )
        )

    return ParsedKernel(
        name=kname,
        params=tuple(params),
        reg_decls=reg_decls,
        stmts=tuple(stmts),
    )


def stmt_defs_uses(stmt: PtxStmt) -> Tuple[Set[str], Set[str]]:
    """Return (defs, uses) of virtual registers (%r..., %p...) for a statement."""
    defs: Set[str] = set()
    uses: Set[str] = set()
    if stmt.label or not stmt.op:
        return defs, uses
    if stmt.pred:
        uses.add(stmt.pred)

    op = stmt.op
    ops = stmt.operands
    if op == "ret":
        return defs, uses
    if op in ("bra", "bra.uni"):
        return defs, uses
    if op.startswith("st.global"):
        for tok in ops:
            for m in VREG_TOKEN_RE.findall(tok):
                uses.add(m)
        return defs, uses

    # All other supported instructions define operands[0] and use operands[1:]
    if ops:
        dst = ops[0]
        if dst.startswith("%"):
            defs.add(dst)
            if stmt.pred:
                uses.add(dst)
        for tok in ops[1:]:
            for m in VREG_TOKEN_RE.findall(tok):
                if m not in ("%tid", "%ctaid", "%ntid"):
                    uses.add(m)
    return defs, uses


def allocate_registers(kernel: ParsedKernel) -> Tuple[Dict[str, str], List[Set[str]]]:
    """Liveness-aware register allocation with loop-backward-branch extension.

    Returns:
      - vreg_to_rv: mapping of every virtual register (`%rN`, `%pN`) used in
        `kernel` to a physical RV32I register in `ALLOCATABLE_RV_REGS`.
      - live_after: per-statement live virtual register set.
    """
    n = len(kernel.stmts)
    label_idx: Dict[str, int] = {}
    for idx, st in enumerate(kernel.stmts):
        if st.label:
            label_idx[st.label] = idx

    first_def: Dict[str, int] = {}
    last_use: Dict[str, int] = {}

    for idx, st in enumerate(kernel.stmts):
        defs, uses = stmt_defs_uses(st)
        for v in defs:
            if v not in first_def:
                first_def[v] = idx
            if v not in last_use:
                last_use[v] = idx
        for v in uses:
            if v not in first_def:
                first_def[v] = idx
            if idx > last_use.get(v, -1):
                last_use[v] = idx

    # Extend live intervals across backward loop branches:
    # If a branch at `idx` targets `target_idx <= idx`, only registers defined
    # BEFORE `target_idx` (loop-carried / loop-invariant) and used inside
    # `[target_idx, idx]` remain live across the back-edge until `idx`.
    changed = True
    while changed:
        changed = False
        for idx, st in enumerate(kernel.stmts):
            if st.op in ("bra", "bra.uni") and st.operands:
                target_lbl = st.operands[0]
                if target_lbl not in label_idx:
                    raise LoweringError(f"Undefined branch label {target_lbl!r} at line {st.line_no}")
                t_idx = label_idx[target_lbl]
                if t_idx <= idx:
                    for v in list(first_def.keys()):
                        if first_def[v] < t_idx and last_use[v] >= t_idx and last_use[v] < idx:
                            last_use[v] = idx
                            changed = True

    # Linear-scan register allocation ordered by (first_def, last_use)
    intervals = sorted(first_def.keys(), key=lambda v: (first_def[v], last_use[v], v))
    active: List[Tuple[int, str, str]] = []  # (end_idx, vreg, rv_reg)
    free_regs: List[str] = list(reversed(ALLOCATABLE_RV_REGS))
    vreg_to_rv: Dict[str, str] = {}

    for v in intervals:
        start = first_def[v]
        end = last_use[v]
        # Expire intervals that ended strictly before `start`
        still_active: List[Tuple[int, str, str]] = []
        for a_end, a_v, a_rv in active:
            if a_end < start:
                free_regs.append(a_rv)
            else:
                still_active.append((a_end, a_v, a_rv))
        active = still_active

        if not free_regs:
            raise LoweringError(
                f"Register pressure exceeded {len(ALLOCATABLE_RV_REGS)} RV32I registers at {v}"
            )
        rv = free_regs.pop()
        vreg_to_rv[v] = rv
        active.append((end, v, rv))

    live_after: List[Set[str]] = [set() for _ in range(n)]
    for i in range(n):
        for v in first_def:
            if first_def[v] <= i <= last_use[v]:
                live_after[i].add(v)

    return vreg_to_rv, live_after


def emit_li(reg: str, val: int) -> List[str]:
    val32 = val & 0xFFFFFFFF
    sval32 = val32 - 0x100000000 if (val32 & 0x80000000) else val32
    if -2048 <= sval32 <= 2047:
        return [f"  addi {reg}, x0, {sval32}"]
    upper = (val32 + 0x800) >> 12
    lower = val32 - (upper << 12)
    upper &= 0xFFFFF
    insns = [f"  lui {reg}, 0x{upper:x}"]
    if lower != 0:
        insns.append(f"  addi {reg}, {reg}, {lower}")
    return insns


def sanitize_label(label: str, kernel_name: str) -> str:
    cleaned = re.sub(r"[^A-Za-z0-9_.]", "_", label)
    if cleaned.startswith("."):
        cleaned = f".L_{kernel_name}_{cleaned[1:]}"
    else:
        cleaned = f".L_{kernel_name}_{cleaned}"
    return cleaned


def emit_const_mul(dst_rv: str, src_rv: str, imm: int) -> Optional[List[str]]:
    """Try to synthesize dst = src * imm using <= 4 shift/add/sub RV32I instructions."""
    s_imm = to_s32(imm)
    abs_imm = abs(s_imm)
    if abs_imm == 0:
        return [f"  addi {dst_rv}, x0, 0"]
    if abs_imm == 1:
        if s_imm > 0:
            return [] if dst_rv == src_rv else [f"  addi {dst_rv}, {src_rv}, 0"]
        return [f"  sub {dst_rv}, x0, {src_rv}"]
    if (abs_imm & (abs_imm - 1)) == 0:
        sh = abs_imm.bit_length() - 1
        insns = [f"  slli {dst_rv}, {src_rv}, {sh}"]
        if s_imm < 0:
            insns.append(f"  sub {dst_rv}, x0, {dst_rv}")
        return insns
    # Check 2^a + 2^b or 2^a - 2^b
    sh = abs_imm.bit_length() - 1
    rem_add = abs_imm - (1 << sh)
    if rem_add > 0 and (rem_add & (rem_add - 1)) == 0:
        sh2 = rem_add.bit_length() - 1
        insns = [f"  slli x31, {src_rv}, {sh}"]
        if sh2 == 0:
            insns.append(f"  add {dst_rv}, x31, {src_rv}")
        else:
            insns.extend([f"  slli {dst_rv}, {src_rv}, {sh2}", f"  add {dst_rv}, x31, {dst_rv}"])
        if s_imm < 0:
            insns.append(f"  sub {dst_rv}, x0, {dst_rv}")
        return insns
    rem_sub = (1 << (sh + 1)) - abs_imm
    if rem_sub > 0 and (rem_sub & (rem_sub - 1)) == 0 and (sh + 1) < 32:
        sh2 = rem_sub.bit_length() - 1
        insns = [f"  slli x31, {src_rv}, {sh + 1}"]
        if sh2 == 0:
            insns.append(f"  sub {dst_rv}, x31, {src_rv}")
        else:
            insns.extend([f"  slli {dst_rv}, {src_rv}, {sh2}", f"  sub {dst_rv}, x31, {dst_rv}"])
        if s_imm < 0:
            insns.append(f"  sub {dst_rv}, x0, {dst_rv}")
        return insns
    return None


def lower_kernel_to_rv32_asm(
    kernel: ParsedKernel,
    param_base: int = DEFAULT_PARAM_BASE,
    block_dim_x: int = 16,
    grid_block_id: int = 0,
    march: str = "rv32i",
) -> Tuple[str, Dict[str, str], Dict[str, object]]:
    """Lower a parsed PTX32 kernel to RV32I or RV32IM assembly."""
    if march not in ("rv32i", "rv32im"):
        raise LoweringError(f"Unsupported march {march!r} (expected 'rv32i' or 'rv32im')")
    vreg_to_rv, _ = allocate_registers(kernel)
    param_by_name: Dict[str, KernelParam] = {p.name: p for p in kernel.params}
    special_const_origin: Dict[str, str] = {}
    label_map: Dict[str, str] = {}
    for st in kernel.stmts:
        if st.label:
            label_map[st.label] = sanitize_label(st.label, kernel.name)

    asm: List[str] = [
        "  .option norvc",
        "  .option norelax",
        "  .text",
        "  .globl _start",
        f"  .globl {kernel.name}",
        "_start:",
        f"{kernel.name}:",
    ]

    # Materialize parameter block base pointer in x4 if parameters are used
    uses_params = any(st.op and st.op.startswith("ld.param.") for st in kernel.stmts)
    if uses_params:
        asm.extend(emit_li("x4", param_base))

    for st in kernel.stmts:
        if st.label:
            asm.append(f"{label_map[st.label]}:")
            continue

        assert st.op is not None
        op = st.op
        ops = st.operands

        # 0. Predicated non-branch instructions (@%p / @!%p)
        if st.pred and op not in ("bra", "bra.uni"):
            p_rv = vreg_to_rv[st.pred]
            # 0a. Predicated store: @%p / @!%p st.global.{b32,u32,s32} [base+off], val
            #     Lowered using custom SW.COND (.insn r 0x2b, 2, 0, x0, x31, val_rv)
            #     where x31 holds the effective address when predicate is active, or 0
            #     when predicate is inactive (lane store becomes a hardware no-op).
            if op in ("st.global.b32", "st.global.u32", "st.global.s32") and len(ops) == 2:
                base_v, offset = parse_mem_operand(ops[0])
                base_rv = vreg_to_rv[base_v]
                val_tok = ops[1]
                if not val_tok.startswith("%") and parse_int_literal(val_tok) != 0:
                    raise LoweringError(
                        f"Predicated store with non-zero immediate value at line {st.line_no} requires register operand"
                    )
                val_rv = vreg_to_rv[val_tok] if val_tok.startswith("%") else "x0"

                if offset == 0:
                    # Synthesize full 32-bit predicate mask in x31:
                    # For @%p : x31 = (p != 0) ? 0xFFFFFFFF : 0
                    # For @!%p: x31 = (p == 0) ? 0xFFFFFFFF : 0
                    asm.append(f"  addi x31, {p_rv}, -1")
                    if not st.pred_neg:
                        asm.append("  xori x31, x31, -1")
                    asm.append(f"  and x31, x31, {base_rv}")
                    asm.append(f"  .insn r 0x2b, 2, 0, x0, x31, {val_rv}")
                    continue
                elif march == "rv32im" and -2048 <= offset <= 2047 and not st.pred_neg:
                    asm.append(f"  addi x31, {base_rv}, {offset}")
                    asm.append(f"  mul x31, x31, {p_rv}")
                    asm.append(f"  .insn r 0x2b, 2, 0, x0, x31, {val_rv}")
                    continue

            # 0b. Predicated mov.{u32,b32,s32} %dst, %src_or_imm -> selp-style conditional move
            if op in ("mov.u32", "mov.b32", "mov.s32") and len(ops) == 2:
                dst_rv = vreg_to_rv[ops[0]]
                src_tok = ops[1]
                special_const_origin.pop(ops[0], None)
                asm.append(f"  addi x31, {p_rv}, -1")
                if not st.pred_neg:
                    asm.append("  xori x31, x31, -1")
                if src_tok.startswith("%"):
                    src_rv = vreg_to_rv[src_tok]
                    asm.append(f"  xor {dst_rv}, {src_rv}, {dst_rv}")
                    asm.append(f"  xori x31, x31, -1")
                    asm.append(f"  and x31, {dst_rv}, x31")
                    asm.append(f"  xor {dst_rv}, {src_rv}, x31")
                    continue
                else:
                    imm = to_s32(parse_int_literal(src_tok))
                    if -2048 <= imm <= 2047:
                        asm.append(f"  xori x31, x31, -1")
                        asm.append(f"  and {dst_rv}, {dst_rv}, x31")
                        asm.append(f"  addi x31, {p_rv}, -1")
                        if not st.pred_neg:
                            asm.append("  xori x31, x31, -1")
                        asm.append(f"  andi x31, x31, {imm}")
                        asm.append(f"  or {dst_rv}, {dst_rv}, x31")
                        continue

            # 0c. Predicated ret (@%p ret / @!%p ret) when uniform across warp
            if op == "ret":
                skip_lbl = f".L_{kernel.name}_pred_ret_{st.line_no}"
                b_op = "bne" if st.pred_neg else "beq"
                asm.append(f"  {b_op} {p_rv}, x0, {skip_lbl}")
                asm.append(f"  .word 0x{HALT_INSTRUCTION:08x}")
                asm.append(f"{skip_lbl}:")
                continue

            raise LoweringError(
                f"Predicated non-branch instruction {st.raw!r} at line {st.line_no} is not supported"
            )

        # 1. ld.param.{b8,u8,s8,b16,u16,s16,b32,u32,s32}
        if op in (
            "ld.param.b8", "ld.param.u8", "ld.param.s8",
            "ld.param.b16", "ld.param.u16", "ld.param.s16",
            "ld.param.b32", "ld.param.u32", "ld.param.s32",
        ):
            if len(ops) != 2:
                raise LoweringError(f"Invalid {op} at line {st.line_no}: {st.raw!r}")
            dst_v = ops[0]
            base_name, off = parse_mem_operand(ops[1])
            if base_name not in param_by_name or off != 0:
                raise LoweringError(f"Unknown parameter reference {ops[1]!r} at line {st.line_no}")
            param = param_by_name[base_name]
            dst_rv = vreg_to_rv[dst_v]
            asm.append(f"  lw {dst_rv}, {param.offset_bytes}(x4)")
            if op.endswith(".u8") or op.endswith(".b8"):
                asm.append(f"  andi {dst_rv}, {dst_rv}, 255")
            elif op.endswith(".s8"):
                asm.append(f"  slli {dst_rv}, {dst_rv}, 24")
                asm.append(f"  srai {dst_rv}, {dst_rv}, 24")
            elif op.endswith(".u16") or op.endswith(".b16"):
                asm.append(f"  slli {dst_rv}, {dst_rv}, 16")
                asm.append(f"  srli {dst_rv}, {dst_rv}, 16")
            elif op.endswith(".s16"):
                asm.append(f"  slli {dst_rv}, {dst_rv}, 16")
                asm.append(f"  srai {dst_rv}, {dst_rv}, 16")
            special_const_origin.pop(dst_v, None)
            continue

        # 2. cvta.to.global.u32 / cvta.global.u32 / mov.{u16,b16,s16,u32,b32,s32} / cvt.{u32,s32}.{u8,s8,u16,s16,u32,s32}
        if op in (
            "cvta.to.global.u32",
            "cvta.global.u32",
            "mov.u16", "mov.b16", "mov.s16",
            "mov.u32", "mov.b32", "mov.s32",
        ) or op.startswith("cvt."):
            if len(ops) != 2:
                raise LoweringError(f"Invalid {op} at line {st.line_no}: {st.raw!r}")
            dst_v, src_tok = ops[0], ops[1]
            dst_rv = vreg_to_rv[dst_v]
            special_const_origin.pop(dst_v, None)

            if op.startswith("cvt."):
                src_rv = vreg_to_rv[src_tok] if src_tok.startswith("%") else None
                if src_rv is None:
                    asm.extend(emit_li(dst_rv, parse_int_literal(src_tok)))
                    src_rv = dst_rv
                if op.endswith(".u8") or op.endswith(".b8"):
                    asm.append(f"  andi {dst_rv}, {src_rv}, 255")
                elif op.endswith(".s8"):
                    asm.append(f"  slli {dst_rv}, {src_rv}, 24")
                    asm.append(f"  srai {dst_rv}, {dst_rv}, 24")
                elif op.endswith(".u16") or op.endswith(".b16"):
                    asm.append(f"  slli {dst_rv}, {src_rv}, 16")
                    asm.append(f"  srli {dst_rv}, {dst_rv}, 16")
                elif op.endswith(".s16"):
                    asm.append(f"  slli {dst_rv}, {src_rv}, 16")
                    asm.append(f"  srai {dst_rv}, {dst_rv}, 16")
                else:
                    if dst_rv != src_rv:
                        asm.append(f"  addi {dst_rv}, {src_rv}, 0")
                continue

            if src_tok == "%tid.x":
                asm.append(f"  addi {dst_rv}, x3, 0")
                special_const_origin[dst_v] = "tid.x"
            elif src_tok in ("%tid.y", "%tid.z", "%ctaid.y", "%ctaid.z"):
                asm.append(f"  addi {dst_rv}, x0, 0")
            elif src_tok in ("%ntid.y", "%ntid.z", "%nctaid.x", "%nctaid.y", "%nctaid.z"):
                asm.append(f"  addi {dst_rv}, x0, 1")
            elif src_tok == "%ctaid.x":
                asm.extend(emit_li(dst_rv, grid_block_id))
                special_const_origin[dst_v] = "ctaid.x"
            elif src_tok == "%ntid.x":
                asm.extend(emit_li(dst_rv, block_dim_x))
                special_const_origin[dst_v] = "ntid.x"
            elif src_tok.startswith("%"):
                src_rv = vreg_to_rv[src_tok]
                if dst_rv != src_rv:
                    asm.append(f"  addi {dst_rv}, {src_rv}, 0")
            else:
                imm = parse_int_literal(src_tok)
                asm.extend(emit_li(dst_rv, imm))
            continue

        # 3. mad.lo.{s32,u32} %dst, %a, %b, %c
        if op in ("mad.lo.s32", "mad.lo.u32"):
            if len(ops) != 4:
                raise LoweringError(f"Invalid {op} at line {st.line_no}: {st.raw!r}")
            dst_v, a_tok, b_tok, c_tok = ops
            dst_rv = vreg_to_rv[dst_v]
            c_rv = vreg_to_rv[c_tok] if c_tok.startswith("%") else None

            # Idiom A: blockIdx.x * blockDim.x + threadIdx.x
            pair_origins = {
                special_const_origin.get(a_tok, ""),
                special_const_origin.get(b_tok, ""),
            }
            if pair_origins == {"ctaid.x", "ntid.x"} and c_rv is not None:
                base_thread = grid_block_id * block_dim_x
                if base_thread == 0:
                    if dst_rv != c_rv:
                        asm.append(f"  addi {dst_rv}, {c_rv}, 0")
                elif -2048 <= base_thread <= 2047:
                    asm.append(f"  addi {dst_rv}, {c_rv}, {base_thread}")
                else:
                    asm.extend(emit_li("x31", base_thread))
                    asm.append(f"  add {dst_rv}, {c_rv}, x31")
                continue

            # Idiom B: %a * const_imm + %c (power-of-2 or small signed shift-add constant)
            if not b_tok.startswith("%") and c_rv is not None:
                imm = to_s32(parse_int_literal(b_tok))
                a_rv = vreg_to_rv[a_tok]
                mul_seq = emit_const_mul("x31", a_rv, abs(imm))
                if mul_seq is not None:
                    if imm == 0:
                        if dst_rv != c_rv:
                            asm.append(f"  addi {dst_rv}, {c_rv}, 0")
                    elif imm > 0:
                        asm.extend(mul_seq)
                        asm.append(f"  add {dst_rv}, {c_rv}, x31")
                    else:
                        asm.extend(mul_seq)
                        asm.append(f"  sub {dst_rv}, {c_rv}, x31")
                    continue
                if march == "rv32im":
                    asm.extend(emit_li("x31", imm))
                    asm.append(f"  mul x31, {a_rv}, x31")
                    asm.append(f"  add {dst_rv}, {c_rv}, x31")
                    continue

            # Idiom C: general %a * %b + %c (or %a * %b + imm) on RV32IM
            if march == "rv32im" and a_tok.startswith("%") and b_tok.startswith("%"):
                a_rv = vreg_to_rv[a_tok]
                b_rv = vreg_to_rv[b_tok]
                if c_rv is not None:
                    asm.append(f"  mul x31, {a_rv}, {b_rv}")
                    asm.append(f"  add {dst_rv}, x31, {c_rv}")
                else:
                    c_imm = to_s32(parse_int_literal(c_tok))
                    asm.append(f"  mul {dst_rv}, {a_rv}, {b_rv}")
                    if -2048 <= c_imm <= 2047:
                        if c_imm != 0:
                            asm.append(f"  addi {dst_rv}, {dst_rv}, {c_imm}")
                    else:
                        asm.extend(emit_li("x31", c_imm))
                        asm.append(f"  add {dst_rv}, {dst_rv}, x31")
                continue

            raise LoweringError(
                f"Unsupported non-constant-scale {op} at line {st.line_no} for {march}: {st.raw!r}"
            )

        # 4. mul.lo.{s32,u32}, mul.hi.{s32,u32}, div.{s32,u32}, rem.{s32,u32}
        if op in (
            "mul.lo.s32", "mul.lo.u32", "mul.wide.s32", "mul.wide.u32",
            "mul.hi.s32", "mul.hi.u32",
            "div.s32", "div.u32", "rem.s32", "rem.u32",
        ):
            if len(ops) != 3:
                raise LoweringError(f"Invalid {op} at line {st.line_no}: {st.raw!r}")
            dst_rv = vreg_to_rv[ops[0]]
            src1_rv = vreg_to_rv[ops[1]]
            op2_tok = ops[2]

            if op in ("mul.lo.s32", "mul.lo.u32", "mul.wide.s32", "mul.wide.u32") and not op2_tok.startswith("%"):
                imm = to_s32(parse_int_literal(op2_tok))
                mul_seq = emit_const_mul(dst_rv, src1_rv, imm)
                if mul_seq is not None:
                    asm.extend(mul_seq)
                    continue
                if march == "rv32im":
                    asm.extend(emit_li("x31", imm))
                    asm.append(f"  mul {dst_rv}, {src1_rv}, x31")
                    continue
                raise LoweringError(f"Multiplier {imm} in {st.raw!r} requires --march rv32im")

            if march != "rv32im":
                raise LoweringError(f"{op} at line {st.line_no} ({st.raw!r}) requires --march rv32im")

            if op2_tok.startswith("%"):
                src2_rv = vreg_to_rv[op2_tok]
            else:
                asm.extend(emit_li("x31", parse_int_literal(op2_tok)))
                src2_rv = "x31"

            rv_m_op = {
                "mul.lo.s32": "mul",
                "mul.lo.u32": "mul",
                "mul.wide.s32": "mul",
                "mul.wide.u32": "mul",
                "mul.hi.s32": "mulh",
                "mul.hi.u32": "mulhu",
                "div.s32": "div",
                "div.u32": "divu",
                "rem.s32": "rem",
                "rem.u32": "remu",
            }[op]
            asm.append(f"  {rv_m_op} {dst_rv}, {src1_rv}, {src2_rv}")
            continue

        # 5. Binary arithmetic / bitwise / shifts / predicate logic
        if op in (
            "add.s32", "add.u32", "add.b32",
            "sub.s32", "sub.u32", "sub.b32",
            "shl.b32", "shr.u32", "shr.b32", "shr.s32",
            "and.b32", "or.b32", "xor.b32",
            "and.pred", "or.pred", "xor.pred",
        ):
            if len(ops) != 3:
                raise LoweringError(f"Invalid {op} at line {st.line_no}: {st.raw!r}")
            dst_v, src1_tok, src2_tok = ops
            dst_rv = vreg_to_rv[dst_v]
            src1_rv = vreg_to_rv[src1_tok]
            special_const_origin.pop(dst_v, None)

            is_reg2 = src2_tok.startswith("%")
            if is_reg2:
                src2_rv = vreg_to_rv[src2_tok]
                if op.startswith("add."):
                    asm.append(f"  add {dst_rv}, {src1_rv}, {src2_rv}")
                elif op.startswith("sub."):
                    asm.append(f"  sub {dst_rv}, {src1_rv}, {src2_rv}")
                elif op == "shl.b32":
                    asm.append(f"  sll {dst_rv}, {src1_rv}, {src2_rv}")
                elif op in ("shr.u32", "shr.b32"):
                    asm.append(f"  srl {dst_rv}, {src1_rv}, {src2_rv}")
                elif op == "shr.s32":
                    asm.append(f"  sra {dst_rv}, {src1_rv}, {src2_rv}")
                elif op in ("and.b32", "and.pred"):
                    asm.append(f"  and {dst_rv}, {src1_rv}, {src2_rv}")
                elif op in ("or.b32", "or.pred"):
                    asm.append(f"  or {dst_rv}, {src1_rv}, {src2_rv}")
                elif op in ("xor.b32", "xor.pred"):
                    asm.append(f"  xor {dst_rv}, {src1_rv}, {src2_rv}")
            else:
                imm = parse_int_literal(src2_tok)
                if op.startswith("sub."):
                    imm = -imm
                if op.startswith("add.") or op.startswith("sub."):
                    if -2048 <= imm <= 2047:
                        asm.append(f"  addi {dst_rv}, {src1_rv}, {imm}")
                    else:
                        asm.extend(emit_li("x31", imm))
                        asm.append(f"  add {dst_rv}, {src1_rv}, x31")
                elif op == "shl.b32":
                    if not (0 <= imm < 32):
                        raise LoweringError(f"Shift immediate out of range at line {st.line_no}: {imm}")
                    asm.append(f"  slli {dst_rv}, {src1_rv}, {imm}")
                elif op in ("shr.u32", "shr.b32"):
                    if not (0 <= imm < 32):
                        raise LoweringError(f"Shift immediate out of range at line {st.line_no}: {imm}")
                    asm.append(f"  srli {dst_rv}, {src1_rv}, {imm}")
                elif op == "shr.s32":
                    if not (0 <= imm < 32):
                        raise LoweringError(f"Shift immediate out of range at line {st.line_no}: {imm}")
                    asm.append(f"  srai {dst_rv}, {src1_rv}, {imm}")
                elif op in ("and.b32", "or.b32", "xor.b32", "and.pred", "or.pred", "xor.pred"):
                    base_op = op.split(".")[0]
                    iop = {"and": "andi", "or": "ori", "xor": "xori"}[base_op]
                    rop = {"and": "and", "or": "or", "xor": "xor"}[base_op]
                    sval = (imm & 0xFFFFFFFF)
                    if sval & 0x80000000:
                        sval -= 0x100000000
                    if -2048 <= sval <= 2047:
                        asm.append(f"  {iop} {dst_rv}, {src1_rv}, {sval}")
                    else:
                        asm.extend(emit_li("x31", imm))
                        asm.append(f"  {rop} {dst_rv}, {src1_rv}, x31")
            continue

        # 5b. Branchless min/max: min.s32, max.s32, min.u32, max.u32
        if op in ("min.s32", "max.s32", "min.u32", "max.u32"):
            if len(ops) != 3 or not ops[1].startswith("%") or not ops[2].startswith("%"):
                raise LoweringError(f"Invalid {op} at line {st.line_no}: {st.raw!r}")
            dst_rv = vreg_to_rv[ops[0]]
            a_rv = vreg_to_rv[ops[1]]
            b_rv = vreg_to_rv[ops[2]]
            slt_op = "slt" if op.endswith(".s32") else "sltu"
            if op.startswith("min."):
                asm.append(f"  {slt_op} x31, {a_rv}, {b_rv}")
            else:
                asm.append(f"  {slt_op} x31, {b_rv}, {a_rv}")
            asm.append("  sub x31, x0, x31")
            asm.append(f"  xor {dst_rv}, {a_rv}, {b_rv}")
            asm.append(f"  and {dst_rv}, {dst_rv}, x31")
            asm.append(f"  xor {dst_rv}, {dst_rv}, {b_rv}")
            continue

        # 5c. Bit-field extract: bfe.u32, bfe.s32
        if op in ("bfe.u32", "bfe.s32"):
            if len(ops) != 4:
                raise LoweringError(f"Invalid {op} at line {st.line_no}: {st.raw!r}")
            dst_rv = vreg_to_rv[ops[0]]
            src_rv = vreg_to_rv[ops[1]]
            if ops[2].startswith("%") or ops[3].startswith("%"):
                raise LoweringError(f"Dynamic bitfield extract not supported at line {st.line_no}: {st.raw!r}")
            pos = parse_int_literal(ops[2]) & 0xFF
            ln = parse_int_literal(ops[3]) & 0xFF
            if ln == 0 or pos >= 32:
                asm.append(f"  addi {dst_rv}, x0, 0")
            else:
                if pos + ln > 32:
                    ln = 32 - pos
                lshift = 32 - (pos + ln)
                rshift = 32 - ln
                cur_src = src_rv
                if lshift > 0:
                    asm.append(f"  slli {dst_rv}, {cur_src}, {lshift}")
                    cur_src = dst_rv
                if rshift > 0:
                    rop = "srai" if op == "bfe.s32" else "srli"
                    asm.append(f"  {rop} {dst_rv}, {cur_src}, {rshift}")
                elif cur_src != dst_rv:
                    asm.append(f"  addi {dst_rv}, {cur_src}, 0")
            continue

        # 6. Unary ops: not.b32, not.pred, neg.s32, abs.s32
        if op == "not.b32":
            dst_rv = vreg_to_rv[ops[0]]
            src_rv = vreg_to_rv[ops[1]]
            asm.append(f"  xori {dst_rv}, {src_rv}, -1")
            continue
        if op == "not.pred":
            dst_rv = vreg_to_rv[ops[0]]
            src_rv = vreg_to_rv[ops[1]]
            asm.append(f"  xori {dst_rv}, {src_rv}, 1")
            continue
        if op == "neg.s32":
            dst_rv = vreg_to_rv[ops[0]]
            src_rv = vreg_to_rv[ops[1]]
            asm.append(f"  sub {dst_rv}, x0, {src_rv}")
            continue
        if op == "abs.s32":
            dst_rv = vreg_to_rv[ops[0]]
            src_rv = vreg_to_rv[ops[1]]
            asm.append(f"  srai x31, {src_rv}, 31")
            asm.append(f"  xor {dst_rv}, {src_rv}, x31")
            asm.append(f"  sub {dst_rv}, {dst_rv}, x31")
            continue

        # 7. selp.{b32,u32,s32} %dst, %a_or_imm, %b_or_imm, %p
        if op in ("selp.b32", "selp.u32", "selp.s32"):
            if len(ops) != 4:
                raise LoweringError(f"Invalid {op} at line {st.line_no}: {st.raw!r}")
            dst_rv = vreg_to_rv[ops[0]]
            a_tok, b_tok = ops[1], ops[2]
            p_rv = vreg_to_rv[ops[3]]

            if a_tok == "1" and b_tok == "0":
                if dst_rv != p_rv:
                    asm.append(f"  addi {dst_rv}, {p_rv}, 0")
                continue
            if a_tok == "0" and b_tok == "1":
                asm.append(f"  xori {dst_rv}, {p_rv}, 1")
                continue

            # x31 = -p_rv (0xFFFFFFFF if p!=0 else 0)
            asm.append(f"  sub x31, x0, {p_rv}")
            if a_tok.startswith("%") and b_tok.startswith("%"):
                a_rv = vreg_to_rv[a_tok]
                b_rv = vreg_to_rv[b_tok]
                # dst = (a & mask) | (b & ~mask) = b ^ ((a ^ b) & mask)
                asm.append(f"  xor {dst_rv}, {a_rv}, {b_rv}")
                asm.append(f"  and {dst_rv}, {dst_rv}, x31")
                asm.append(f"  xor {dst_rv}, {dst_rv}, {b_rv}")
            elif a_tok.startswith("%") and not b_tok.startswith("%"):
                a_rv = vreg_to_rv[a_tok]
                b_imm = to_s32(parse_int_literal(b_tok))
                if b_imm == 0:
                    asm.append(f"  and {dst_rv}, {a_rv}, x31")
                elif -2048 <= b_imm <= 2047 and dst_rv != a_rv:
                    asm.append(f"  xori {dst_rv}, {a_rv}, {b_imm}")
                    asm.append(f"  and {dst_rv}, {dst_rv}, x31")
                    asm.append(f"  xori {dst_rv}, {dst_rv}, {b_imm}")
                elif dst_rv != a_rv:
                    asm.extend(emit_li(dst_rv, b_imm))
                    asm.append(f"  xor x31, {a_rv}, {dst_rv}")
                    asm.append(f"  sub {dst_rv}, x0, {p_rv}")
                    asm.append(f"  and {dst_rv}, x31, {dst_rv}")
                    asm.extend(emit_li("x31", b_imm))
                    asm.append(f"  xor {dst_rv}, {dst_rv}, x31")
                else:
                    raise LoweringError(f"selp dst aliases a_rv with large imm at line {st.line_no}")
            elif not a_tok.startswith("%") and b_tok.startswith("%"):
                a_imm = to_s32(parse_int_literal(a_tok))
                b_rv = vreg_to_rv[b_tok]
                if a_imm == 0:
                    asm.append("  xori x31, x31, -1")
                    asm.append(f"  and {dst_rv}, {b_rv}, x31")
                elif -2048 <= a_imm <= 2047 and dst_rv != b_rv:
                    asm.append(f"  xori {dst_rv}, {b_rv}, {a_imm}")
                    asm.append(f"  and {dst_rv}, {dst_rv}, x31")
                    asm.append(f"  xor {dst_rv}, {dst_rv}, {b_rv}")
                elif dst_rv != b_rv:
                    asm.extend(emit_li(dst_rv, a_imm))
                    asm.append(f"  xor {dst_rv}, {b_rv}, {dst_rv}")
                    asm.append(f"  and {dst_rv}, {dst_rv}, x31")
                    asm.append(f"  xor {dst_rv}, {dst_rv}, {b_rv}")
                else:
                    raise LoweringError(f"selp dst aliases b_rv at line {st.line_no}")
            else:
                a_imm = to_s32(parse_int_literal(a_tok))
                b_imm = to_s32(parse_int_literal(b_tok))
                asm.extend(emit_li(dst_rv, a_imm ^ b_imm))
                asm.append(f"  and {dst_rv}, {dst_rv}, x31")
                if -2048 <= b_imm <= 2047:
                    asm.append(f"  xori {dst_rv}, {dst_rv}, {b_imm}")
                else:
                    asm.extend(emit_li("x31", b_imm))
                    asm.append(f"  xor {dst_rv}, {dst_rv}, x31")
            continue

        # 8. setp.<cmp>.<type> %p, %a, %b_or_imm
        if op.startswith("setp."):
            if len(ops) != 3:
                raise LoweringError(f"Invalid {op} at line {st.line_no}: {st.raw!r}")
            parts = op.split(".")
            if len(parts) != 3:
                raise LoweringError(f"Unsupported setp variant {op!r} at line {st.line_no}")
            _, cmp_op, cmp_type = parts
            if cmp_type not in ("u32", "s32", "b32"):
                raise LoweringError(f"Unsupported setp type {cmp_type!r} at line {st.line_no}")
            is_signed = cmp_type == "s32"
            slt_reg = "slt" if is_signed else "sltu"
            slt_imm = "slti" if is_signed else "sltiu"

            p_rv = vreg_to_rv[ops[0]]
            a_rv = vreg_to_rv[ops[1]]
            b_tok = ops[2]

            if b_tok.startswith("%"):
                b_rv = vreg_to_rv[b_tok]
            else:
                imm = parse_int_literal(b_tok)
                if cmp_op in ("lt", "ge") and -2048 <= imm <= 2047:
                    asm.append(f"  {slt_imm} {p_rv}, {a_rv}, {imm}")
                    if cmp_op == "ge":
                        asm.append(f"  xori {p_rv}, {p_rv}, 1")
                    continue
                asm.extend(emit_li("x31", imm))
                b_rv = "x31"

            if cmp_op == "lt":
                asm.append(f"  {slt_reg} {p_rv}, {a_rv}, {b_rv}")
            elif cmp_op == "ge":
                asm.append(f"  {slt_reg} {p_rv}, {a_rv}, {b_rv}")
                asm.append(f"  xori {p_rv}, {p_rv}, 1")
            elif cmp_op == "gt":
                asm.append(f"  {slt_reg} {p_rv}, {b_rv}, {a_rv}")
            elif cmp_op == "le":
                asm.append(f"  {slt_reg} {p_rv}, {b_rv}, {a_rv}")
                asm.append(f"  xori {p_rv}, {p_rv}, 1")
            elif cmp_op == "eq":
                asm.append(f"  xor {p_rv}, {a_rv}, {b_rv}")
                asm.append(f"  sltiu {p_rv}, {p_rv}, 1")
            elif cmp_op == "ne":
                asm.append(f"  xor {p_rv}, {a_rv}, {b_rv}")
                asm.append(f"  sltu {p_rv}, x0, {p_rv}")
            else:
                raise LoweringError(f"Unsupported setp comparison {cmp_op!r} at line {st.line_no}")
            continue

        # 9. ld.global.{b8,u8,s8,b16,u16,s16,b32,u32,s32} (including .nc)
        if op in (
            "ld.global.b8", "ld.global.u8", "ld.global.s8",
            "ld.global.nc.b8", "ld.global.nc.u8", "ld.global.nc.s8",
            "ld.global.b16", "ld.global.u16", "ld.global.s16",
            "ld.global.nc.b16", "ld.global.nc.u16", "ld.global.nc.s16",
            "ld.global.b32", "ld.global.u32", "ld.global.s32",
            "ld.global.nc.b32", "ld.global.nc.u32", "ld.global.nc.s32",
        ):
            if len(ops) != 2:
                raise LoweringError(f"Invalid {op} at line {st.line_no}: {st.raw!r}")
            dst_rv = vreg_to_rv[ops[0]]
            base_v, offset = parse_mem_operand(ops[1])
            base_rv = vreg_to_rv[base_v]
            if -2048 <= offset <= 2047:
                asm.append(f"  lw {dst_rv}, {offset}({base_rv})")
            else:
                asm.extend(emit_li("x31", offset))
                asm.append(f"  add x31, {base_rv}, x31")
                asm.append(f"  lw {dst_rv}, 0(x31)")
            if op.endswith(".u8") or op.endswith(".b8"):
                asm.append(f"  andi {dst_rv}, {dst_rv}, 255")
            elif op.endswith(".s8"):
                asm.append(f"  slli {dst_rv}, {dst_rv}, 24")
                asm.append(f"  srai {dst_rv}, {dst_rv}, 24")
            elif op.endswith(".u16") or op.endswith(".b16"):
                asm.append(f"  slli {dst_rv}, {dst_rv}, 16")
                asm.append(f"  srli {dst_rv}, {dst_rv}, 16")
            elif op.endswith(".s16"):
                asm.append(f"  slli {dst_rv}, {dst_rv}, 16")
                asm.append(f"  srai {dst_rv}, {dst_rv}, 16")
            continue

        # 10. st.global.{b32,u32,s32}
        if op in ("st.global.b32", "st.global.u32", "st.global.s32"):
            if len(ops) != 2:
                raise LoweringError(f"Invalid {op} at line {st.line_no}: {st.raw!r}")
            base_v, offset = parse_mem_operand(ops[0])
            base_rv = vreg_to_rv[base_v]
            val_tok = ops[1]
            if val_tok.startswith("%"):
                val_rv = vreg_to_rv[val_tok]
            else:
                imm = parse_int_literal(val_tok)
                if imm == 0:
                    val_rv = "x0"
                else:
                    asm.extend(emit_li("x31", imm))
                    val_rv = "x31"
            if -2048 <= offset <= 2047:
                asm.append(f"  sw {val_rv}, {offset}({base_rv})")
            else:
                if val_rv == "x31":
                    raise LoweringError(f"Large store offset with immediate value at line {st.line_no}")
                asm.extend(emit_li("x31", offset))
                asm.append(f"  add x31, {base_rv}, x31")
                asm.append(f"  sw {val_rv}, 0(x31)")
            continue

        # 11. bra / bra.uni (predicated or unconditional)
        if op in ("bra", "bra.uni"):
            if len(ops) != 1 or ops[0] not in label_map:
                raise LoweringError(f"Invalid branch target in {st.raw!r} at line {st.line_no}")
            target_lbl = label_map[ops[0]]
            if st.pred:
                p_rv = vreg_to_rv[st.pred]
                b_op = "beq" if st.pred_neg else "bne"
                asm.append(f"  {b_op} {p_rv}, x0, {target_lbl}")
            else:
                asm.append(f"  jal x0, {target_lbl}")
            continue

        # 12. ret -> GPGPU HALT (0x0000302b)
        if op == "ret":
            asm.append(f"  .word 0x{HALT_INSTRUCTION:08x}")
            continue

        raise LoweringError(f"Unsupported PTX instruction at line {st.line_no}: {st.raw!r}")

    asm.append(f"  .size {kernel.name}, .-{kernel.name}")
    asm_text = "\n".join(asm) + "\n"
    meta = {
        "kernel_name": kernel.name,
        "march": march,
        "parameter_base": f"0x{param_base:08x}",
        "block_dim_x": block_dim_x,
        "grid_block_id": grid_block_id,
        "parameters": [
            {
                "index": p.index,
                "name": p.name,
                "type": p.ptype,
                "is_ptr": p.is_ptr,
                "offset_bytes": p.offset_bytes,
                "address": f"0x{param_base + p.offset_bytes:08x}",
            }
            for p in kernel.params
        ],
        "register_allocation": vreg_to_rv,
    }
    return asm_text, vreg_to_rv, meta


def assemble_and_extract_words(
    asm_path: Path,
    elf_path: Path,
    hex_path: Path,
    clang_bin: str,
    lld_bin: str,
    march: str = "rv32i",
) -> List[int]:
    with tempfile.TemporaryDirectory(prefix="cuda_rv32_") as tmp_s:
        tmp = Path(tmp_s)
        obj_path = tmp / "kernel.o"
        ld_path = tmp / "kernel.ld"
        ld_path.write_text(LINKER_SCRIPT, encoding="utf-8")

        asm_cmd = [
            clang_bin,
            "--target=riscv32-unknown-elf",
            f"-march={march}",
            "-mabi=ilp32",
            "-mno-relax",
            "-x",
            "assembler",
            "-c",
            str(asm_path),
            "-o",
            str(obj_path),
        ]
        subprocess.run(asm_cmd, check=True, stdout=subprocess.PIPE, stderr=subprocess.PIPE, text=True)

        link_cmd = [
            lld_bin,
            "-m",
            "elf32lriscv",
            "--no-relax",
            "--build-id=none",
            "-T",
            str(ld_path),
            str(obj_path),
            "-o",
            str(elf_path),
        ]
        subprocess.run(link_cmd, check=True, stdout=subprocess.PIPE, stderr=subprocess.PIPE, text=True)

    elf_bytes = elf_path.read_bytes()
    if len(elf_bytes) < 52 or elf_bytes[:4] != b"\x7fELF":
        raise LoweringError("Invalid ELF32 output")
    phoff, _, _, _, _, phnum, _, _ = struct.unpack_from("<IIIHHHHH", elf_bytes, 28)
    code_bytes = b""
    for i in range(phnum):
        p_type, p_offset, p_vaddr, _, p_filesz, _, _, _ = struct.unpack_from("<8I", elf_bytes, phoff + i * 32)
        if p_type == 1 and p_vaddr == 0:
            code_bytes = elf_bytes[p_offset : p_offset + p_filesz]
            break

    if not code_bytes or len(code_bytes) % 4 != 0:
        raise LoweringError("Executable PT_LOAD segment at vaddr 0x0 missing or unaligned")

    words = list(struct.unpack(f"<{len(code_bytes) // 4}I", code_bytes))
    if not words:
        raise LoweringError("Assembled ELF contains zero instructions")
    if len(words) > MAX_PROGRAM_WORDS:
        raise LoweringError(
            f"Kernel instruction count {len(words)} exceeds {MAX_PROGRAM_WORDS}-word program store capacity"
        )
    if words[-1] != HALT_INSTRUCTION:
        raise LoweringError(f"Final instruction 0x{words[-1]:08x} is not HALT (0x{HALT_INSTRUCTION:08x})")

    with hex_path.open("w", encoding="utf-8") as f:
        for w in words:
            f.write(f"{w:08x}\n")

    return words


def compile_cuda_or_ptx_to_rv32(
    input_path: Path,
    out_dir: Path,
    kernel_name: Optional[str] = None,
    param_base: int = DEFAULT_PARAM_BASE,
    block_dim_x: int = 16,
    grid_block_id: int = 0,
    march: str = "rv32i",
    clang_bin: Optional[str] = None,
    lld_bin: Optional[str] = None,
) -> Dict[str, object]:
    input_path = input_path.resolve()
    out_dir = out_dir.resolve()
    out_dir.mkdir(parents=True, exist_ok=True)

    clang = resolve_tool(clang_bin, CLANG_CANDIDATES, "clang-21")
    lld = resolve_tool(lld_bin, LLD_CANDIDATES, "ld.lld")

    if input_path.suffix == ".cu":
        ptx_path = out_dir / f"{input_path.stem}.ptx"
        clang_cmd = [
            clang,
            "--cuda-device-only",
            "-x",
            "cuda",
            "-nocudainc",
            "-nocudalib",
            "--cuda-gpu-arch=sm_70",
            "-m32",
            "-std=c++17",
            "-fdeclspec",
            "-O2",
            f"-I{DEFAULT_HEADER_DIR}",
            "-S",
            str(input_path),
            "-o",
            str(ptx_path),
        ]
        subprocess.run(clang_cmd, check=True, stdout=subprocess.PIPE, stderr=subprocess.PIPE, text=True)
    elif input_path.suffix == ".ptx":
        ptx_path = input_path
    else:
        raise LoweringError(f"Unsupported input extension {input_path.suffix!r} (expected .cu or .ptx)")

    ptx_text = ptx_path.read_text(encoding="utf-8")
    entries = extract_entries_from_ptx(ptx_text)
    selected_name = kernel_name if kernel_name else next(iter(entries.keys()))
    if selected_name not in entries:
        avail = ", ".join(entries.keys())
        raise LoweringError(f"Kernel {selected_name!r} not found in {ptx_path.name} (available: {avail})")

    param_text, body_lines = entries[selected_name]
    parsed = parse_kernel_entry(selected_name, param_text, body_lines)
    asm_text, _, meta = lower_kernel_to_rv32_asm(
        parsed,
        param_base=param_base,
        block_dim_x=block_dim_x,
        grid_block_id=grid_block_id,
        march=march,
    )

    asm_path = out_dir / f"{selected_name}.s"
    elf_path = out_dir / f"{selected_name}.elf"
    hex_path = out_dir / f"{selected_name}.hex"
    json_path = out_dir / f"{selected_name}.json"

    asm_path.write_text(asm_text, encoding="utf-8")
    words = assemble_and_extract_words(asm_path, elf_path, hex_path, clang, lld, march=march)

    result = {
        **meta,
        "source_path": str(input_path),
        "ptx_path": str(ptx_path),
        "asm_path": str(asm_path),
        "elf_path": str(elf_path),
        "hex_path": str(hex_path),
        "json_path": str(json_path),
        "entry": 0,
        "word_count": len(words),
        "words_hex": [f"0x{w:08x}" for w in words],
        "words_u32": words,
        "sha256": {
            "ptx": sha256_file(ptx_path),
            "asm": sha256_file(asm_path),
            "elf": sha256_file(elf_path),
            "hex": sha256_file(hex_path),
        },
    }
    json_path.write_text(json.dumps(result, indent=2) + "\n", encoding="utf-8")
    return result


def compile_all_kernels(
    input_path: Path,
    out_dir: Path,
    param_base: int = DEFAULT_PARAM_BASE,
    block_dim_x: int = 16,
    grid_block_id: int = 0,
    march: str = "rv32i",
    clang_bin: Optional[str] = None,
    lld_bin: Optional[str] = None,
) -> List[Dict[str, object]]:
    input_path = input_path.resolve()
    out_dir = out_dir.resolve()
    out_dir.mkdir(parents=True, exist_ok=True)
    clang = resolve_tool(clang_bin, CLANG_CANDIDATES, "clang-21")
    if input_path.suffix == ".cu":
        ptx_path = out_dir / f"{input_path.stem}.ptx"
        subprocess.run(
            [
                clang, "--cuda-device-only", "-x", "cuda", "-nocudainc", "-nocudalib",
                "--cuda-gpu-arch=sm_70", "-m32", "-std=c++17", "-fdeclspec", "-O2",
                f"-I{DEFAULT_HEADER_DIR}", "-S", str(input_path), "-o", str(ptx_path),
            ],
            check=True,
            stdout=subprocess.PIPE,
            stderr=subprocess.PIPE,
            text=True,
        )
    elif input_path.suffix == ".ptx":
        ptx_path = input_path
    else:
        raise LoweringError(f"Unsupported input extension {input_path.suffix!r}")

    entries = extract_entries_from_ptx(ptx_path.read_text(encoding="utf-8"))
    return [
        compile_cuda_or_ptx_to_rv32(
            input_path=ptx_path,
            out_dir=out_dir,
            kernel_name=kname,
            param_base=param_base,
            block_dim_x=block_dim_x,
            grid_block_id=grid_block_id,
            march=march,
            clang_bin=clang_bin,
            lld_bin=lld_bin,
        )
        for kname in entries
    ]


def main(argv: Optional[Sequence[str]] = None) -> int:
    parser = argparse.ArgumentParser(description="Compile CUDA (.cu) or PTX32 (.ptx) to 4-CU RV32I/RV32IM machine code")
    parser.add_argument("input", type=Path, help="Input .cu or .ptx file")
    parser.add_argument("--kernel", type=str, default=None, help="Kernel .entry name (defaults to first entry)")
    parser.add_argument("-o", "--out-dir", type=Path, required=True, help="Output directory for .ptx/.s/.elf/.hex/.json")
    parser.add_argument("--param-base", type=lambda s: int(s, 0), default=DEFAULT_PARAM_BASE, help="DDR parameter block base address")
    parser.add_argument("--block-dim-x", type=int, default=16, help="Threads per block (default: 16 for 4 CUs x 4 lanes)")
    parser.add_argument("--grid-block-id", type=int, default=0, help="Static blockIdx.x value when CFG_AUTOSEED is not overridden")
    parser.add_argument("--march", choices=("rv32i", "rv32im"), default="rv32i", help="Target ISA (default: rv32i; use rv32im for native hardware MUL/DIV/REM)")
    parser.add_argument("--list-kernels", action="store_true", help="List available kernels in the input and exit")
    args = parser.parse_args(argv)

    try:
        if args.list_kernels:
            if args.input.suffix == ".cu":
                clang = resolve_tool(None, CLANG_CANDIDATES, "clang-21")
                args.out_dir.mkdir(parents=True, exist_ok=True)
                ptx_path = args.out_dir / f"{args.input.stem}.ptx"
                subprocess.run(
                    [
                        clang, "--cuda-device-only", "-x", "cuda", "-nocudainc", "-nocudalib",
                        "--cuda-gpu-arch=sm_70", "-m32", "-std=c++17", "-fdeclspec", "-O2",
                        f"-I{DEFAULT_HEADER_DIR}", "-S", str(args.input.resolve()), "-o", str(ptx_path),
                    ],
                    check=True,
                )
                ptx_text = ptx_path.read_text(encoding="utf-8")
            else:
                ptx_text = args.input.read_text(encoding="utf-8")
            entries = extract_entries_from_ptx(ptx_text)
            for k in entries:
                print(k)
            return 0

        res = compile_cuda_or_ptx_to_rv32(
            input_path=args.input,
            out_dir=args.out_dir,
            kernel_name=args.kernel,
            param_base=args.param_base,
            block_dim_x=args.block_dim_x,
            grid_block_id=args.grid_block_id,
            march=args.march,
        )
        print(
            json.dumps(
                {
                    "kernel": res["kernel_name"],
                    "word_count": res["word_count"],
                    "hex_path": res["hex_path"],
                    "elf_path": res["elf_path"],
                    "json_path": res["json_path"],
                }
            )
        )
        return 0
    except Exception as exc:
        print(f"ERROR: {exc}", file=sys.stderr)
        return 1


if __name__ == "__main__":
    sys.exit(main())
