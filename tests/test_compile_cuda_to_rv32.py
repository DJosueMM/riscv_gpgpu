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
        self.assertTrue(self.cu_path.is_file(), f"Missing {self.cu_path}")
        self.assertTrue(self.rodinia_cu_path.is_file(), f"Missing {self.rodinia_cu_path}")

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


if __name__ == "__main__":
    unittest.main()
