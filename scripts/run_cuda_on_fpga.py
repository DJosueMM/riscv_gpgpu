#!/usr/bin/env python3
"""End-to-End Host CUDA (.cu) -> RV32I -> 4-CU FPGA / Simulator Runner.

Takes a freestanding CUDA C++ (.cu) or PTX32 (.ptx) file on the host,
compiles the requested kernel(s) to RV32I machine code using
`scripts/compile_cuda_to_rv32.py`, builds a 4-CU launch specification with
DDR input arrays, output arrays, parameter block, and golden reference values,
and executes the kernel on:
  - `sim`: The local 4-CU x 4-SIMD-lane (16-thread) RV32I hardware model,
  - `kria`: The physical Kria KV260 FPGA over SSH (`modular_cuda_launch_aarch64`),
  - `both`: Both the local 4-CU simulator and the physical Kria KV260 FPGA.

Usage examples:
  # Run all 4 CUDA kernels on both simulator and physical Kria KV260:
  python3 scripts/run_cuda_on_fpga.py cuda_demo/gpgpu_kernels.cu --all-demos --target both

  # Run a specific kernel on the physical Kria KV260:
  python3 scripts/run_cuda_on_fpga.py cuda_demo/gpgpu_kernels.cu --kernel xorshift32_grid_stride --target kria
"""

from __future__ import annotations

import argparse
import json
from pathlib import Path
import subprocess
import sys
from typing import Dict, List, Optional, Sequence, Tuple

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT / "scripts"))
import compile_cuda_to_rv32 as cuda_compiler  # noqa: E402

DEFAULT_OUT_DIR = ROOT / "build" / "cuda_fpga_run"
AARCH64_RUNNER = ROOT / "build" / "modular_cuda_launch" / "modular_cuda_launch_aarch64"
BUILD_RUNNER_SCRIPT = ROOT / "scripts" / "build_modular_cuda_launch.sh"


def sign_extend(val: int, bits: int) -> int:
    mask = (1 << bits) - 1
    v = val & mask
    sign_bit = 1 << (bits - 1)
    return (v ^ sign_bit) - sign_bit


