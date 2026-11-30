# Open RISC-V 4-CU GPGPU on Kria KV260 — Master Implementation Specification Book

**Document ID**: `SPEC-BOOK-MODULAR-4CU-MCS1-V1.4`  
**Hardware Identity**: `CSR_ID = 0x4D435301 ("MCS1")`, `CSR_VERSION = 0x00010004 (v1.4)`, `CSR_CAPS = 0x0004000F`, `LOADER_ID = 0x4C445231 ("LDR1")`  
**Target Silicon**: AMD/Xilinx Kria KV260 Vision AI Starter Kit (`xck26-sfvc784-2LV-c` Zynq UltraScale+ MPSoC, `100 MHz` PL clock, `WNS = +2.413 ns`)

---

## Overview

This directory contains the complete, chapter-by-chapter **Hardware & Software Implementation Specification** for the **4-Compute-Unit (16-Thread) Modular RISC-V GPGPU** (`MCS1` v1.4). Every chapter is written in standard Markdown (`.md`) with bit-accurate register tables, instruction encodings, state machine specifications, protocol diagrams, compiler lowering rules, and physical silicon telemetry so that any hardware or software engineer can implement or extend the entire architecture from scratch.

In addition to the individual chapter Markdown files, a single-command build pipeline ([scripts/build_spec_pdf.py](../../scripts/build_spec_pdf.py)) compiles all chapters into:
1. A unified master Markdown book: [docs/spec_book/RISCV_4CU_GPGPU_Complete_Specification.md](RISCV_4CU_GPGPU_Complete_Specification.md)
2. A print-ready, vector-typeset multi-page PDF book: [docs/spec_book/RISCV_4CU_GPGPU_Complete_Specification.pdf](RISCV_4CU_GPGPU_Complete_Specification.pdf)

---

## Chapter Index

| Chapter | Markdown Source | Scope & Key Contents |
| :--- | :--- | :--- |
| **Chapter 1** | [01_executive_summary_and_system_overview.md](01_executive_summary_and_system_overview.md) | **Executive Summary & System Architecture Overview**: Architectural constants (`MCS1` v1.4, `LDR1`), PS8–PL topology (`HPM0_FPD` at `0xA000_0000`, `HP0_FPD` at `0x6000_0000..0x63FF_FFFF`), `Grid -> Block -> CU -> Lane` hierarchy, `100 MHz` clocking/reset, Kria KV260 post-route utilization (`13.61%` LUT, `8.69%` FF, `19.44%` BRAM, `0%` DSP), and 10-step execution lifecycle. |
| **Chapter 2** | [02_compute_unit_and_isa_spec.md](02_compute_unit_and_isa_spec.md) | **Compute Unit Microarchitecture & RV32I/RV32M SIMD ISA Specification**: 4-lane SIMD `CoreState<4>` datapath, non-overlapping 5-stage FSM (`IF -> ID -> EX -> MEM -> WB`), `registers[4][32]` ABI (`x0`, `x3=tid`, `x4=param_base`, `x5..x30`, `x31=scratch`), complete `RV32I` + `RV32M` (`MUL/MULH/DIV/REM`) + `HALT (0x0000302B)` encodings, `CoreFault` model (`CORE_DIVERGENCE`, alignment pre-validation), and `128-bit` status / `512-bit` snapshot layouts. |
| **Chapter 3** | [03_multi_cu_cluster_and_memory_subsystem.md](03_multi_cu_cluster_and_memory_subsystem.md) | **4-CU Cluster Interconnect, Memory Protocol & AXI4 DDR Subsystem**: `VerifiedMultiCoreState` composition (`CU0..CU3`), starvation-free cyclic round-robin arbiter (`rr_ptr`), 5-tuple tag-matched response router and stale-tag draining, hardware barrier unit (`BarrierUnitState<4>`), `160-bit` request / `128-bit` response protocol, `modular_axi_memory.v` 6-state AXI4 master bridge, and `modular_program_store.v` (`256` / `1024` words). |
| **Chapter 4** | [04_control_plane_csr_and_loader_protocol.md](04_control_plane_csr_and_loader_protocol.md) | **AXI4-Lite Control Plane, CSR Register Map & Program Loader Protocol**: `0xA000_0000..0xA000_FFFF` aperture guard, complete `0x000..0x084` CSR map (`STATUS`, `WORK`, `PC_LO`, `SNAP_LO`, `CU_STATUS0..3`, `CU_RETIRED0..3`), 16-thread hardware `CFG_AUTOSEED (0x50)` FSM, sequenced `COMMAND`/`ACK` handshake (`START`, `SOFTRESET`, `SNAPSHOT`), and staged program loader (`0x100..0x11C` `BEGIN`/`WRITE`/`COMMIT`). |
| **Chapter 5** | [05_cuda_compiler_and_software_stack.md](05_cuda_compiler_and_software_stack.md) | **Host CUDA-to-RV32I/RV32IM Compiler, ABI & Runtime Software Stack**: Freestanding Clang 21 CUDA $\rightarrow$ PTX32 $\rightarrow$ RV32I/RV32IM compilation pipeline, `0x6000_0300` parameter block ABI, loop-aware linear-scan register allocator over `x5..x30`, complete PTX instruction lowering tables (`ld.param`, `cvt`, `mad.lo`, `RV32M`, branchless `selp`/`min`/`max`/`abs`, `setp`), and fail-closed `modular_cuda_launch` runtime driver. |
| **Chapter 6** | [06_verification_rodinia_bfs_and_vivado_flow.md](06_verification_rodinia_bfs_and_vivado_flow.md) | **Verification Methodology, Rodinia & BFS Campaigns, Vivado Build Flow & Roadmap**: 4-tier verification pyramid (HLS CSim/Co-Sim, XSim 4-CU RTL TB, host ISA simulators, Kria KV260 silicon), 20-kernel benchmark telemetry (`4` GPGPU + `16` Rodinia), inter-CU RMW hazard analysis, 4-topology/26-launch multi-hop BFS convergence campaign, Vivado/Vitis HLS build reproduction commands, and `P1–P10` roadmap. |

---

## Generating the Master Markdown & PDF Specification Book

To regenerate both the unified Markdown file and the vector-typeset PDF specification book from the chapter `.md` sources, run:

```bash
python3 scripts/build_spec_pdf.py
```

### Build Outputs

- **Unified Markdown**: `docs/spec_book/RISCV_4CU_GPGPU_Complete_Specification.md`
- **Typeset PDF Book**: `docs/spec_book/RISCV_4CU_GPGPU_Complete_Specification.pdf`
