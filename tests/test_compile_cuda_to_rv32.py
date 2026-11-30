#!/usr/bin/env python3
"""Unit and End-to-End Tests for the Host CUDA (.cu) -> PTX32 -> RV32I -> 4-CU GPGPU Pipeline."""

from __future__ import annotations

from pathlib import Path
import sys
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT / "scripts"))

import compile_cuda_to_rv32 as cuda_compiler  # noqa: E402
import run_cuda_on_fpga as cuda_runner  # noqa: E402


class TestCudaToRv32Pipeline(unittest.TestCase):
    def setUp(self) -> None:
        self.cu_path = ROOT / "cuda_demo" / "gpgpu_kernels.cu"
        self.rodinia_cu_path = ROOT / "cuda_demo" / "rodinia_kernels.cu"
        self.rv32im_cu_path = ROOT / "cuda_demo" / "rv32im_kernels.cu"
        self.assertTrue(self.cu_path.is_file(), f"Missing {self.cu_path}")
        self.assertTrue(self.rodinia_cu_path.is_file(), f"Missing {self.rodinia_cu_path}")
        self.assertTrue(self.rv32im_cu_path.is_file(), f"Missing {self.rv32im_cu_path}")

    def test_compile_and_simulate_all_demo_kernels(self) -> None:
        expected_kernels = {
            "vector_add": 25,
            "saxpy_grid_stride": 29,
            "stencil_3tap_grid_stride": 28,
            "xorshift32_grid_stride": 51,
        }
        with tempfile.TemporaryDirectory() as tmp:
            out_dir = Path(tmp)
            manifests = cuda_compiler.compile_all_kernels(self.cu_path, out_dir)
            self.assertEqual(len(manifests), 4)

            for m in manifests:
                kname = m["kernel_name"]
                self.assertIn(kname, expected_kernels)
                self.assertEqual(m["word_count"], expected_kernels[kname])
                words = m["words_u32"]
                self.assertEqual(words[-1], 0x0000302B, "Kernel must end with RV32I HALT (0x0000302b)")

                param_base, params, writes, reads, thread_bases = cuda_runner.build_demo_workload(kname, n=64)
                sim = cuda_runner.run_4cu_rv32_simulator(
                    program_words=words,
                    param_base=param_base,
                    param_words=params,
                    writes=writes,
                    reads=reads,
                    thread_bases=thread_bases,
                )
                self.assertEqual(sim["result"], "PASS", f"4-CU simulation failed for {kname}")
                self.assertEqual(sim["readbacks"][0]["mismatch_count"], 0)
                self.assertEqual(sim["readbacks"][0]["word_count"], 64)

    def test_compile_and_simulate_all_rodinia_kernels(self) -> None:
        expected_rodinia = {
            "rodinia_bfs_step": 60,
            "rodinia_bfs_mask_update": 40,
            "rodinia_bfs_push_2edge": 86,
            "rodinia_bfs_pull_2parent": 95,
            "rodinia_bfs_parent_tree": 69,
            "rodinia_bfs_weighted_relax": 59,
            "rodinia_hotspot_1d": 40,
            "rodinia_nw_anti_diagonal": 54,
            "rodinia_gaussian_fan2": 51,
            "rodinia_pathfinder_dynprog": 44,
            "rodinia_srad_speckle": 60,
            "rodinia_backprop_weight_adjust": 51,
            "rodinia_kmeans_assign_2d": 64,
            "rodinia_knn_distance_l1": 52,
            "rodinia_lud_perimeter_update": 42,
            "rodinia_lavamd_pair_force": 45,
        }
        with tempfile.TemporaryDirectory() as tmp:
            out_dir = Path(tmp)
            manifests = cuda_compiler.compile_all_kernels(self.rodinia_cu_path, out_dir)
            self.assertEqual(len(manifests), 16)

            for m in manifests:
                kname = m["kernel_name"]
                self.assertIn(kname, expected_rodinia)
                self.assertEqual(m["word_count"], expected_rodinia[kname])
                words = m["words_u32"]
                self.assertEqual(words[-1], 0x0000302B, "Kernel must end with RV32I HALT (0x0000302b)")

                param_base, params, writes, reads, thread_bases = cuda_runner.build_demo_workload(kname, n=64)
                sim = cuda_runner.run_4cu_rv32_simulator(
                    program_words=words,
                    param_base=param_base,
                    param_words=params,
                    writes=writes,
                    reads=reads,
                    thread_bases=thread_bases,
                )
                self.assertEqual(sim["result"], "PASS", f"4-CU Rodinia simulation failed for {kname}")
                for rb in sim["readbacks"]:
                    self.assertEqual(rb["mismatch_count"], 0, f"Mismatch in {kname}:{rb['label']}")
                    self.assertEqual(rb["word_count"], 64)

            # Also verify the 4-topology multi-level BFS convergence campaign on the 4-CU simulator
            bfs_campaign = cuda_runner.run_bfs_multilevel_campaign(
                out_dir=out_dir,
                target="sim",
                kria_host="ubuntu@192.168.0.84",
                ssh_jump=None,
                sudo_password="",
            )
            self.assertTrue(bfs_campaign["all_passed"])
            self.assertEqual(bfs_campaign["topologies_tested"], 4)
            self.assertEqual(bfs_campaign["total_verified_ddr_words"], 4992)

    def test_rv32im_multiply_divide_remainder_and_cvt(self) -> None:
        cu_src = """\
#if !defined(__CUDA_ARCH__)
  #define __global__
  #define __device__
#else
  #define __global__ __attribute__((global))
  #define __device__ __attribute__((device))
#endif

__device__ __attribute__((always_inline)) unsigned int __rv_tid_x() {
    unsigned int r;
    asm("mov.u32 %0, %%tid.x;" : "=r"(r));
    return r;
}

extern "C" __global__ void rv32im_euclidean_and_divrem(
    const int* __restrict__ a,
    const int* __restrict__ b,
    const int* __restrict__ c,
    int* __restrict__ out_mad,
    int* __restrict__ out_div,
    int* __restrict__ out_rem,
    short scale_s16,
    unsigned int n)
{
    unsigned int tid = __rv_tid_x();
    for (unsigned int i = tid; i < n; i += 16u) {
        int va = a[i];
        int vb = b[i];
        int vc = c[i];
        int sc = (int)scale_s16;
        out_mad[i] = (va * vb + vc) * sc;
        out_div[i] = (va * 7) / vb;
        out_rem[i] = (va * 11) % vc;
    }
}
"""
        with tempfile.TemporaryDirectory() as tmp:
            out_dir = Path(tmp)
            cu_file = out_dir / "rv32im_test.cu"
            cu_file.write_text(cu_src, encoding="utf-8")

            manifest = cuda_compiler.compile_cuda_or_ptx_to_rv32(
                input_path=cu_file,
                out_dir=out_dir,
                kernel_name="rv32im_euclidean_and_divrem",
                march="rv32im",
            )
            self.assertEqual(manifest["march"], "rv32im")
            asm_text = Path(manifest["asm_path"]).read_text(encoding="utf-8")
            self.assertIn("mul ", asm_text)
            self.assertIn("div ", asm_text)
            self.assertIn("rem ", asm_text)

            n = 32
            a_vals = [((i * 13) - 95) for i in range(n)]
            b_vals = [((i % 7) + 2) * (-1 if (i & 1) else 1) for i in range(n)]
            c_vals = [((i % 9) + 3) * (-1 if (i & 2) else 1) for i in range(n)]
            scale_s16 = -3

            def c_div(x: int, y: int) -> int:
                q = abs(x) // abs(y)
                return -q if ((x < 0) ^ (y < 0)) else q

            def c_rem(x: int, y: int) -> int:
                r = abs(x) % abs(y)
                return -r if x < 0 else r

            exp_mad = [(((a_vals[i] * b_vals[i] + c_vals[i]) * scale_s16) & 0xFFFFFFFF) for i in range(n)]
            exp_div = [(c_div(a_vals[i] * 7, b_vals[i]) & 0xFFFFFFFF) for i in range(n)]
            exp_rem = [(c_rem(a_vals[i] * 11, c_vals[i]) & 0xFFFFFFFF) for i in range(n)]

            addr_a = 0x60000400
            addr_b = 0x60000500
            addr_c = 0x60000600
            addr_mad = 0x60000700
            addr_div = 0x60000800
            addr_rem = 0x60000900

            sim = cuda_runner.run_4cu_rv32_simulator(
                program_words=manifest["words_u32"],
                param_base=0x60000300,
                param_words=[
                    addr_a, addr_b, addr_c, addr_mad, addr_div, addr_rem,
                    scale_s16 & 0xFFFF, n,
                ],
                writes=[
                    (addr_a, [x & 0xFFFFFFFF for x in a_vals]),
                    (addr_b, [x & 0xFFFFFFFF for x in b_vals]),
                    (addr_c, [x & 0xFFFFFFFF for x in c_vals]),
                ],
                reads=[
                    ("out_mad", addr_mad, n, exp_mad),
                    ("out_div", addr_div, n, exp_div),
                    ("out_rem", addr_rem, n, exp_rem),
                ],
                thread_bases=(0, 16),
            )
            self.assertEqual(sim["result"], "PASS")
            for rb in sim["readbacks"]:
                self.assertEqual(rb["mismatch_count"], 0, f"Mismatch in {rb['label']}")

    def test_predicated_store_sw_cond_and_subword_global_loads(self) -> None:
        ptx_src = """\
.version 7.0
.target sm_70
.address_size 32

.visible .entry predicated_store_and_subword_ld(
    .param .u32 .ptr .align 4 param_in_s16,
    .param .u32 .ptr .align 4 param_in_s8,
    .param .u32 .ptr .align 4 param_out_odd,
    .param .u32 .ptr .align 4 param_out_even,
    .param .u32 param_n
)
{
    .reg .pred %p<3>;
    .reg .b32 %r<16>;

    ld.param.u32 %r1, [param_in_s16];
    ld.param.u32 %r2, [param_in_s8];
    ld.param.u32 %r3, [param_out_odd];
    ld.param.u32 %r4, [param_out_even];
    ld.param.u32 %r5, [param_n];

    mov.u32 %r6, %tid.x;
    setp.ge.u32 %p1, %r6, %r5;
    @%p1 bra L_exit;

    shl.b32 %r7, %r6, 2;
    add.u32 %r8, %r1, %r7;
    add.u32 %r9, %r2, %r7;
    ld.global.s16 %r10, [%r8];
    ld.global.s8  %r11, [%r9];
    add.s32 %r12, %r10, %r11;

    and.b32 %r13, %r6, 1;
    setp.ne.u32 %p2, %r13, 0;
    @%p2 mov.s32 %r12, %r10;

    add.u32 %r14, %r3, %r7;
    add.u32 %r15, %r4, %r7;
    @%p2  st.global.s32 [%r14], %r12;
    @!%p2 st.global.s32 [%r15], %r12;

L_exit:
    ret;
}
"""
        with tempfile.TemporaryDirectory() as tmp:
            out_dir = Path(tmp)
            ptx_file = out_dir / "pred_subword.ptx"
            ptx_file.write_text(ptx_src, encoding="utf-8")

            manifest = cuda_compiler.compile_cuda_or_ptx_to_rv32(
                input_path=ptx_file,
                out_dir=out_dir,
                kernel_name="predicated_store_and_subword_ld",
                march="rv32i",
            )
            asm_text = Path(manifest["asm_path"]).read_text(encoding="utf-8")
            self.assertIn(".insn r 0x2b, 2, 0, x0, x31,", asm_text)

            n = 16
            raw_s16_words = [(0xABCD0000 | ((-200 + i * 25) & 0xFFFF)) & 0xFFFFFFFF for i in range(n)]
            raw_s8_words  = [(0x12345600 | ((-50 + i * 7) & 0xFF)) & 0xFFFFFFFF for i in range(n)]
            sentinel_odd  = [0xDEADBEEF for _ in range(n)]
            sentinel_even = [0xCAFEBABE for _ in range(n)]

            exp_odd = []
            exp_even = []
            for i in range(n):
                v_s16 = -200 + i * 25
                v_s8  = -50 + i * 7
                if (i & 1) != 0:
                    exp_odd.append(v_s16 & 0xFFFFFFFF)
                    exp_even.append(0xCAFEBABE)
                else:
                    exp_odd.append(0xDEADBEEF)
                    exp_even.append((v_s16 + v_s8) & 0xFFFFFFFF)

            addr_s16  = 0x60000400
            addr_s8   = 0x60000500
            addr_odd  = 0x60000600
            addr_even = 0x60000700

            sim = cuda_runner.run_4cu_rv32_simulator(
                program_words=manifest["words_u32"],
                param_base=0x60000300,
                param_words=[addr_s16, addr_s8, addr_odd, addr_even, n],
                writes=[
                    (addr_s16, raw_s16_words),
                    (addr_s8, raw_s8_words),
                    (addr_odd, sentinel_odd),
                    (addr_even, sentinel_even),
                ],
                reads=[
                    ("out_odd", addr_odd, n, exp_odd),
                    ("out_even", addr_even, n, exp_even),
                ],
                thread_bases=(0,),
            )
            for rb in sim["readbacks"]:
                self.assertEqual(rb["mismatch_count"], 0, f"Mismatch in {rb['label']}: {rb['actual_hex'][:4]} vs {[hex(x) for x in (exp_odd if rb['label']=='out_odd' else exp_even)[:4]]}")
            self.assertEqual(sim["result"], "PASS")

    def test_compile_and_simulate_all_rv32im_kernels(self) -> None:
        expected_rv32im = {
            "rv32im_int32_gemv_row": 66,
            "rv32im_euclidean_knn_3d": 39,
            "rv32im_hash_divrem_mix": 65,
            "rv32im_bfs_predicated_push": 93,
            "rv32im_subword_2d_conv_quant": 82,
            "rv32im_mega_pipeline_stress": 567,
        }
        with tempfile.TemporaryDirectory() as tmp:
            out_dir = Path(tmp)
            manifests = cuda_compiler.compile_all_kernels(self.rv32im_cu_path, out_dir, march="rv32im")
            self.assertEqual(len(manifests), 6)

            for m in manifests:
                kname = m["kernel_name"]
                self.assertIn(kname, expected_rv32im)
                self.assertEqual(m["march"], "rv32im")
                self.assertEqual(m["word_count"], expected_rv32im[kname])
                if kname == "rv32im_mega_pipeline_stress":
                    self.assertGreater(m["word_count"], 256, "Mega pipeline stress kernel must exceed legacy 256-word Program Store limit")
                words = m["words_u32"]
                self.assertEqual(words[-1], 0x0000302B, "Kernel must end with RV32I HALT (0x0000302b)")

                param_base, params, writes, reads, thread_bases = cuda_runner.build_demo_workload(kname, n=64)
                sim = cuda_runner.run_4cu_rv32_simulator(
                    program_words=words,
                    param_base=param_base,
                    param_words=params,
                    writes=writes,
                    reads=reads,
                    thread_bases=thread_bases,
                )
                self.assertEqual(sim["result"], "PASS", f"4-CU RV32IM simulation failed for {kname}")
                for rb in sim["readbacks"]:
                    self.assertEqual(rb["mismatch_count"], 0, f"Mismatch in {kname}:{rb['label']}")
                    self.assertEqual(rb["word_count"], 64)

            campaign = cuda_runner.run_rv32im_predicated_bfs_stress_campaign(
                out_dir=out_dir,
                target="sim",
                kria_host="ubuntu@192.168.0.84",
                ssh_jump=None,
                sudo_password="petalinux",
            )
            self.assertTrue(campaign["all_passed"])
            self.assertEqual(campaign["topologies_tested"], 4)
            self.assertEqual(campaign["total_verified_ddr_words"], 11520)
            for topo in campaign["topologies"]:
                self.assertEqual(topo["result"], "PASS")
                self.assertEqual(topo["total_nodes_visited"], 64)


if __name__ == "__main__":
    unittest.main()