def run_4cu_rv32_simulator(
    program_words: Sequence[int],
    param_base: int,
    param_words: Sequence[int],
    writes: Sequence[Tuple[int, Sequence[int]]],
    reads: Sequence[Tuple[str, int, int, Sequence[int]]],
    thread_bases: Sequence[int] = (0,),
    active_mask: int = 15,
) -> Dict[str, object]:
    """Execute RV32I kernel across 4 Compute Units x 4 SIMD lanes (16 threads/block)."""
    ddr: Dict[int, int] = {}
    for _, addr, count, _ in reads:
        for i in range(count):
            ddr[addr + i * 4] = 0
    for addr, words in writes:
        for i, w in enumerate(words):
            ddr[addr + i * 4] = w & 0xFFFFFFFF
    for i, w in enumerate(param_words):
        ddr[param_base + i * 4] = w & 0xFFFFFFFF

    block_records: List[Dict[str, object]] = []
    total_retired_all = 0

    for blk_idx, base_tid in enumerate(thread_bases):
        cu_retired = [0, 0, 0, 0]
        cu_status = ["0x0", "0x0", "0x0", "0x0"]
        for cu in range(4):
            regs = [[0] * 32 for _ in range(4)]
            for lane in range(4):
                regs[lane][3] = (base_tid + cu * 4 + lane) & 0xFFFFFFFF

            pc = 0
            retired = 0
            for _ in range(200000):
                insn = program_words[pc // 4]
                retired += 1
                if insn == 0x0000302B:
                    cu_retired[cu] = retired
                    cu_status[cu] = "0x10f02"
                    break

                opcode = insn & 0x7F
                rd = (insn >> 7) & 0x1F
                funct3 = (insn >> 12) & 0x7
                rs1 = (insn >> 15) & 0x1F
                rs2 = (insn >> 20) & 0x1F
                funct7 = (insn >> 25) & 0x7F
                next_pc = (pc + 4) & 0xFFFFFFFF

                for lane in range(4):
                    if ((active_mask >> lane) & 1) == 0:
                        continue
                    v1 = 0 if rs1 == 0 else regs[lane][rs1]
                    v2 = 0 if rs2 == 0 else regs[lane][rs2]
                    s_v1 = sign_extend(v1, 32)
                    s_v2 = sign_extend(v2, 32)
                    wb = 0
                    write_rd = False

                    if opcode == 0x37:  # LUI
                        wb = insn & 0xFFFFF000
                        write_rd = True
                    elif opcode == 0x17:  # AUIPC
                        wb = (pc + (insn & 0xFFFFF000)) & 0xFFFFFFFF
                        write_rd = True
                    elif opcode == 0x13:  # OP-IMM
                        imm = sign_extend(insn >> 20, 12)
                        uimm = imm & 0xFFFFFFFF
                        shamt = rs2
                        write_rd = True
                        if funct3 == 0:
                            wb = (v1 + uimm) & 0xFFFFFFFF
                        elif funct3 == 2:
                            wb = 1 if s_v1 < imm else 0
                        elif funct3 == 3:
                            wb = 1 if v1 < uimm else 0
                        elif funct3 == 4:
                            wb = (v1 ^ uimm) & 0xFFFFFFFF
                        elif funct3 == 6:
                            wb = (v1 | uimm) & 0xFFFFFFFF
                        elif funct3 == 7:
                            wb = (v1 & uimm) & 0xFFFFFFFF
                        elif funct3 == 1:
                            wb = (v1 << shamt) & 0xFFFFFFFF
                        elif funct3 == 5:
                            wb = ((s_v1 >> shamt) & 0xFFFFFFFF) if funct7 == 0x20 else (v1 >> shamt)
                    elif opcode == 0x33 and funct7 == 1:  # RV32M
                        write_rd = True
                        if funct3 == 0:  # MUL
                            wb = (v1 * v2) & 0xFFFFFFFF
                        elif funct3 == 1:  # MULH
                            wb = ((s_v1 * s_v2) >> 32) & 0xFFFFFFFF
                        elif funct3 == 2:  # MULHSU
                            wb = ((s_v1 * v2) >> 32) & 0xFFFFFFFF
                        elif funct3 == 3:  # MULHU
                            wb = ((v1 * v2) >> 32) & 0xFFFFFFFF
                        elif funct3 == 4:  # DIV
                            if v2 == 0:
                                wb = 0xFFFFFFFF
                            elif v1 == 0x80000000 and v2 == 0xFFFFFFFF:
                                wb = 0x80000000
                            else:
                                q = abs(s_v1) // abs(s_v2)
                                if (s_v1 < 0) ^ (s_v2 < 0):
                                    q = -q
                                wb = q & 0xFFFFFFFF
                        elif funct3 == 5:  # DIVU
                            wb = 0xFFFFFFFF if v2 == 0 else ((v1 // v2) & 0xFFFFFFFF)
                        elif funct3 == 6:  # REM
                            if v2 == 0:
                                wb = v1 & 0xFFFFFFFF
                            elif v1 == 0x80000000 and v2 == 0xFFFFFFFF:
                                wb = 0
                            else:
                                r = abs(s_v1) % abs(s_v2)
                                if s_v1 < 0:
                                    r = -r
                                wb = r & 0xFFFFFFFF
                        elif funct3 == 7:  # REMU
                            wb = (v1 & 0xFFFFFFFF) if v2 == 0 else ((v1 % v2) & 0xFFFFFFFF)
                    elif opcode == 0x33:  # OP
                        write_rd = True
                        sh = v2 & 0x1F
                        if funct3 == 0:
                            wb = ((v1 - v2) if funct7 == 0x20 else (v1 + v2)) & 0xFFFFFFFF
                        elif funct3 == 1:
                            wb = (v1 << sh) & 0xFFFFFFFF
                        elif funct3 == 2:
                            wb = 1 if s_v1 < s_v2 else 0
                        elif funct3 == 3:
                            wb = 1 if v1 < v2 else 0
                        elif funct3 == 4:
                            wb = (v1 ^ v2) & 0xFFFFFFFF
                        elif funct3 == 5:
                            wb = ((s_v1 >> sh) & 0xFFFFFFFF) if funct7 == 0x20 else (v1 >> sh)
                        elif funct3 == 6:
                            wb = (v1 | v2) & 0xFFFFFFFF
                        elif funct3 == 7:
                            wb = (v1 & v2) & 0xFFFFFFFF
                    elif opcode == 0x03 and funct3 == 2:  # LW
                        imm = sign_extend(insn >> 20, 12)
                        addr = (v1 + imm) & 0xFFFFFFFF
                        wb = ddr.get(addr, 0)
                        write_rd = True
                    elif opcode == 0x23 and funct3 == 2:  # SW
                        imm12 = ((insn >> 25) << 5) | ((insn >> 7) & 0x1F)
                        imm = sign_extend(imm12, 12)
                        addr = (v1 + imm) & 0xFFFFFFFF
                        ddr[addr] = v2 & 0xFFFFFFFF
                    elif opcode == 0x2B and funct3 == 2:  # SW.COND (predicated per-lane store)
                        if v1 != 0:
                            ddr[v1 & 0xFFFFFFFF] = v2 & 0xFFFFFFFF
                    elif opcode == 0x63:  # BRANCH
                        if lane == 0:
                            b12 = (insn >> 31) & 1
                            b11 = (insn >> 7) & 1
                            b10_5 = (insn >> 25) & 0x3F
                            b4_1 = (insn >> 8) & 0xF
                            off = sign_extend((b12 << 12) | (b11 << 11) | (b10_5 << 5) | (b4_1 << 1), 13)
                            take = False
                            if funct3 == 0:
                                take = v1 == v2
                            elif funct3 == 1:
                                take = v1 != v2
                            elif funct3 == 4:
                                take = s_v1 < s_v2
                            elif funct3 == 5:
                                take = s_v1 >= s_v2
                            elif funct3 == 6:
                                take = v1 < v2
                            elif funct3 == 7:
                                take = v1 >= v2
                            if take:
                                next_pc = (pc + off) & 0xFFFFFFFF
                    elif opcode == 0x6F:  # JAL
                        j20 = (insn >> 31) & 1
                        j10_1 = (insn >> 21) & 0x3FF
                        j11 = (insn >> 20) & 1
                        j19_12 = (insn >> 12) & 0xFF
                        off = sign_extend((j20 << 20) | (j19_12 << 12) | (j11 << 11) | (j10_1 << 1), 21)
                        wb = (pc + 4) & 0xFFFFFFFF
                        write_rd = True
                        if lane == 0:
                            next_pc = (pc + off) & 0xFFFFFFFF
                    else:
                        raise RuntimeError(f"Unsupported RV32I word 0x{insn:08x} at PC 0x{pc:x}")

                    if write_rd and rd != 0:
                        regs[lane][rd] = wb & 0xFFFFFFFF
                pc = next_pc

        blk_tot = sum(cu_retired)
        total_retired_all += blk_tot
        block_records.append(
            {
                "block_index": blk_idx,
                "thread_base": base_tid,
                "status": "0xf06",
                "total_retired": blk_tot,
                "cu_retired": cu_retired,
                "cu_status": cu_status,
            }
        )

    readback_results = []
    all_ok = True
    for label, addr, count, expected in reads:
        actual = [ddr.get(addr + i * 4, 0) for i in range(count)]
        verified = len(expected) == count
        mismatches = sum(1 for a, e in zip(actual, expected) if a != e) if verified else 0
        if mismatches > 0:
            all_ok = False
        readback_results.append(
            {
                "label": label,
                "address": f"0x{addr:08x}",
                "word_count": count,
                "verified": verified,
                "match": mismatches == 0,
                "mismatch_count": mismatches,
                "actual_u32": actual,
                "actual_hex": [f"0x{w:08x}" for w in actual],
            }
        )

    return {
        "backend": "4cu_rv32_simulator",
        "result": "PASS" if all_ok else "FAIL",
        "program_word_count": len(program_words),
        "total_retired_all_blocks": total_retired_all,
        "block_launches": block_records,
        "readbacks": readback_results,
    }


def write_spec_file(
    spec_path: Path,
    kernel_name: str,
    program_words: Sequence[int],
    param_base: int,
    param_words: Sequence[int],
    writes: Sequence[Tuple[int, Sequence[int]]],
    reads: Sequence[Tuple[str, int, int, Sequence[int]]],
    thread_bases: Sequence[int] = (0,),
    active_mask: int = 15,
) -> None:
    lines = [
        f"KERNEL {kernel_name}",
        f"ACTIVE_MASK {active_mask}",
        f"PARAM_BASE 0x{param_base:08x}",
        "PARAMS " + " ".join(f"0x{w:08x}" for w in param_words),
        "THREAD_BASES " + " ".join(str(b) for b in thread_bases),
        "PROGRAM " + " ".join(f"0x{w:08x}" for w in program_words),
    ]
    for addr, words in writes:
        lines.append(f"WRITE 0x{addr:08x} " + " ".join(f"0x{w:08x}" for w in words))
    for label, addr, count, expected in reads:
        lines.append(f"READ {label} 0x{addr:08x} {count}")
        if expected:
            lines.append(f"EXPECT {label} " + " ".join(f"0x{w:08x}" for w in expected))
    spec_path.write_text("\n".join(lines) + "\n", encoding="utf-8")


def build_demo_workload(kernel_name: str, n: int = 64) -> Tuple[
    int,
    List[int],
    List[Tuple[int, List[int]]],
    List[Tuple[str, int, int, List[int]]],
    List[int],
]:
    """Construct DDR buffers, parameter block, and golden output for a demo kernel."""
    param_base = 0x60000300
    if kernel_name == "vector_add":
        # Multi-block launch: 4 blocks x 16 threads = 64 elements via CFG_AUTOSEED (0, 16, 32, 48)
        a_addr, b_addr, c_addr = 0x60000400, 0x60000600, 0x60000800
        a = [(1000 + i * 3) & 0xFFFFFFFF for i in range(n)]
        b = [(2000 + i * 7) & 0xFFFFFFFF for i in range(n)]
        exp = [((x + y) & 0xFFFFFFFF) for x, y in zip(a, b)]
        params = [a_addr, b_addr, c_addr, n]
        writes = [(a_addr, a), (b_addr, b)]
        reads = [("C", c_addr, n, exp)]
        thread_bases = list(range(0, n, 16))
        return param_base, params, writes, reads, thread_bases

    if kernel_name == "saxpy_grid_stride":
        # 16 threads loop across N=64 elements: Out[i] = (X[i] << 2) + Y[i]
        x_addr, y_addr, out_addr = 0x60000400, 0x60000600, 0x60000800
        x = [(50 + i * 11) & 0xFFFFFFFF for i in range(n)]
        y = [(300 + i * 5) & 0xFFFFFFFF for i in range(n)]
        exp = [(((xv << 2) + yv) & 0xFFFFFFFF) for xv, yv in zip(x, y)]
        params = [x_addr, y_addr, out_addr, n]
        writes = [(x_addr, x), (y_addr, y)]
        reads = [("Out", out_addr, n, exp)]
        return param_base, params, writes, reads, [0]

    if kernel_name == "stencil_3tap_grid_stride":
        # 16 threads loop across N=64 elements: Out[i] = In[i] + 2*In[i+1] + In[i+2]
        in_addr, out_addr = 0x60000800, 0x60000A00
        in_arr = [(100 + i * 5 + (i & 3)) & 0xFFFFFFFF for i in range(n + 2)]
        exp = [
            ((in_arr[i] + (in_arr[i + 1] << 1) + in_arr[i + 2]) & 0xFFFFFFFF)
            for i in range(n)
        ]
        params = [in_addr, out_addr, n]
        writes = [(in_addr, in_arr)]
        reads = [("Out", out_addr, n, exp)]
        return param_base, params, writes, reads, [0]

    if kernel_name == "xorshift32_grid_stride":
        # 16 threads loop across N=64 elements: 4 rounds of XORShift32 + key
        in_addr, out_addr = 0x60000B00, 0x60000D00
        key = 0x9E3779B9
        in_arr = [(0x13572468 + i * 0x10001) & 0xFFFFFFFF for i in range(n)]
        exp = []
        for v in in_arr:
            x = v
            for _ in range(4):
                x = (x ^ ((x << 13) & 0xFFFFFFFF)) & 0xFFFFFFFF
                x = (x ^ (x >> 17)) & 0xFFFFFFFF
                x = (x ^ ((x << 5) & 0xFFFFFFFF)) & 0xFFFFFFFF
                x = (x + key) & 0xFFFFFFFF
            exp.append(x)
        params = [in_addr, out_addr, key, n]
        writes = [(in_addr, in_arr)]
        reads = [("Out", out_addr, n, exp)]
        return param_base, params, writes, reads, [0]

    # ── Rodinia Benchmark Suite Workloads ────────────────────────────────────
    if kernel_name == "rodinia_bfs_step":
        # 64-node graph: nodes 0..15 are in the active frontier (mask[i]=1, cost[i]=2),
        # each node i has outgoing edge0[i] = (i + 16) % n. Nodes 16..31 are unvisited
        # (visited=0, cost=0xFFFFFFFF) and get discovered with cost=3 and updating_mask=1.
        # Nodes 32..47 are already visited (visited=1, cost=1) so even if pointed to, they are untouched.
        e0_addr   = 0x60001000
        e1_addr   = 0x60001200
        mask_addr = 0x60001400
        upd_addr  = 0x60001600
        vis_addr  = 0x60001800
        cost_addr = 0x60001A00

        edge0 = [((i + 16) % n) for i in range(n)]
        edge1 = [((i + 32) % n) for i in range(n)]
        mask_in = [1 if (i < 16 or (32 <= i < 40)) else 0 for i in range(n)]
        upd_in  = [0 for _ in range(n)]
        vis_in  = [1 if (i < 16 or (32 <= i < 56)) else 0 for i in range(n)]
        cost_in = [
            2 if i < 16 else (1 if 32 <= i < 56 else 0xFFFFFFFF)
            for i in range(n)
        ]

        exp_mask = [0 for _ in range(n)]
        exp_upd  = list(upd_in)
        exp_cost = list(cost_in)
        for i in range(n):
            m = mask_in[i]
            c_next = (cost_in[i] + 1) & 0xFFFFFFFF
            e0 = edge0[i]
            if m != 0 and vis_in[e0] == 0:
                exp_cost[e0] = c_next
                exp_upd[e0] = 1

        params = [e0_addr, e1_addr, mask_addr, upd_addr, vis_addr, cost_addr, n]
        writes = [
            (e0_addr, edge0),
            (e1_addr, edge1),
            (mask_addr, mask_in),
            (upd_addr, upd_in),
            (vis_addr, vis_in),
            (cost_addr, cost_in),
        ]
        reads = [
            ("BFS_Cost", cost_addr, n, exp_cost),
            ("BFS_UpdatingMask", upd_addr, n, exp_upd),
            ("BFS_MaskCleared", mask_addr, n, exp_mask),
        ]
        return param_base, params, writes, reads, [0]

    if kernel_name == "rodinia_bfs_mask_update":
        # Kernel 2 of Rodinia BFS: commits updating_mask into mask and visited, clears updating_mask
        mask_addr = 0x60001400
        upd_addr  = 0x60001600
        vis_addr  = 0x60001800

        upd_in = [1 if ((i % 3) == 1) else 0 for i in range(n)]
        vis_in = [1 if (i < 16) else 0 for i in range(n)]
        mask_in = [0 for _ in range(n)]

        exp_mask = [1 if u != 0 else 0 for u in upd_in]
        exp_vis  = [1 if u != 0 else v for u, v in zip(upd_in, vis_in)]
        exp_upd  = [0 for _ in range(n)]

        params = [mask_addr, upd_addr, vis_addr, n]
        writes = [
            (mask_addr, mask_in),
            (upd_addr, upd_in),
            (vis_addr, vis_in),
        ]
        reads = [
            ("BFS_Mask", mask_addr, n, exp_mask),
            ("BFS_Visited", vis_addr, n, exp_vis),
            ("BFS_UpdatingCleared", upd_addr, n, exp_upd),
        ]
        return param_base, params, writes, reads, [0]

    if kernel_name == "rodinia_hotspot_1d":
        # Rodinia HotSpot 1D thermal diffusion step in Q16 fixed-point:
        # T_out[i] = T[i+1] + (P[i] >> 2) + ((T[i] + T[i+2] - 2*T[i+1]) >> 3)
        temp_addr  = 0x60002000
        power_addr = 0x60002200
        out_addr   = 0x60002400

        temp_padded = [(3000 + ((i * 19) ^ (i * 7)) * 8) for i in range(n + 2)]
        power       = [(120 + (i % 11) * 16) for i in range(n)]
        exp = []
        for i in range(n):
            tl = sign_extend(temp_padded[i], 32)
            tc = sign_extend(temp_padded[i + 1], 32)
            tr = sign_extend(temp_padded[i + 2], 32)
            pv = sign_extend(power[i], 32)
            lap = (tl + tr) - (tc << 1)
            res = tc + (pv >> 2) + (lap >> 3)
            exp.append(res & 0xFFFFFFFF)

        params = [temp_addr, power_addr, out_addr, n]
        writes = [
            (temp_addr, [x & 0xFFFFFFFF for x in temp_padded]),
            (power_addr, [x & 0xFFFFFFFF for x in power]),
        ]
        reads = [("HotSpot_TempOut", out_addr, n, exp)]
        return param_base, params, writes, reads, [0]

    if kernel_name == "rodinia_nw_anti_diagonal":
        # Rodinia Needleman-Wunsch dynamic programming wavefront step:
        # score[i] = max(nw[i] + bonus[i], max(north[i] - penalty, west[i] - penalty))
        nw_addr    = 0x60003000
        north_addr = 0x60003200
        west_addr  = 0x60003400
        bonus_addr = 0x60003600
        out_addr   = 0x60003800
        penalty    = 10

        nw_in    = [100 + ((i * 13) % 47) - 20 for i in range(n)]
        north_in = [105 + ((i * 29) % 53) - 25 for i in range(n)]
        west_in  = [102 + ((i * 17) % 41) - 18 for i in range(n)]
        bonus_in = [5 if ((i * 7) % 3 == 0) else -3 for i in range(n)]
        exp = []
        for i in range(n):
            c_diag  = nw_in[i] + bonus_in[i]
            c_north = north_in[i] - penalty
            c_west  = west_in[i] - penalty
            best    = max(c_diag, max(c_north, c_west))
            exp.append(best & 0xFFFFFFFF)

        params = [nw_addr, north_addr, west_addr, bonus_addr, out_addr, penalty & 0xFFFFFFFF, n]
        writes = [
            (nw_addr,    [x & 0xFFFFFFFF for x in nw_in]),
            (north_addr, [x & 0xFFFFFFFF for x in north_in]),
            (west_addr,  [x & 0xFFFFFFFF for x in west_in]),
            (bonus_addr, [x & 0xFFFFFFFF for x in bonus_in]),
        ]
        reads = [("NW_ScoreOut", out_addr, n, exp)]
        return param_base, params, writes, reads, [0]

    if kernel_name == "rodinia_gaussian_fan2":
        # Rodinia Gaussian Elimination Fan2 row/RHS elimination:
        # a_out[i] = a_in[i] - 5 * pivot_row[i], b_out[i] = b_in[i] - 5 * b_pivot[i]
        ain_addr  = 0x60004000
        piv_addr  = 0x60004200
        bin_addr  = 0x60004400
        bpiv_addr = 0x60004600
        aout_addr = 0x60004800
        bout_addr = 0x60004A00

        a_in  = [500 + i * 9 for i in range(n)]
        piv   = [20 + (i % 13) * 3 for i in range(n)]
        b_in  = [1000 + i * 15 for i in range(n)]
        b_piv = [30 + (i % 9) * 4 for i in range(n)]

        exp_a = [((a_in[i] - 5 * piv[i]) & 0xFFFFFFFF) for i in range(n)]
        exp_b = [((b_in[i] - 5 * b_piv[i]) & 0xFFFFFFFF) for i in range(n)]

        params = [ain_addr, piv_addr, bin_addr, bpiv_addr, aout_addr, bout_addr, n]
        writes = [
            (ain_addr,  [x & 0xFFFFFFFF for x in a_in]),
            (piv_addr,  [x & 0xFFFFFFFF for x in piv]),
            (bin_addr,  [x & 0xFFFFFFFF for x in b_in]),
            (bpiv_addr, [x & 0xFFFFFFFF for x in b_piv]),
        ]
        reads = [
            ("Gaussian_AOut", aout_addr, n, exp_a),
            ("Gaussian_BOut", bout_addr, n, exp_b),
        ]
        return param_base, params, writes, reads, [0]

    if kernel_name == "rodinia_pathfinder_dynprog":
        # Rodinia PathFinder dynamic programming shortest-path step:
        # out[i] = wall[i] + min(prev[i], min(prev[i+1], prev[i+2]))
        prev_addr = 0x60005000
        wall_addr = 0x60005200
        out_addr  = 0x60005400

        prev_padded = [80 + ((i * 23) % 37) for i in range(n + 2)]
        wall        = [10 + ((i * 11) % 19) for i in range(n)]
        exp = [
            ((wall[i] + min(prev_padded[i], prev_padded[i + 1], prev_padded[i + 2])) & 0xFFFFFFFF)
            for i in range(n)
        ]

        params = [prev_addr, wall_addr, out_addr, n]
        writes = [
            (prev_addr, [x & 0xFFFFFFFF for x in prev_padded]),
            (wall_addr, [x & 0xFFFFFFFF for x in wall]),
        ]
        reads = [("PathFinder_Out", out_addr, n, exp)]
        return param_base, params, writes, reads, [0]

    if kernel_name == "rodinia_bfs_push_2edge":
        # 2-outgoing-edge CSR frontier push: each active node i in 0..15 expands BOTH
        # edge0[i] = i + 16 (targets 16..31) and edge1[i] = i + 32 (targets 32..47).
        # Inactive nodes i >= 16 point to self (edge0[i]=i, edge1[i]=i) so their
        # branchless read-modify-write only touches their own slot i without racing
        # across the 4 independent CUs.
        e0_addr   = 0x60001000
        e1_addr   = 0x60001200
        mask_addr = 0x60001400
        upd_addr  = 0x60001600
        vis_addr  = 0x60001800
        cost_addr = 0x60001A00

        edge0 = [(i + 16) if i < 16 else i for i in range(n)]
        edge1 = [(i + 32) if i < 16 else i for i in range(n)]
        mask_in = [1 if i < 16 else 0 for i in range(n)]
        upd_in  = [0 for _ in range(n)]
        vis_in  = [1 if (i < 16 or (40 <= i < 48)) else 0 for i in range(n)]
        cost_in = [
            1 if i < 16 else (2 if 40 <= i < 48 else 0xFFFFFFFF)
            for i in range(n)
        ]

        exp_mask = [0 for _ in range(n)]
        exp_upd  = list(upd_in)
        exp_cost = list(cost_in)
        for i in range(n):
            m = mask_in[i]
            c_next = (cost_in[i] + 1) & 0xFFFFFFFF
            e0 = edge0[i]
            if m != 0 and vis_in[e0] == 0:
                exp_cost[e0] = c_next
                exp_upd[e0]  = 1
            e1 = edge1[i]
            if m != 0 and vis_in[e1] == 0:
                exp_cost[e1] = c_next
                exp_upd[e1]  = 1

        params = [e0_addr, e1_addr, mask_addr, upd_addr, vis_addr, cost_addr, n]
        writes = [
            (e0_addr, edge0),
            (e1_addr, edge1),
            (mask_addr, mask_in),
            (upd_addr, upd_in),
            (vis_addr, vis_in),
            (cost_addr, cost_in),
        ]
        reads = [
            ("BFS2Edge_Cost", cost_addr, n, exp_cost),
            ("BFS2Edge_UpdatingMask", upd_addr, n, exp_upd),
            ("BFS2Edge_MaskCleared", mask_addr, n, exp_mask),
        ]
        return param_base, params, writes, reads, [0]

    if kernel_name == "rodinia_bfs_pull_2parent":
        # Bottom-Up / Pull Direction-Optimizing BFS: each unvisited node i inspects
        # incoming parents in_parent0[i] and in_parent1[i] and selects min(cost[p]+1).
        p0_addr   = 0x60001000
        p1_addr   = 0x60001200
        mask_addr = 0x60001400
        upd_addr  = 0x60001600
        vis_addr  = 0x60001800
        cost_addr = 0x60001A00

        in_p0   = [(i % 16) for i in range(n)]
        in_p1   = [((i + 5) % 24) for i in range(n)]
        mask_in = [1 if i < 16 else 0 for i in range(n)]
        upd_in  = [0 for _ in range(n)]
        vis_in  = [1 if i < 16 else 0 for i in range(n)]
        cost_in = [(2 + (i % 5)) if i < 16 else 0xFFFFFFFF for i in range(n)]

        exp_upd  = list(upd_in)
        exp_cost = list(cost_in)
        for i in range(n):
            v_self = vis_in[i]
            p0 = in_p0[i]
            p1 = in_p1[i]
            m0 = mask_in[p0]
            m1 = mask_in[p1]
            c0 = ((cost_in[p0] + 1) & 0xFFFFFFFF) if m0 != 0 else 0x7FFFFFFF
            c1 = ((cost_in[p1] + 1) & 0xFFFFFFFF) if m1 != 0 else 0x7FFFFFFF
            best_c = c1 if c1 < c0 else c0
            if v_self == 0 and (m0 != 0 or m1 != 0):
                exp_cost[i] = best_c
                exp_upd[i]  = 1

        params = [p0_addr, p1_addr, mask_addr, upd_addr, vis_addr, cost_addr, n]
        writes = [
            (p0_addr, in_p0),
            (p1_addr, in_p1),
            (mask_addr, mask_in),
            (upd_addr, upd_in),
            (vis_addr, vis_in),
            (cost_addr, cost_in),
        ]
        reads = [
            ("BFSPull_Cost", cost_addr, n, exp_cost),
            ("BFSPull_UpdatingMask", upd_addr, n, exp_upd),
        ]
        return param_base, params, writes, reads, [0]

    if kernel_name == "rodinia_bfs_parent_tree":
        # BFS with Shortest-Path Tree Predecessor tracking (`parent_out[e0] = i`)
        e0_addr   = 0x60001000
        mask_addr = 0x60001200
        upd_addr  = 0x60001400
        vis_addr  = 0x60001600
        cost_addr = 0x60001800
        par_addr  = 0x60001A00

        edge0     = [((i + 16) % n) for i in range(n)]
        mask_in   = [1 if (i < 16 or (32 <= i < 48)) else 0 for i in range(n)]
        upd_in    = [0 for _ in range(n)]
        vis_in    = [1 if (i < 16 or (32 <= i < 48)) else 0 for i in range(n)]
        cost_in   = [0 if i < 16 else (3 if 32 <= i < 48 else 0xFFFFFFFF) for i in range(n)]
        parent_in = [i if (i < 16 or (32 <= i < 48)) else 0xFFFFFFFF for i in range(n)]

        exp_mask = [0 for _ in range(n)]
        exp_upd  = list(upd_in)
        exp_cost = list(cost_in)
        exp_par  = list(parent_in)
        for i in range(n):
            m = mask_in[i]
            e0 = edge0[i]
            if m != 0 and vis_in[e0] == 0:
                exp_cost[e0] = (cost_in[i] + 1) & 0xFFFFFFFF
                exp_par[e0]  = i
                exp_upd[e0]  = 1

        params = [e0_addr, mask_addr, upd_addr, vis_addr, cost_addr, par_addr, n]
        writes = [
            (e0_addr, edge0),
            (mask_addr, mask_in),
            (upd_addr, upd_in),
            (vis_addr, vis_in),
            (cost_addr, cost_in),
            (par_addr, parent_in),
        ]
        reads = [
            ("BFSTree_Cost", cost_addr, n, exp_cost),
            ("BFSTree_Parent", par_addr, n, exp_par),
            ("BFSTree_UpdatingMask", upd_addr, n, exp_upd),
            ("BFSTree_MaskCleared", mask_addr, n, exp_mask),
        ]
        return param_base, params, writes, reads, [0]

    if kernel_name == "rodinia_bfs_weighted_relax":
        # Weighted BFS / Bellman-Ford SSSP edge relaxation:
        # if mask[i] != 0 and cost[i] + weight0[i] < cost[edge0[i]], relax cost[e0].
        e0_addr   = 0x60001000
        w0_addr   = 0x60001200
        mask_addr = 0x60001400
        upd_addr  = 0x60001600
        cost_addr = 0x60001800

        edge0   = [((i + 16) % n) for i in range(n)]
        weight0 = [(3 + (i * 5) % 17) for i in range(n)]
        mask_in = [1 if i < 16 else 0 for i in range(n)]
        upd_in  = [0 for _ in range(n)]
        cost_in = [
            (10 + i * 2) if i < 16 else ((35 + (i % 7) * 8) if i < 32 else 1000)
            for i in range(n)
        ]

        exp_mask = [0 for _ in range(n)]
        exp_upd  = list(upd_in)
        exp_cost = list(cost_in)
        for i in range(n):
            m = mask_in[i]
            e0 = edge0[i]
            cand = cost_in[i] + weight0[i]
            if m != 0 and cand < exp_cost[e0]:
                exp_cost[e0] = cand
                exp_upd[e0]  = 1

        params = [e0_addr, w0_addr, mask_addr, upd_addr, cost_addr, n]
        writes = [
            (e0_addr, edge0),
            (w0_addr, [w & 0xFFFFFFFF for w in weight0]),
            (mask_addr, mask_in),
            (upd_addr, upd_in),
            (cost_addr, [c & 0xFFFFFFFF for c in cost_in]),
        ]
        reads = [
            ("BFSSSP_Cost", cost_addr, n, [c & 0xFFFFFFFF for c in exp_cost]),
            ("BFSSSP_UpdatingMask", upd_addr, n, exp_upd),
            ("BFSSSP_MaskCleared", mask_addr, n, exp_mask),
        ]
        return param_base, params, writes, reads, [0]

    if kernel_name == "rodinia_srad_speckle":
        # Rodinia SRAD anisotropic speckle-reducing diffusion step
        jc_addr   = 0x60006000
        jn_addr   = 0x60006200
        js_addr   = 0x60006400
        jw_addr   = 0x60006600
        je_addr   = 0x60006800
        bias_addr = 0x60006A00
        out_addr  = 0x60006C00

        jc   = [1000 + (i * 17) % 120 for i in range(n)]
        jn   = [jc[i] + ((i * 7) % 29) - 14 for i in range(n)]
        js   = [jc[i] + ((i * 11) % 31) - 15 for i in range(n)]
        jw   = [jc[i] + ((i * 13) % 23) - 11 for i in range(n)]
        je   = [jc[i] + ((i * 19) % 27) - 13 for i in range(n)]
        bias = [((i * 5) % 17) - 8 for i in range(n)]
        exp = []
        for i in range(n):
            sum_ns = (jn[i] + js[i]) - (jc[i] << 1)
            sum_we = (jw[i] + je[i]) - (jc[i] << 1)
            w_div  = (sum_ns << 1) + sum_we + bias[i]
            exp.append((jc[i] + (w_div >> 3)) & 0xFFFFFFFF)

        params = [jc_addr, jn_addr, js_addr, jw_addr, je_addr, bias_addr, out_addr, n]
        writes = [
            (jc_addr,   [x & 0xFFFFFFFF for x in jc]),
            (jn_addr,   [x & 0xFFFFFFFF for x in jn]),
            (js_addr,   [x & 0xFFFFFFFF for x in js]),
            (jw_addr,   [x & 0xFFFFFFFF for x in jw]),
            (je_addr,   [x & 0xFFFFFFFF for x in je]),
            (bias_addr, [x & 0xFFFFFFFF for x in bias]),
        ]
        reads = [("SRAD_Out", out_addr, n, exp)]
        return param_base, params, writes, reads, [0]

    if kernel_name == "rodinia_backprop_weight_adjust":
        # Rodinia Backpropagation neural network weight update with momentum
        win_addr  = 0x60007000
        del_addr  = 0x60007200
        act_addr  = 0x60007400
        odw_addr  = 0x60007600
        wout_addr = 0x60007800
        ndw_addr  = 0x60007A00

        w_in   = [400 + i * 7 - (i % 5) * 19 for i in range(n)]
        delta  = [((i * 11) % 31) - 15 for i in range(n)]
        act    = [((i * 7) % 19) + 2 for i in range(n)]
        old_dw = [((i * 13) % 25) - 12 for i in range(n)]
        exp_w  = []
        exp_dw = []
        for i in range(n):
            grad_step = ((delta[i] << 2) + act[i]) >> 1
            mom_step  = old_dw[i] >> 1
            new_dw    = grad_step + mom_step
            exp_w.append((w_in[i] + new_dw) & 0xFFFFFFFF)
            exp_dw.append(new_dw & 0xFFFFFFFF)

        params = [win_addr, del_addr, act_addr, odw_addr, wout_addr, ndw_addr, n]
        writes = [
            (win_addr, [x & 0xFFFFFFFF for x in w_in]),
            (del_addr, [x & 0xFFFFFFFF for x in delta]),
            (act_addr, [x & 0xFFFFFFFF for x in act]),
            (odw_addr, [x & 0xFFFFFFFF for x in old_dw]),
        ]
        reads = [
            ("Backprop_WeightOut", wout_addr, n, exp_w),
            ("Backprop_DeltaWOut", ndw_addr, n, exp_dw),
        ]
        return param_base, params, writes, reads, [0]

    if kernel_name == "rodinia_kmeans_assign_2d":
        # Rodinia K-Means 2D L1 nearest centroid assignment
        px_addr   = 0x60008000
        py_addr   = 0x60008200
        cid_addr  = 0x60008400
        dist_addr = 0x60008600
        c0x, c0y  = 25, 30
        c1x, c1y  = 85, 70

        px = [10 + (i * 17) % 100 for i in range(n)]
        py = [15 + (i * 23) % 90 for i in range(n)]
        exp_cid  = []
        exp_dist = []
        for i in range(n):
            d0 = abs(px[i] - c0x) + abs(py[i] - c0y)
            d1 = abs(px[i] - c1x) + abs(py[i] - c1y)
            exp_cid.append(1 if d1 < d0 else 0)
            exp_dist.append((d1 if d1 < d0 else d0) & 0xFFFFFFFF)

        params = [
            px_addr, py_addr, cid_addr, dist_addr,
            c0x & 0xFFFFFFFF, c0y & 0xFFFFFFFF, c1x & 0xFFFFFFFF, c1y & 0xFFFFFFFF, n,
        ]
        writes = [
            (px_addr, [x & 0xFFFFFFFF for x in px]),
            (py_addr, [x & 0xFFFFFFFF for x in py]),
        ]
        reads = [
            ("KMeans_ClusterID", cid_addr, n, exp_cid),
            ("KMeans_MinDist", dist_addr, n, exp_dist),
        ]
        return param_base, params, writes, reads, [0]

    if kernel_name == "rodinia_knn_distance_l1":
        # Rodinia k-NN 3D Manhattan distance calculation
        rx_addr   = 0x60009000
        ry_addr   = 0x60009200
        rz_addr   = 0x60009400
        dist_addr = 0x60009600
        qx, qy, qz = 50, -20, 35

        rx = [((i * 19) % 120) - 30 for i in range(n)]
        ry = [((i * 23) % 110) - 55 for i in range(n)]
        rz = [((i * 31) % 100) - 20 for i in range(n)]
        exp = [
            ((abs(rx[i] - qx) + abs(ry[i] - qy) + abs(rz[i] - qz)) & 0xFFFFFFFF)
            for i in range(n)
        ]

        params = [
            rx_addr, ry_addr, rz_addr, dist_addr,
            qx & 0xFFFFFFFF, qy & 0xFFFFFFFF, qz & 0xFFFFFFFF, n,
        ]
        writes = [
            (rx_addr, [x & 0xFFFFFFFF for x in rx]),
            (ry_addr, [x & 0xFFFFFFFF for x in ry]),
            (rz_addr, [x & 0xFFFFFFFF for x in rz]),
        ]
        reads = [("KNN_DistL1", dist_addr, n, exp)]
        return param_base, params, writes, reads, [0]

    if kernel_name == "rodinia_lud_perimeter_update":
        # Rodinia LUD (LU Decomposition) Schur complement update:
        # submat_out[i] = submat_in[i] - (5 * perim_row[i] + 3 * perim_col[i])
        sin_addr  = 0x6000A000
        prow_addr = 0x6000A200
        pcol_addr = 0x6000A400
        sout_addr = 0x6000A600

        sub_in = [800 + i * 11 for i in range(n)]
        prow   = [12 + (i % 13) * 4 for i in range(n)]
        pcol   = [9 + (i % 11) * 5 for i in range(n)]
        exp    = [((sub_in[i] - (5 * prow[i] + 3 * pcol[i])) & 0xFFFFFFFF) for i in range(n)]

        params = [sin_addr, prow_addr, pcol_addr, sout_addr, n]
        writes = [
            (sin_addr,  [x & 0xFFFFFFFF for x in sub_in]),
            (prow_addr, [x & 0xFFFFFFFF for x in prow]),
            (pcol_addr, [x & 0xFFFFFFFF for x in pcol]),
        ]
        reads = [("LUD_SubmatOut", sout_addr, n, exp)]
        return param_base, params, writes, reads, [0]

    if kernel_name == "rodinia_lavamd_pair_force":
        # Rodinia LavaMD short-range pair force accumulation with cutoff
        fin_addr  = 0x6000B000
        r2_addr   = 0x6000B200
        chg_addr  = 0x6000B400
        fout_addr = 0x6000B600
        cutoff_r2 = 60

        f_in   = [200 + i * 5 for i in range(n)]
        r2     = [20 + (i * 13) % 80 for i in range(n)]
        charge = [3 + (i % 7) * 2 for i in range(n)]
        exp = []
        for i in range(n):
            diff = cutoff_r2 - r2[i]
            raw_f = 3 * diff + (charge[i] << 2)
            act_f = raw_f if r2[i] < cutoff_r2 else 0
            exp.append((f_in[i] + act_f) & 0xFFFFFFFF)

        params = [fin_addr, r2_addr, chg_addr, fout_addr, cutoff_r2 & 0xFFFFFFFF, n]
        writes = [
            (fin_addr, [x & 0xFFFFFFFF for x in f_in]),
            (r2_addr,  [x & 0xFFFFFFFF for x in r2]),
            (chg_addr, [x & 0xFFFFFFFF for x in charge]),
        ]
        reads = [("LavaMD_ForceOut", fout_addr, n, exp)]
        return param_base, params, writes, reads, [0]

    # ── RV32IM + SW.COND + Sub-Word Benchmark Suite Workloads ────────────────
    rv_stride = max(0x200, ((n + 16) * 4 + 0xFF) & ~0xFF)

    if kernel_name == "rv32im_int32_gemv_row":
        # 4-tap dense integer matrix-vector dot-product with signed 16-bit alpha_s16
        a0_addr   = 0x60000400 + 0 * rv_stride
        x0_addr   = 0x60000400 + 1 * rv_stride
        a1_addr   = 0x60000400 + 2 * rv_stride
        x1_addr   = 0x60000400 + 3 * rv_stride
        a2_addr   = 0x60000400 + 4 * rv_stride
        x2_addr   = 0x60000400 + 5 * rv_stride
        a3_addr   = 0x60000400 + 6 * rv_stride
        x3_addr   = 0x60000400 + 7 * rv_stride
        bias_addr = 0x60000400 + 8 * rv_stride
        yout_addr = 0x60000400 + 9 * rv_stride
        alpha_s16 = -3

        a0   = [((i * 7) - 90) for i in range(n)]
        x0   = [((i % 13) - 6) for i in range(n)]
        a1   = [((i * 11) % 53) - 26 for i in range(n)]
        x1   = [((i * 5) % 17) - 8 for i in range(n)]
        a2   = [((i * 19) % 61) - 30 for i in range(n)]
        x2   = [((i * 3) % 19) - 9 for i in range(n)]
        a3   = [((i * 23) % 47) - 23 for i in range(n)]
        x3   = [((i * 9) % 21) - 10 for i in range(n)]
        bias = [(500 - i * 13) for i in range(n)]

        exp_y = []
        for i in range(n):
            dot = a0[i] * x0[i] + a1[i] * x1[i] + a2[i] * x2[i] + a3[i] * x3[i]
            res = dot * alpha_s16 + bias[i]
            exp_y.append(res & 0xFFFFFFFF)

        params = [
            a0_addr, x0_addr, a1_addr, x1_addr,
            a2_addr, x2_addr, a3_addr, x3_addr,
            bias_addr, yout_addr,
            alpha_s16 & 0xFFFF, n,
        ]
        writes = [
            (a0_addr,   [x & 0xFFFFFFFF for x in a0]),
            (x0_addr,   [x & 0xFFFFFFFF for x in x0]),
            (a1_addr,   [x & 0xFFFFFFFF for x in a1]),
            (x1_addr,   [x & 0xFFFFFFFF for x in x1]),
            (a2_addr,   [x & 0xFFFFFFFF for x in a2]),
            (x2_addr,   [x & 0xFFFFFFFF for x in x2]),
            (a3_addr,   [x & 0xFFFFFFFF for x in a3]),
            (x3_addr,   [x & 0xFFFFFFFF for x in x3]),
            (bias_addr, [x & 0xFFFFFFFF for x in bias]),
        ]
        reads = [("GEMV_YOut", yout_addr, n, exp_y)]
        thread_bases = list(range(0, n, 16))
        return param_base, params, writes, reads, thread_bases

    if kernel_name == "rv32im_euclidean_knn_3d":
        # True 3D Euclidean squared distance: dx*dx + dy*dy + dz*dz
        px_addr    = 0x60000400 + 0 * rv_stride
        py_addr    = 0x60000400 + 1 * rv_stride
        pz_addr    = 0x60000400 + 2 * rv_stride
        dist2_addr = 0x60000400 + 3 * rv_stride
        qx, qy, qz = 42, -17, 29

        px = [((i * 19) % 120) - 35 for i in range(n)]
        py = [((i * 23) % 110) - 55 for i in range(n)]
        pz = [((i * 31) % 100) - 25 for i in range(n)]
        exp_d2 = []
        for i in range(n):
            dx = px[i] - qx
            dy = py[i] - qy
            dz = pz[i] - qz
            exp_d2.append((dx * dx + dy * dy + dz * dz) & 0xFFFFFFFF)

        params = [
            px_addr, py_addr, pz_addr, dist2_addr,
            qx & 0xFFFFFFFF, qy & 0xFFFFFFFF, qz & 0xFFFFFFFF, n,
        ]
        writes = [
            (px_addr, [x & 0xFFFFFFFF for x in px]),
            (py_addr, [x & 0xFFFFFFFF for x in py]),
            (pz_addr, [x & 0xFFFFFFFF for x in pz]),
        ]
        reads = [("KNN3D_Dist2", dist2_addr, n, exp_d2)]
        thread_bases = list(range(0, n, 16))
        return param_base, params, writes, reads, thread_bases

    if kernel_name == "rv32im_hash_divrem_mix":
        # Signed & unsigned hardware DIV, DIVU, REM, REMU, and MUL
        in_s32_addr  = 0x60000400 + 0 * rv_stride
        div_s32_addr = 0x60000400 + 1 * rv_stride
        in_u32_addr  = 0x60000400 + 2 * rv_stride
        div_u32_addr = 0x60000400 + 3 * rv_stride
        sdiv_addr    = 0x60000400 + 4 * rv_stride
        srem_addr    = 0x60000400 + 5 * rv_stride
        udiv_addr    = 0x60000400 + 6 * rv_stride
        urem_addr    = 0x60000400 + 7 * rv_stride
        mix_addr     = 0x60000400 + 8 * rv_stride

        in_s32  = [((i * 37) - 1150) for i in range(n)]
        div_s32 = [((i % 11) + 3) * (-1 if (i & 1) else 1) for i in range(n)]
        in_u32  = [(100000 + i * 7919) & 0xFFFFFFFF for i in range(n)]
        div_u32 = [((i * 13) % 97) + 5 for i in range(n)]

        def c_sdiv(a: int, b: int) -> int:
            q = abs(a) // abs(b)
            return -q if ((a < 0) ^ (b < 0)) else q

        def c_srem(a: int, b: int) -> int:
            r = abs(a) % abs(b)
            return -r if a < 0 else r

        exp_sdiv = []
        exp_srem = []
        exp_udiv = []
        exp_urem = []
        exp_mix  = []
        for i in range(n):
            sv = in_s32[i]
            sd = div_s32[i]
            uv = in_u32[i]
            ud = div_u32[i]
            sq = c_sdiv(sv, sd)
            sr = c_srem(sv * 3, sd + 1)
            uq = (uv // ud) & 0xFFFFFFFF
            ur = ((uv * 5) % (ud + 3)) & 0xFFFFFFFF
            mix = ((((sq * sr) & 0xFFFFFFFF) ^ ((uq * ur) & 0xFFFFFFFF)) + ((uv * 2654435761) & 0xFFFFFFFF)) & 0xFFFFFFFF
            exp_sdiv.append(sq & 0xFFFFFFFF)
            exp_srem.append(sr & 0xFFFFFFFF)
            exp_udiv.append(uq)
            exp_urem.append(ur)
            exp_mix.append(mix)

        params = [
            in_s32_addr, div_s32_addr, in_u32_addr, div_u32_addr,
            sdiv_addr, srem_addr, udiv_addr, urem_addr, mix_addr, n,
        ]
        writes = [
            (in_s32_addr,  [x & 0xFFFFFFFF for x in in_s32]),
            (div_s32_addr, [x & 0xFFFFFFFF for x in div_s32]),
            (in_u32_addr,  in_u32),
            (div_u32_addr, div_u32),
        ]
        reads = [
            ("DivRem_SDiv", sdiv_addr, n, exp_sdiv),
            ("DivRem_SRem", srem_addr, n, exp_srem),
            ("DivRem_UDiv", udiv_addr, n, exp_udiv),
            ("DivRem_URem", urem_addr, n, exp_urem),
            ("DivRem_Mix",  mix_addr,  n, exp_mix),
        ]
        thread_bases = list(range(0, n, 16))
        return param_base, params, writes, reads, thread_bases

    if kernel_name == "rv32im_bfs_predicated_push":
        # Multi-edge BFS frontier expansion using predicated SW.COND stores.
        # Inactive nodes (i >= 16) have edges pointing to active targets (0..31);
        # because inactive stores are hardware no-ops via SW.COND, they never
        # overwrite or race with active threads!
        e0_addr   = 0x60001000 + 0 * rv_stride
        e1_addr   = 0x60001000 + 1 * rv_stride
        mask_addr = 0x60001000 + 2 * rv_stride
        upd_addr  = 0x60001000 + 3 * rv_stride
        vis_addr  = 0x60001000 + 4 * rv_stride
        cost_addr = 0x60001000 + 5 * rv_stride

        edge0 = [((i + 16) % n) for i in range(n)]
        edge1 = [((i + 32) % n) for i in range(n)]
        mask_in = [1 if i < 16 else 0 for i in range(n)]
        upd_in  = [0 for _ in range(n)]
        vis_in  = [1 if (i < 16 or (40 <= i < 48)) else 0 for i in range(n)]
        cost_in = [
            2 if i < 16 else (5 if 40 <= i < 48 else 0xFFFFFFFF)
            for i in range(n)
        ]

        exp_mask = [0 for _ in range(n)]
        exp_upd  = list(upd_in)
        exp_cost = list(cost_in)
        for i in range(n):
            if mask_in[i] != 0:
                c_next = (cost_in[i] + 1) & 0xFFFFFFFF
                for e in (edge0[i], edge1[i]):
                    if vis_in[e] == 0:
                        exp_cost[e] = c_next
                        exp_upd[e]  = 1

        params = [e0_addr, e1_addr, mask_addr, upd_addr, vis_addr, cost_addr, n]
        writes = [
            (e0_addr, edge0),
            (e1_addr, edge1),
            (mask_addr, mask_in),
            (upd_addr, upd_in),
            (vis_addr, vis_in),
            (cost_addr, cost_in),
        ]
        reads = [
            ("BFSPred_Cost", cost_addr, n, exp_cost),
            ("BFSPred_UpdatingMask", upd_addr, n, exp_upd),
            ("BFSPred_MaskCleared", mask_addr, n, exp_mask),
        ]
        thread_bases = list(range(0, n, 16))
        return param_base, params, writes, reads, thread_bases

    if kernel_name == "rv32im_subword_2d_conv_quant":
        # Exercises P7 sub-word global loads (`ld.global.u8`, `ld.global.s8`,
        # `ld.global.u16`, `ld.global.s16`), P7 2D indexing (`tid.y`, `ctaid.y`,
        # `ntid.y`), P2 `MUL`/`DIV`/`REM`, and P3 predicated `SW.COND` outliers.
        pix_addr   = 0x60000400 + 0 * rv_stride
        k0_addr    = 0x60000400 + 1 * rv_stride
        k1_addr    = 0x60000400 + 2 * rv_stride
        bias_addr  = 0x60000400 + 3 * rv_stride
        scale_addr = 0x60000400 + 4 * rv_stride
        out_addr   = 0x60000400 + 5 * rv_stride
        flag_addr  = 0x60000400 + 6 * rv_stride

        quant_div = -7
        outlier_thresh = 250

        pix_u8   = [((i * 29 + 17) & 0xFF) for i in range(n + 1)]
        k0_s8    = [(((i * 11) % 31) - 15) for i in range(n)]
        k1_s8    = [(((i * 7) % 25) - 12) for i in range(n)]
        bias_s16 = [(((i * 97) % 601) - 300) for i in range(n)]
        scale_u16 = [((i % 5) + 1) for i in range(n)]
        flag_init = [(0x55AA0000 | i) for i in range(n)]

        def c_sdiv(a: int, b: int) -> int:
            q = abs(a) // abs(b)
            return -q if ((a < 0) ^ (b < 0)) else q

        def c_srem(a: int, b: int) -> int:
            r = abs(a) % abs(b)
            return -r if a < 0 else r

        exp_out   = []
        exp_flags = list(flag_init)
        for i in range(n):
            p0 = pix_u8[i]
            p1 = pix_u8[i + 1]
            w0 = k0_s8[i]
            w1 = k1_s8[i]
            b  = bias_s16[i]
            sc = scale_u16[i]
            acc = (p0 * w0 + p1 * w1) * sc + b
            q = c_sdiv(acc, quant_div)
            r = c_srem(acc, quant_div)
            res = q * 16 + r
            exp_out.append(res & 0xFFFFFFFF)
            if q > outlier_thresh or q < -outlier_thresh:
                exp_flags[i] = ((q & 0xFFFFFFFF) ^ 0xA5A50000) & 0xFFFFFFFF

        params = [
            pix_addr, k0_addr, k1_addr, bias_addr, scale_addr,
            out_addr, flag_addr,
            quant_div & 0xFFFFFFFF, outlier_thresh & 0xFFFFFFFF, n,
        ]
        writes = [
            (pix_addr,   [x & 0xFF for x in pix_u8]),
            (k0_addr,    [x & 0xFF for x in k0_s8]),
            (k1_addr,    [x & 0xFF for x in k1_s8]),
            (bias_addr,  [x & 0xFFFF for x in bias_s16]),
            (scale_addr, [x & 0xFFFF for x in scale_u16]),
            (flag_addr,  flag_init),
        ]
        reads = [
            ("Subword2D_QuantOut", out_addr, n, exp_out),
            ("Subword2D_PredOutliers", flag_addr, n, exp_flags),
        ]
        thread_bases = list(range(0, n, 16))
        return param_base, params, writes, reads, thread_bases

    if kernel_name == "rv32im_mega_pipeline_stress":
        # 567-word (>2.2 KB) kernel exercising P1 (1024-word Program Store > 256 words)
        # + 12 unrolled stages of P2 (MUL, MULH, MULHU, DIV, DIVU, REM, REMU) + P3 (SW.COND)
        seed_u_addr = 0x60000400 + 0 * rv_stride
        seed_s_addr = 0x60000400 + 1 * rv_stride
        out_u_addr  = 0x60000400 + 2 * rv_stride
        out_s_addr  = 0x60000400 + 3 * rv_stride
        audit_addr  = 0x60000400 + 4 * rv_stride

        seed_u = [((0x12345678 + i * 0x9E3779B9) & 0xFFFFFFFF) for i in range(n)]
        seed_s = [((i * 53) - 1700) for i in range(n)]
        audit_init = [(0xCAFE0000 | i) for i in range(n)]

        stages = [
            (1,  2654435761, 1013904223, 97,  -13),
            (2,  1664525,    1013904223, 89,   17),
            (3,  22695477,   1,          83,  -19),
            (4,  1103515245, 12345,      79,   23),
            (5,  134775813,  1,          73,  -29),
            (6,  214013,     2531011,    71,   31),
            (7,  48271,      0,          67,  -37),
            (8,  69069,      1,          61,   41),
            (9,  16807,      0,          59,  -43),
            (10, 2891336453, 747796405,  53,   47),
            (11, 32310901,   1729,       47,  -53),
            (12, 747796405,  2891336453, 43,   59),
        ]

        def to_s32(val: int) -> int:
            v = val & 0xFFFFFFFF
            return v - 0x100000000 if (v & 0x80000000) else v

        def c_sdiv(a: int, b: int) -> int:
            q = abs(a) // abs(b)
            return -q if ((a < 0) ^ (b < 0)) else q

        def c_srem(a: int, b: int) -> int:
            r = abs(a) % abs(b)
            return -r if a < 0 else r

        exp_u = []
        exp_s = []
        exp_audit = list(audit_init)

        for tid in range(n):
            u_acc = seed_u[tid] & 0xFFFFFFFF
            s_acc = to_s32(seed_s[tid])
            for step, c_mul, c_add, c_mod, c_sdiv_const in stages:
                u_acc = ((u_acc * c_mul) + c_add + tid) & 0xFFFFFFFF
                u_q = (u_acc // c_mod) & 0xFFFFFFFF
                u_r = (u_acc % c_mod) & 0xFFFFFFFF
                u_acc = (((u_q * 31 + u_r * 17) & 0xFFFFFFFF) ^ (u_acc >> 3)) & 0xFFFFFFFF
                s_acc = to_s32(s_acc * (step + 3) - u_r)
                s_q = to_s32(c_sdiv(s_acc, c_sdiv_const))
                s_r = to_s32(c_srem(s_acc, c_sdiv_const))
                s_acc = to_s32(s_q * 7 + s_r * 13 + (u_q & 0xFF))

            exp_u.append(u_acc & 0xFFFFFFFF)
            exp_s.append(s_acc & 0xFFFFFFFF)
            if ((u_acc + (s_acc & 0xFFFFFFFF)) & 1) != 0:
                exp_audit[tid] = (u_acc ^ (s_acc & 0xFFFFFFFF)) & 0xFFFFFFFF

        params = [seed_u_addr, seed_s_addr, out_u_addr, out_s_addr, audit_addr, n]
        writes = [
            (seed_u_addr, seed_u),
            (seed_s_addr, [x & 0xFFFFFFFF for x in seed_s]),
            (audit_addr,  audit_init),
        ]
        reads = [
            ("Mega_OutU32", out_u_addr, n, exp_u),
            ("Mega_OutS32", out_s_addr, n, exp_s),
            ("Mega_PredAudit", audit_addr, n, exp_audit),
        ]
        thread_bases = list(range(0, n, 16))
        return param_base, params, writes, reads, thread_bases

    raise ValueError(f"No built-in demo workload generator for kernel {kernel_name!r}")


def execute_on_kria(
    spec_path: Path,
    kria_host: str,
    ssh_jump: Optional[str],
    sudo_password: str,
    timeout_ms: int = 500,
    poll_budget: int = 100000,
    stage_runner: bool = True,
) -> Dict[str, object]:
    if not AARCH64_RUNNER.exists():
        subprocess.run([str(BUILD_RUNNER_SCRIPT)], check=True)

    ssh_base = ["ssh", "-o", "BatchMode=yes", "-o", "ConnectTimeout=10"]
    scp_base = ["scp", "-o", "BatchMode=yes", "-o", "ConnectTimeout=10"]
    if ssh_jump:
        ssh_base.extend(["-J", ssh_jump])
        scp_base.extend(["-J", ssh_jump])

    remote_dir = "/tmp/cuda_fpga_run"
    remote_runner = f"{remote_dir}/modular_cuda_launch_aarch64"
    remote_spec = f"{remote_dir}/{spec_path.name}"

    subprocess.run(ssh_base + [kria_host, f"mkdir -p {remote_dir}"], check=True)
    if stage_runner:
        subprocess.run(scp_base + [str(AARCH64_RUNNER), f"{kria_host}:{remote_runner}"], check=True)
        subprocess.run(ssh_base + [kria_host, f"chmod +x {remote_runner}"], check=True)
    subprocess.run(scp_base + [str(spec_path), f"{kria_host}:{remote_spec}"], check=True)

    remote_py = (
        "import os, subprocess, sys; "
        "c_fd = os.open('/dev/uio4', os.O_RDWR | os.O_SYNC); "
        "d_fd = os.open('/dev/mem', os.O_RDWR | os.O_SYNC); "
        f"r = subprocess.run(['{remote_runner}', '--control-fd', str(c_fd), "
        f"'--ddr-fd', str(d_fd), '--timeout-ms', '{timeout_ms}', "
        f"'--poll-budget', '{poll_budget}', '--spec', '{remote_spec}'], "
        "pass_fds=(c_fd, d_fd), stdout=subprocess.PIPE, stderr=subprocess.PIPE, text=True); "
        "sys.stdout.write(r.stdout); sys.stderr.write(r.stderr); sys.exit(r.returncode)"
    )
    remote_cmd = (
        f"echo {sudo_password} | sudo -S -p '' busybox devmem 0xfd615000 32 0x00000A00 && "
        f"echo {sudo_password} | sudo -S -p '' python3 -I -c \"{remote_py}\""
    )
    res = subprocess.run(
        ssh_base + [kria_host, remote_cmd],
        check=True,
        stdout=subprocess.PIPE,
        stderr=subprocess.PIPE,
        text=True,
    )
    return json.loads(res.stdout)


ALL_RODINIA_KERNELS: Tuple[str, ...] = (
    "rodinia_bfs_step",
    "rodinia_bfs_mask_update",
    "rodinia_bfs_push_2edge",
    "rodinia_bfs_pull_2parent",
    "rodinia_bfs_parent_tree",
    "rodinia_bfs_weighted_relax",
    "rodinia_hotspot_1d",
    "rodinia_nw_anti_diagonal",
    "rodinia_gaussian_fan2",
    "rodinia_pathfinder_dynprog",
    "rodinia_srad_speckle",
    "rodinia_backprop_weight_adjust",
    "rodinia_kmeans_assign_2d",
    "rodinia_knn_distance_l1",
    "rodinia_lud_perimeter_update",
    "rodinia_lavamd_pair_force",
)

RV32IM_KERNEL_NAMES: Tuple[str, ...] = (
    "rv32im_int32_gemv_row",
    "rv32im_euclidean_knn_3d",
    "rv32im_hash_divrem_mix",
    "rv32im_bfs_predicated_push",
    "rv32im_subword_2d_conv_quant",
    "rv32im_mega_pipeline_stress",
)


def generate_predicated_cross_lane_bfs_graph(topology: str, n: int = 64) -> Dict[str, object]:
    """Generate a 64-node graph topology with CROSS-LANE and CROSS-CU edges (`target % 16 != i % 16`).
    Unlike legacy branchless RMW (`rodinia_bfs_push_2edge`), which requires `target % 16 == i % 16`
    to prevent inactive threads from racing with active threads via read-modify-write,
    `rv32im_bfs_predicated_push` uses hardware `SW.COND` (`0x2B`) so inactive edges are true
    hardware no-ops (`mem_req_valid = 0`) and never overwrite or race with active threads!
    """
    if topology == "cross_lane_ring_shift":
        # 4 roots (0, 16, 32, 48) advancing by +1 and +5 across lane/CU boundaries each hop
        roots = [0, 16, 32, 48]
        edge0 = [((i + 1) % n) for i in range(n)]
        edge1 = [((i + 5) % n) for i in range(n)]
        description = "Cross-lane ring +5 chord shift (`+1` and `+5` modulo 64 across all 4 CUs)"
    elif topology == "cross_cu_butterfly_perm":
        # 4 roots (0, 1, 2, 3) crossing CU boundaries via XOR butterfly and +17 prime stride
        roots = [0, 1, 2, 3]
        edge0 = [((i ^ 13) % n) for i in range(n)]
        edge1 = [((i + 17) % n) for i in range(n)]
        description = "Cross-CU XOR-13 butterfly + prime-17 stride permutation"
    elif topology == "non_partitioned_mesh_2d":
        # 8x8 mesh with horizontal (+1) and diagonal (+9) edges crossing lane boundaries
        roots = [0, 8, 16, 24, 32, 40, 48, 56]
        edge0 = [((i + 1) % n) for i in range(n)]
        edge1 = [((i + 9) % n) for i in range(n)]
        description = "8x8 non-partitioned mesh (`+1` horizontal and `+9` diagonal cross-lane wavefront)"
    elif topology == "scrambled_expander_digraph":
        # Pseudo-random expander with prime strides (+7 and +19) from 2 seed nodes
        roots = [0, 31]
        edge0 = [((i * 3 + 7) % n) for i in range(n)]
        edge1 = [((i + 19) % n) for i in range(n)]
        description = "Scrambled affine expander (`(3*i + 7) % 64` and `(i + 19) % 64` from 2 seeds)"
    else:
        raise ValueError(f"Unknown predicated cross-lane BFS topology: {topology!r}")

    return {
        "topology": topology,
        "description": description,
        "n_nodes": n,
        "roots": roots,
        "edge0": edge0,
        "edge1": edge1,
    }


def generate_bfs_topology_graph(topology: str, n: int = 64) -> Dict[str, object]:
    """Generate a 64-node graph topology for multi-level alternating Kernel1/Kernel2 BFS.
    All outgoing edges preserve CU lane partition (`target % 16 == i % 16`) so that
    branchless read-modify-writes across the 4 independent CUs never race on the same
    DDR address when CUs execute at different loop iterations.
    """
    if topology == "layered_pipeline_4level":
        # 4 levels of 16 nodes each: level 0 (0..15) -> level 1 (16..31) -> level 2 (32..47) -> level 3 (48..63)
        roots = list(range(0, 16))
        edge0 = [((i + 16) % n) for i in range(n)]
        edge1 = [(i % 16) for i in range(n)]
        description = "4-level 16-wide layered DAG (16 roots -> 16 -> 16 -> 16, 4 BFS hops)"
    elif topology == "binary_tree_fanout":
        # 8 roots (0..7) expanding via +16 and +32 in hop 0 (24 nodes), then +16 in hop 1 (16 nodes), then +16 in hop 2 (8 nodes)
        roots = list(range(0, 8))
        edge0 = [((i + 16) if (i + 16) < n else i) for i in range(n)]
        edge1 = [((i + 32) if i < 8 else i) for i in range(n)]
        description = "8-root multi-branch tree expanding (8 -> 16 -> 16 -> 8, 4 BFS hops)"
    elif topology == "diamond_shortcuts_dag":
        # Diamond DAG with back-edges to already-visited roots and multi-hop forward edges
        roots = [0, 2, 4, 6, 8, 10, 12, 14]
        edge0 = [((i + 16) % n) for i in range(n)]
        edge1 = [((i + 32) % n) if (i % 4 == 0) else (i % 16) for i in range(n)]
        description = "Diamond DAG with +32 shortcut chords and back-edges (8 even roots, 4 BFS hops)"
    elif topology == "grid_2d_8x8_wavefront":
        # 8x8 2D cylinder/torus wavefront starting from odd + first-quadrant roots
        roots = [0, 1, 2, 3, 16, 17, 18, 19]
        edge0 = [((i + 16) % n) for i in range(n)]
        edge1 = [((i + 48) % n) for i in range(n)]
        description = "8x8 bidirectional torus wavefront (+16 forward and +48 reverse wrap, 3 BFS hops)"
    else:
        raise ValueError(f"Unknown BFS topology: {topology!r}")

    return {
        "topology": topology,
        "description": description,
        "n_nodes": n,
        "roots": roots,
        "edge0": edge0,
        "edge1": edge1,
    }


def run_bfs_multilevel_campaign(
    out_dir: Path,
    target: str,
    kria_host: str,
    ssh_jump: Optional[str],
    sudo_password: str,
    staged_runner: bool = False,
) -> Dict[str, object]:
    """Run full iterative multi-hop Rodinia BFS (`rodinia_bfs_push_2edge` + `rodinia_bfs_mask_update`)
    across 4 distinct graph topologies until frontier convergence (`sum(mask) == 0`).
    """
    cu_path = ROOT / "cuda_demo" / "rodinia_kernels.cu"
    k1_comp = cuda_compiler.compile_cuda_or_ptx_to_rv32(cu_path, out_dir, kernel_name="rodinia_bfs_push_2edge")
    k2_comp = cuda_compiler.compile_cuda_or_ptx_to_rv32(cu_path, out_dir, kernel_name="rodinia_bfs_mask_update")
    k1_words = k1_comp["words_u32"]
    k2_words = k2_comp["words_u32"]

    topologies = [
        "layered_pipeline_4level",
        "binary_tree_fanout",
        "diamond_shortcuts_dag",
        "grid_2d_8x8_wavefront",
    ]

    param_base = 0x60000300
    e0_addr    = 0x60001000
    e1_addr    = 0x60001200
    mask_addr  = 0x60001400
    upd_addr   = 0x60001600
    vis_addr   = 0x60001800
    cost_addr  = 0x60001A00

    campaign_reports = []
    total_kria_launches = 0
    total_kria_retired  = 0
    total_kria_polls    = 0
    total_verified_words = 0

    for topo_name in topologies:
        g = generate_bfs_topology_graph(topo_name, n=64)
        n = g["n_nodes"]
        edge0 = g["edge0"]
        edge1 = g["edge1"]
        roots = set(g["roots"])

        mask    = [1 if i in roots else 0 for i in range(n)]
        upd     = [0 for _ in range(n)]
        visited = [1 if i in roots else 0 for i in range(n)]
        cost    = [0 if i in roots else 0xFFFFFFFF for i in range(n)]

        level_history = []
        hop = 0
        while any(m != 0 for m in mask) and hop < 8:
            active_frontier = sum(1 for m in mask if m != 0)
            # Golden reference for Kernel 1 (Push 2 edges)
            exp_mask_k1 = [0 for _ in range(n)]
            exp_upd_k1  = list(upd)
            exp_cost_k1 = list(cost)
            for i in range(n):
                if mask[i] != 0:
                    c_next = (cost[i] + 1) & 0xFFFFFFFF
                    for e in (edge0[i], edge1[i]):
                        if visited[e] == 0:
                            exp_cost_k1[e] = c_next
                            exp_upd_k1[e]  = 1

            k1_params = [e0_addr, e1_addr, mask_addr, upd_addr, vis_addr, cost_addr, n]
            k1_writes = [
                (e0_addr, edge0),
                (e1_addr, edge1),
                (mask_addr, mask),
                (upd_addr, upd),
                (vis_addr, visited),
                (cost_addr, cost),
            ]
            k1_reads = [
                ("BFS_K1_Cost", cost_addr, n, exp_cost_k1),
                ("BFS_K1_Upd", upd_addr, n, exp_upd_k1),
                ("BFS_K1_Mask", mask_addr, n, exp_mask_k1),
            ]
            k1_spec = out_dir / f"bfs_{topo_name}_hop{hop}_k1.spec"
            write_spec_file(k1_spec, f"rodinia_bfs_push_2edge_{topo_name}_hop{hop}", k1_words, param_base, k1_params, k1_writes, k1_reads, [0])

            # Golden reference for Kernel 2 (Frontier Commit)
            exp_mask_k2 = [1 if u != 0 else 0 for u in exp_upd_k1]
            exp_vis_k2  = [1 if u != 0 else v for u, v in zip(exp_upd_k1, visited)]
            exp_upd_k2  = [0 for _ in range(n)]

            k2_params = [mask_addr, upd_addr, vis_addr, n]
            k2_writes = [
                (mask_addr, exp_mask_k1),
                (upd_addr, exp_upd_k1),
                (vis_addr, visited),
            ]
            k2_reads = [
                ("BFS_K2_Mask", mask_addr, n, exp_mask_k2),
                ("BFS_K2_Vis", vis_addr, n, exp_vis_k2),
                ("BFS_K2_Upd", upd_addr, n, exp_upd_k2),
            ]
            k2_spec = out_dir / f"bfs_{topo_name}_hop{hop}_k2.spec"
            write_spec_file(k2_spec, f"rodinia_bfs_mask_update_{topo_name}_hop{hop}", k2_words, param_base, k2_params, k2_writes, k2_reads, [0])

            hop_record: Dict[str, object] = {
                "hop": hop,
                "active_frontier_in": active_frontier,
                "newly_discovered": sum(exp_mask_k2),
            }

            if target in ("sim", "both"):
                s1 = run_4cu_rv32_simulator(k1_words, param_base, k1_params, k1_writes, k1_reads, [0])
                s2 = run_4cu_rv32_simulator(k2_words, param_base, k2_params, k2_writes, k2_reads, [0])
                if s1["result"] != "PASS" or s2["result"] != "PASS":
                    raise RuntimeError(f"BFS simulator failed on {topo_name} hop {hop}")
                hop_record["sim_retired"] = s1["total_retired_all_blocks"] + s2["total_retired_all_blocks"]

            if target in ("kria", "both"):
                kr1 = execute_on_kria(k1_spec, kria_host, ssh_jump, sudo_password, stage_runner=not staged_runner)
                staged_runner = True
                kr2 = execute_on_kria(k2_spec, kria_host, ssh_jump, sudo_password, stage_runner=False)
                if kr1["result"] != "PASS" or kr2["result"] != "PASS":
                    raise RuntimeError(f"BFS Kria KV260 failed on {topo_name} hop {hop}")
                hop_kria_ret = kr1["total_retired_all_blocks"] + kr2["total_retired_all_blocks"]
                hop_kria_pol = kr1["total_polls_all_blocks"] + kr2["total_polls_all_blocks"]
                hop_record["kria_retired"] = hop_kria_ret
                hop_record["kria_polls"]   = hop_kria_pol
                total_kria_launches += 2
                total_kria_retired  += hop_kria_ret
                total_kria_polls    += hop_kria_pol

            total_verified_words += 6 * n
            # Advance BFS state to next hop using verified output
            cost    = exp_cost_k1
            mask    = exp_mask_k2
            visited = exp_vis_k2
            upd     = exp_upd_k2
            level_history.append(hop_record)
            hop += 1

        campaign_reports.append({
            "topology": topo_name,
            "description": g["description"],
            "n_nodes": n,
            "bfs_levels_executed": len(level_history),
            "kernel_launches": len(level_history) * 2,
            "total_nodes_visited": sum(visited),
            "final_cost_histogram": {
                str(d): sum(1 for c in cost if c == d)
                for d in sorted(set(c for c in cost if c != 0xFFFFFFFF))
            },
            "levels": level_history,
            "result": "PASS",
        })

    return {
        "campaign": "RODINIA_BFS_MULTILEVEL_CONVERGENCE_STRESS",
        "target": target,
        "topologies_tested": len(campaign_reports),
        "total_kria_kernel_launches": total_kria_launches,
        "total_kria_retired_instructions": total_kria_retired,
        "total_kria_polls": total_kria_polls,
        "total_verified_ddr_words": total_verified_words,
        "all_passed": True,
        "topologies": campaign_reports,
    }


def run_rv32im_predicated_bfs_stress_campaign(
    out_dir: Path,
    target: str,
    kria_host: str,
    ssh_jump: Optional[str],
    sudo_password: str,
    staged_runner: bool = False,
) -> Dict[str, object]:
    """Execute multi-hop iterative BFS using `rv32im_bfs_predicated_push` (`SW.COND` `0x2B`)
    and `rodinia_bfs_mask_update` across 4 NON-PARTITIONED cross-lane/cross-CU graph topologies
    (`target % 16 != i % 16`), proving that hardware predicated lane stores eliminate
    cross-lane read-modify-write races across all 4 CUs and multiple 16-thread blocks!
    """
    rv32im_cu = ROOT / "cuda_demo" / "rv32im_kernels.cu"
    rodinia_cu = ROOT / "cuda_demo" / "rodinia_kernels.cu"

    k1_comp = cuda_compiler.compile_cuda_or_ptx_to_rv32(rv32im_cu, out_dir, kernel_name="rv32im_bfs_predicated_push", march="rv32im")
    k2_comp = cuda_compiler.compile_cuda_or_ptx_to_rv32(rodinia_cu, out_dir, kernel_name="rodinia_bfs_mask_update", march="rv32i")
    k1_words = k1_comp["words_u32"]
    k2_words = k2_comp["words_u32"]

    param_base = 0x60000300
    e0_addr   = 0x60001000
    e1_addr   = 0x60001200
    mask_addr = 0x60001400
    upd_addr  = 0x60001600
    vis_addr  = 0x60001800
    cost_addr = 0x60001A00

    topologies = [
        "cross_lane_ring_shift",
        "cross_cu_butterfly_perm",
        "non_partitioned_mesh_2d",
        "scrambled_expander_digraph",
    ]

    campaign_reports = []
    total_kria_launches = 0
    total_kria_retired  = 0
    total_kria_polls    = 0
    total_verified_words = 0

    for topo_name in topologies:
        g = generate_predicated_cross_lane_bfs_graph(topo_name, n=64)
        n = g["n_nodes"]
        edge0 = g["edge0"]
        edge1 = g["edge1"]
        roots = set(g["roots"])

        mask    = [1 if i in roots else 0 for i in range(n)]
        upd     = [0 for _ in range(n)]
        visited = [1 if i in roots else 0 for i in range(n)]
        cost    = [0 if i in roots else 0xFFFFFFFF for i in range(n)]

        level_history = []
        hop = 0
        thread_bases_k1 = list(range(0, n, 16))
        while any(m != 0 for m in mask) and hop < 10:
            active_frontier = sum(1 for m in mask if m != 0)
            exp_mask_k1 = [0 for _ in range(n)]
            exp_upd_k1  = list(upd)
            exp_cost_k1 = list(cost)
            for i in range(n):
                if mask[i] != 0:
                    c_next = (cost[i] + 1) & 0xFFFFFFFF
                    for e in (edge0[i], edge1[i]):
                        if visited[e] == 0:
                            exp_cost_k1[e] = c_next
                            exp_upd_k1[e]  = 1

            k1_params = [e0_addr, e1_addr, mask_addr, upd_addr, vis_addr, cost_addr, n]
            k1_writes = [
                (e0_addr, edge0),
                (e1_addr, edge1),
                (mask_addr, mask),
                (upd_addr, upd),
                (vis_addr, visited),
                (cost_addr, cost),
            ]
            k1_reads = [
                ("PredBFS_K1_Cost", cost_addr, n, exp_cost_k1),
                ("PredBFS_K1_Upd", upd_addr, n, exp_upd_k1),
                ("PredBFS_K1_Mask", mask_addr, n, exp_mask_k1),
            ]
            k1_spec = out_dir / f"pred_bfs_{topo_name}_hop{hop}_k1.spec"
            write_spec_file(k1_spec, f"rv32im_bfs_predicated_push_{topo_name}_hop{hop}", k1_words, param_base, k1_params, k1_writes, k1_reads, thread_bases_k1)

            exp_mask_k2 = [1 if u != 0 else 0 for u in exp_upd_k1]
            exp_vis_k2  = [1 if u != 0 else v for u, v in zip(exp_upd_k1, visited)]
            exp_upd_k2  = [0 for _ in range(n)]

            k2_params = [mask_addr, upd_addr, vis_addr, n]
            k2_writes = [
                (mask_addr, exp_mask_k1),
                (upd_addr, exp_upd_k1),
                (vis_addr, visited),
            ]
            k2_reads = [
                ("PredBFS_K2_Mask", mask_addr, n, exp_mask_k2),
                ("PredBFS_K2_Vis", vis_addr, n, exp_vis_k2),
                ("PredBFS_K2_Upd", upd_addr, n, exp_upd_k2),
            ]
            k2_spec = out_dir / f"pred_bfs_{topo_name}_hop{hop}_k2.spec"
            write_spec_file(k2_spec, f"rodinia_bfs_mask_update_{topo_name}_hop{hop}", k2_words, param_base, k2_params, k2_writes, k2_reads, [0])

            hop_record: Dict[str, object] = {
                "hop": hop,
                "active_frontier_in": active_frontier,
                "newly_discovered": sum(exp_mask_k2),
            }

            if target in ("sim", "both"):
                s1 = run_4cu_rv32_simulator(k1_words, param_base, k1_params, k1_writes, k1_reads, thread_bases_k1)
                s2 = run_4cu_rv32_simulator(k2_words, param_base, k2_params, k2_writes, k2_reads, [0])
                if s1["result"] != "PASS" or s2["result"] != "PASS":
                    raise RuntimeError(f"Predicated BFS simulator failed on {topo_name} hop {hop}")
                hop_record["sim_retired"] = s1["total_retired_all_blocks"] + s2["total_retired_all_blocks"]

            if target in ("kria", "both"):
                kr1 = execute_on_kria(k1_spec, kria_host, ssh_jump, sudo_password, stage_runner=not staged_runner)
                staged_runner = True
                kr2 = execute_on_kria(k2_spec, kria_host, ssh_jump, sudo_password, stage_runner=False)
                if kr1["result"] != "PASS" or kr2["result"] != "PASS":
                    raise RuntimeError(f"Predicated BFS Kria KV260 failed on {topo_name} hop {hop}")
                hop_kria_ret = kr1["total_retired_all_blocks"] + kr2["total_retired_all_blocks"]
                hop_kria_pol = kr1["total_polls_all_blocks"] + kr2["total_polls_all_blocks"]
                hop_record["kria_retired"] = hop_kria_ret
                hop_record["kria_polls"]   = hop_kria_pol
                total_kria_launches += len(thread_bases_k1) + 1
                total_kria_retired  += hop_kria_ret
                total_kria_polls    += hop_kria_pol

            total_verified_words += 6 * n
            cost    = exp_cost_k1
            mask    = exp_mask_k2
            visited = exp_vis_k2
            upd     = exp_upd_k2
            level_history.append(hop_record)
            hop += 1

        campaign_reports.append({
            "topology": topo_name,
            "description": g["description"],
            "n_nodes": n,
            "bfs_levels_executed": len(level_history),
            "block_launches": len(level_history) * (len(thread_bases_k1) + 1),
            "total_nodes_visited": sum(visited),
            "final_cost_histogram": {
                str(d): sum(1 for c in cost if c == d)
                for d in sorted(set(c for c in cost if c != 0xFFFFFFFF))
            },
            "levels": level_history,
            "result": "PASS",
        })

    return {
        "campaign": "RV32IM_PREDICATED_SW_COND_CROSS_LANE_BFS_STRESS",
        "target": target,
        "topologies_tested": len(campaign_reports),
        "total_kria_block_launches": total_kria_launches,
        "total_kria_retired_instructions": total_kria_retired,
        "total_kria_polls": total_kria_polls,
        "total_verified_ddr_words": total_verified_words,
        "all_passed": True,
        "topologies": campaign_reports,
    }


def main(argv: Optional[Sequence[str]] = None) -> int:
    parser = argparse.ArgumentParser(description="Compile CUDA (.cu) on host and execute on 4-CU FPGA / Simulator")
    parser.add_argument("input", type=Path, nargs="?", default=ROOT / "cuda_demo" / "gpgpu_kernels.cu", help="Input .cu or .ptx file")
    parser.add_argument("--kernel", type=str, default="vector_add", help="Kernel name to compile and execute")
    parser.add_argument("--all-demos", action="store_true", help="Compile and execute all 4 demo kernels in cuda_demo/gpgpu_kernels.cu")
    parser.add_argument("--all-rodinia", action="store_true", help="Compile and execute all 16 Rodinia benchmark kernels in cuda_demo/rodinia_kernels.cu")
    parser.add_argument("--all-rv32im", action="store_true", help="Compile and execute all 6 RV32IM + SW.COND + Sub-Word benchmark kernels in cuda_demo/rv32im_kernels.cu")
    parser.add_argument("--march", choices=("rv32i", "rv32im"), default="rv32i", help="Target RISC-V ISA (rv32i or rv32im; auto-selects rv32im with --all-rv32im)")
    parser.add_argument("--bfs-campaign", action="store_true", help="Run multi-hop iterative BFS convergence campaign across 4 graph topologies")
    parser.add_argument("--rv32im-stress-campaign", action="store_true", help="Run multi-hop predicated SW.COND cross-lane BFS stress campaign across 4 non-partitioned graph topologies")
    parser.add_argument("--target", choices=("sim", "kria", "both"), default="sim", help="Execution backend (sim, kria, or both)")
    parser.add_argument("--n", type=int, default=64, help="Number of elements for demo workload (default: 64)")
    parser.add_argument("--kria-host", type=str, default="ubuntu@192.168.0.84", help="Kria KV260 SSH target")
    parser.add_argument("--ssh-jump", type=str, default="ecaslab-bastion", help="SSH ProxyJump host (empty string for direct)")
    parser.add_argument("--sudo-password", type=str, default="petalinux", help="Kria sudo password")
    parser.add_argument("-o", "--out-dir", type=Path, default=DEFAULT_OUT_DIR, help="Output artifact directory")
    args = parser.parse_args(argv)

    args.out_dir.mkdir(parents=True, exist_ok=True)
    if args.bfs_campaign and not args.all_rodinia and not args.all_demos and not args.all_rv32im:
        campaign_res = run_bfs_multilevel_campaign(
            out_dir=args.out_dir,
            target=args.target,
            kria_host=args.kria_host,
            ssh_jump=args.ssh_jump if args.ssh_jump else None,
            sudo_password=args.sudo_password,
            staged_runner=False,
        )
        print(json.dumps(campaign_res, indent=2))
        return 0
    if args.rv32im_stress_campaign and not args.all_rodinia and not args.all_demos and not args.all_rv32im:
        campaign_res = run_rv32im_predicated_bfs_stress_campaign(
            out_dir=args.out_dir,
            target=args.target,
            kria_host=args.kria_host,
            ssh_jump=args.ssh_jump if args.ssh_jump else None,
            sudo_password=args.sudo_password,
            staged_runner=False,
        )
        print(json.dumps(campaign_res, indent=2))
        return 0

    input_path = args.input
    if args.all_rodinia and input_path == (ROOT / "cuda_demo" / "gpgpu_kernels.cu"):
        input_path = ROOT / "cuda_demo" / "rodinia_kernels.cu"
    elif args.all_rv32im and input_path == (ROOT / "cuda_demo" / "gpgpu_kernels.cu"):
        input_path = ROOT / "cuda_demo" / "rv32im_kernels.cu"

    march = "rv32im" if args.all_rv32im else args.march

    if args.all_rodinia:
        kernels = list(ALL_RODINIA_KERNELS)
    elif args.all_rv32im:
        kernels = list(RV32IM_KERNEL_NAMES)
    elif args.all_demos:
        kernels = ["vector_add", "saxpy_grid_stride", "stencil_3tap_grid_stride", "xorshift32_grid_stride"]
    else:
        kernels = [args.kernel]

    summary_reports = []
    staged_runner = False

    for kname in kernels:
        k_march = "rv32im" if kname in RV32IM_KERNEL_NAMES else march
        compiled = cuda_compiler.compile_cuda_or_ptx_to_rv32(
            input_path=input_path,
            out_dir=args.out_dir,
            kernel_name=kname,
            march=k_march,
        )
        words = compiled["words_u32"]
        param_base, params, writes, reads, thread_bases = build_demo_workload(kname, n=args.n)
        spec_path = args.out_dir / f"{kname}.spec"
        write_spec_file(
            spec_path=spec_path,
            kernel_name=kname,
            program_words=words,
            param_base=param_base,
            param_words=params,
            writes=writes,
            reads=reads,
            thread_bases=thread_bases,
        )

        entry_report: Dict[str, object] = {
            "kernel_name": kname,
            "source_path": compiled["source_path"],
            "word_count": compiled["word_count"],
            "spec_path": str(spec_path),
            "thread_bases": thread_bases,
        }

        if args.target in ("sim", "both"):
            sim_res = run_4cu_rv32_simulator(
                program_words=words,
                param_base=param_base,
                param_words=params,
                writes=writes,
                reads=reads,
                thread_bases=thread_bases,
            )
            sim_verified_words = sum(rb["word_count"] for rb in sim_res["readbacks"])
            sim_mismatches = sum(rb["mismatch_count"] for rb in sim_res["readbacks"])
            entry_report["sim"] = {
                "result": sim_res["result"],
                "total_retired_all_blocks": sim_res["total_retired_all_blocks"],
                "block_launches": sim_res["block_launches"],
                "sample_output_first_8": sim_res["readbacks"][0]["actual_u32"][:8],
                "verified_regions": len(sim_res["readbacks"]),
                "verified_words": sim_verified_words,
                "mismatch_count": sim_mismatches,
            }
            if sim_res["result"] != "PASS":
                print(json.dumps(entry_report, indent=2), file=sys.stderr)
                return 1

        if args.target in ("kria", "both"):
            kria_res = execute_on_kria(
                spec_path=spec_path,
                kria_host=args.kria_host,
                ssh_jump=args.ssh_jump if args.ssh_jump else None,
                sudo_password=args.sudo_password,
                stage_runner=not staged_runner,
            )
            staged_runner = True
            (args.out_dir / f"{kname}_kria_result.json").write_text(
                json.dumps(kria_res, indent=2) + "\n", encoding="utf-8"
            )
            kria_verified_words = sum(rb["word_count"] for rb in kria_res["readbacks"])
            kria_mismatches = sum(rb["mismatch_count"] for rb in kria_res["readbacks"])
            entry_report["kria"] = {
                "result": kria_res["result"],
                "observed_id": kria_res["observed_id"],
                "observed_version": kria_res["observed_version"],
                "observed_caps": kria_res["observed_caps"],
                "total_retired_all_blocks": kria_res["total_retired_all_blocks"],
                "total_polls_all_blocks": kria_res["total_polls_all_blocks"],
                "block_launches": kria_res["block_launches"],
                "sample_output_first_8": kria_res["readbacks"][0]["actual_u32"][:8],
                "verified_regions": len(kria_res["readbacks"]),
                "verified_words": kria_verified_words,
                "mismatch_count": kria_mismatches,
            }
            if kria_res["result"] != "PASS":
                print(json.dumps(entry_report, indent=2), file=sys.stderr)
                return 1

        summary_reports.append(entry_report)

    final_output: Dict[str, object] = {
        "pipeline": "CUDA_CU_TO_PTX32_TO_RV32I_TO_4CU_GPGPU",
        "target": args.target,
        "kernels_executed": len(summary_reports),
        "all_passed": True,
        "reports": summary_reports,
    }
    if args.bfs_campaign:
        final_output["bfs_campaign"] = run_bfs_multilevel_campaign(
            out_dir=args.out_dir,
            target=args.target,
            kria_host=args.kria_host,
            ssh_jump=args.ssh_jump if args.ssh_jump else None,
            sudo_password=args.sudo_password,
            staged_runner=staged_runner,
        )
        staged_runner = True
    if args.rv32im_stress_campaign:
        final_output["rv32im_stress_campaign"] = run_rv32im_predicated_bfs_stress_campaign(
            out_dir=args.out_dir,
            target=args.target,
            kria_host=args.kria_host,
            ssh_jump=args.ssh_jump if args.ssh_jump else None,
            sudo_password=args.sudo_password,
            staged_runner=staged_runner,
        )
    print(json.dumps(final_output, indent=2))
    return 0


if __name__ == "__main__":
    sys.exit(main())
