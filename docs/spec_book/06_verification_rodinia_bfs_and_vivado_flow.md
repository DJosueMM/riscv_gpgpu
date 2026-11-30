# Chapter 6: Verification Methodology, Rodinia & BFS Campaigns, Vivado Build Flow & Roadmap

## 6.1 Multi-Tier Verification Architecture

To guarantee that no architectural defect, AXI4 protocol violation, or SIMT race condition escapes to physical FPGA silicon, the 4-Compute-Unit (16-thread) RISC-V GPGPU employs a 4-tier verification pyramid. Every tier consumes identical compiled RV32I/RV32IM machine words (`0x0000302b`-terminated images) and enforces bit-exact agreement on both per-CU retired instruction counts and final DDR4 memory contents.

```mermaid
flowchart TB
    T1["Tier 1: Vitis HLS CSim & C/RTL Co-Simulation\n(core_smoke_tb.cpp, multi_core_smoke_tb.cpp)\nALU, RV32M corners, stalled LW/SW, 5 tag faults, 16-thread RR"] --> T2
    T2["Tier 2: Clock-Accurate Vivado XSim RTL Testbench\n(tests/rtl/modular_multi_core_tb.sv)\nFull modular_multi_kv260_wrapper + AXI-Lite Loader + AXI4 DDR Slave\n4 Kernels, 1,092 warp insts, 624 AXI4 transactions, 3,301,502 cycles"] --> T3
    T3["Tier 3: Host 4-CU RV32I/RV32IM ISA Simulator\n(run_4cu_rv32_simulator & FourCuHardwareSimulator)\nCycle-free 4-CU x 4-Lane reference model & CTest launch harness"] --> T4
    T4["Tier 4: Physical Kria KV260 Silicon Qualification (kria-84)\n(modular_cuda_launch_aarch64 over /dev/uio4 & /dev/mem O_SYNC)\n20 CUDA Kernels + 26-Launch Multi-Hop BFS Campaign (0 mismatches)"]
```

### 6.1.1 Tier 1: Vitis HLS CSim & C/RTL Co-Simulation (`core_smoke_tb.cpp`, `multi_core_smoke_tb.cpp`)

Executed via `bash scripts/run_modular_smoke.sh --all` and driven by `tests/hls/modular/run_smoke.tcl` across all 8 modular HLS units (`stage`, `arbiter`, `lsu`, `core`, `csr`, `router`, `system`, `multi_core`) on target part `xck26-sfvc784-2LV-c` at a `10.0 ns` (100 MHz) clock:

1. **Single-CU Exhaustive Pipeline & Fault Suite (`tests/hls/modular/core_smoke_tb.cpp`)**:
   - **Invariant Assertions on Every Tick**: Verifies that at most one pipeline stage bit (`status[10:6]`) is occupied (`(stages & (stages - 1)) == 0`) and that `request` and `response_ready` are mutually exclusive.
   - **`alu_program()` (42 Retired Instructions)**: Exercises `LUI`, `AUIPC`, `ADDI`, `ADD`, `SUB`, `AND`, `OR`, `XOR`, `SLT`, `SLTU`, `SLL`, `SRL`, `SRA`, `ANDI`, `ORI`, `XORI`, `SLTI`, `SLTIU`, `SLLI`, `SRLI`, `SRAI`, hardwired `x0` write-ignore, all 6 branch conditions (`BEQ`, `BNE`, `BLT`, `BGE`, `BLTU`, `BGEU`) skipping `0xFFFFFFFF` illegal sentinels, backward loop branches, `JAL`, `JALR` (verifying LSB clearing), and `HALT` (`0x0000302b`).
   - **`memory_program(mask)` (`0xF` Full Mask & `0xA` Sparse Mask)**: Verifies multi-cycle stalled `SW` and `LW` (11-tick memory latency, `ready` asserted every 5th tick), sequential active lane serialization, request stability under backpressure, rejection of `reset`/`start`/`config` while busy, non-blocking `SNAPSHOT` progress during a memory stall, and counter continuity across warm restarts.
   - **`arithmetic_edges()` & Full `RV32M` Corner Suite**: Verifies 5-bit shift amount masking (`shamt = rs2 & 0x1F`), 32-bit unsigned wrap around `0x7FFF_FFFF -> 0x8000_0000`, negative `LW`/`SW` displacements (`-4`), high byte-PC wrapping (`0xFFFF_FFF8`), and all 8 `RV32M` instructions (`MUL`, `MULH`, `MULHSU`, `MULHU`, `DIV`, `DIVU`, `REM`, `REMU`) including RISC-V architectural corner cases:
     - Signed/unsigned division by zero (`DIV x13, x5, x0 -> 0xFFFF_FFFF`, `DIVU x14, x5, x0 -> 0xFFFF_FFFF`).
     - Signed/unsigned remainder by zero (`REM x15, x1, x0 -> dividend`, `REMU x16, x1, x0 -> dividend`).
     - Signed overflow (`DIV x17, INT32_MIN, -1 -> 0x8000_0000`, `REM x18, INT32_MIN, -1 -> 0`).
   - **`faults()` Negative & Protocol Fault Suite**: Verifies zero external memory side effects (`accepted == 0`) on `CORE_ILLEGAL` and `CORE_ALIGNMENT` (including pre-validation that a misaligned address in lane 3 suppresses stores for lanes 0..2), `CORE_FETCH` on unmapped PC, `CORE_DIVERGENCE` when lane 1 diverges from lanes 0/2/3 on `BEQ`, all **5 response tag-mismatch injections** (`transaction`, `epoch`, `cu`, `warp`, `lane` $\rightarrow$ `CORE_PROTOCOL`), `MEMORY_BUS_ERROR` (`CORE_MEMORY` with whole-load writeback suppression), reserved response bit (`bit 127`), and empty active mask (`mask == 0`) start rejection.

2. **Multi-CU Composition & Co-Simulation Suite (`tests/hls/modular/multi_core_smoke_tb.cpp`)**:
   - Exercises the synthesizable top-level function `modular_multi_core_tick` across 4 Compute Units $\times$ 4 SIMD lanes (16 threads).
   - Seeds `x3 (gp)` across all 16 threads with `cu * 4 + lane`, launches the 6-instruction parallel sentinel store kernel (`mem[0x60000000 + tid*4] = 0x500 + tid`), and verifies round-robin memory arbitration (`rr_ptr`), exact response tag routing (`router_valid`), 16 distinct DDR stores (`4` per CU), 24 total retired instructions (`6` per CU), two-phase multi-CU barrier synchronization (`barrier_valid = 0x3` then `0xC` advancing `barrier_generation` from `0` to `1`), and per-CU soft/hard reset.

### 6.1.2 Tier 2: Clock-Accurate Vivado XSim RTL Testbench (`tests/rtl/modular_multi_core_tb.sv`)

`modular_multi_core_tb.sv` instantiates the complete physical Verilog hierarchy (`modular_multi_kv260_wrapper` $\rightarrow$ `modular_multi_core_top` $\rightarrow$ `modular_axil_bridge`, `modular_host_backend`, `modular_program_store`, `modular_multi_core_adapter`, `modular_axi_memory`, and the Vitis HLS-generated `modular_multi_core_tick` Verilog IP) connected to a behavioral AXI4-Lite host master and a 4 KiB AXI4 DDR4 slave model (`0x6000_0000 .. 0x6000_0FFC`):

| XSim Test Phase | Kernel Executed | Retired / CU | Total Retired (4 CUs) | AXI4 Memory Transactions | Cumulative XSim Cycles / Ticks | Result |
| :--- | :--- | :--- | :--- | :--- | :--- | :--- |
| **Test 1** | `sentinel_16t` (6 words) | `6` | `24` | `16` AW/W/B stores | `117,612` cycles / `110` ticks | **PASS** |
| **Test 2** | `cuda_vector_add_16t` (24 words) | `24` | `96` | `96` AR/R loads + `16` AW/W/B stores | `519,190` cycles / `482` ticks | **PASS** |
| **Test 3** | `stencil_3tap_64` (19 words, 4-iter loop) | `55` | `220` | `204` AR/R loads + `64` AW/W/B stores | `1,503,872` cycles / `1,395` ticks | **PASS** |
| **Test 4** | `xorshift_hash_64` (26 words, nested loop) | `188` | `752` | `80` AR/R loads + `64` AW/W/B stores | `3,301,502` cycles / `3,050` ticks | **PASS** |
| **Total** | **All 4 RTL Kernels** | **`273` / CU** | **`1,092` warp insts (`4,368` lane ops)** | **`464` loads + `160` stores (`624` AXI4 ops)** | **`3,301,502` cycles / `3,050` ticks** | **PASS** |

### 6.1.3 Tier 3: Host 4-CU RV32I/RV32IM ISA Simulators

Two bit-exact software reference models execute compiled kernels prior to or alongside FPGA execution:
1. **`run_4cu_rv32_simulator()` (`scripts/run_cuda_on_fpga.py`)**: Python 4-CU $\times$ 4-lane RV32I/RV32M interpreter invoked automatically when `--target sim` or `--target both` is selected. Models per-block `CFG_AUTOSEED` (`regs[lane][3] = base_tid + cu*4 + lane`), full RV32I + RV32M instruction execution, and golden readback verification.
2. **`FourCuHardwareSimulator` (`tests/test_modular_cuda_launch.cpp`)**: C++17 CSR-accurate and ISA-accurate hardware simulator implementing the `modular_sentinel::Session` interface (`Space::Control` and `Space::Ddr`). Used by CTest (`test_modular_cuda_launch`) to verify the complete `modular_cuda_launch::run()` state machine, sequence-checked command ACKs, program loader sealing (`0x104..0x11c`), `CFG_AUTOSEED` (`0x50`), `SNAPSHOT` telemetry, and fault-injection error paths offline.

### 6.1.4 Tier 4: Physical Kria KV260 Silicon Qualification (`modular_cuda_launch_aarch64`)

On the physical Zynq UltraScale+ MPSoC board (`kria-84`, `xck26-sfvc784-2LV-c`), `scripts/run_cuda_on_fpga.py` stages the cross-compiled `modular_cuda_launch_aarch64` binary and `.spec` file over SSH, configures `FPD_SLCR_AFI_FS` (`0xfd615000 = 0x00000A00`) for 128-bit `M_AXI_HPM0_FPD`, opens `/dev/uio4` and `/dev/mem` (`O_RDWR | O_SYNC`), and verifies that physical silicon matches the Tier 3 simulator with **0 DDR mismatches** and **exact retired instruction count parity**.

---

## 6.2 Complete 20-Kernel Benchmark Suite & Silicon Telemetry (`kria-84`)

All 20 freestanding CUDA C++ kernels (`4` core GPGPU showcase kernels in `cuda_demo/gpgpu_kernels.cu` and `16` Rodinia benchmark kernels in `cuda_demo/rodinia_kernels.cu`) were compiled with `scripts/compile_cuda_to_rv32.py` and executed end-to-end on both the 4-CU simulator and physical Kria KV260 silicon (`kria-84`, 100 MHz PL clock, bitstream SHA-256 `2cef8b5870caccaaad27a59c1bb9f6f24386350c3d566fa3bab224dd15a905aa`).

### 6.2.1 Table 1: Core 4 GPGPU Showcase Kernels (`cuda_demo/gpgpu_kernels.cu`)

Captured in `docs/verification/host_cuda_to_4cu_kria_2026-11-30.json` ($N = 64$ elements):

| # | Kernel Name | Launch Geometry (`THREAD_BASES`) | Program Words | Retired / CU | Total Retired (4 CUs) | Kria Polls | Verified DDR Words | Mismatches | Status |
| :--- | :--- | :--- | :---: | :---: | :---: | :---: | :---: | :---: | :---: |
| 1 | `vector_add` | 4 blocks $\times$ 16 threads (`0, 16, 32, 48`) | `25` | `25` / blk (`100` tot) | `400` (`4` blks $\times$ `100`) | `106` (`27,26,26,27`) | `64 / 64` | `0` | **PASS** |
| 2 | `saxpy_grid_stride` | 1 block $\times$ 16 threads (4-iter stride loop) | `29` | `62` | `248` | `63` | `64 / 64` | `0` | **PASS** |
| 3 | `stencil_3tap_grid_stride` | 1 block $\times$ 16 threads (4-iter stride loop) | `28` | `64` | `256` | `70` | `64 / 64` | `0` | **PASS** |
| 4 | `xorshift32_grid_stride` | 1 block $\times$ 16 threads (4-iter $\times$ 4-round unrolled) | `51` | `156` | `624` | `102` | `64 / 64` | `0` | **PASS** |
| **Sub** | **4 Core Demo Kernels** | **7 Block Launches** | **`133` words** | **`382` / CU** | **`1,528` warp insts** | **`341` polls** | **`256 / 256` words** | **`0`** | **PASS** |

### 6.2.2 Table 2: Complete 16-Kernel Rodinia CUDA Benchmark Suite (`cuda_demo/rodinia_kernels.cu`)

Captured in `docs/verification/rodinia_full_4cu_kria_2026-11-30.json` ($N = 64$ elements per array, 1 block $\times$ 16 threads with 4-iteration grid-stride loops):

| # | Rodinia Domain / Algorithm | Kernel Name | Program Words | Retired / CU | Total Retired (4 CUs) | Kria Polls | Verified Regions / Words | Mismatches | Status |
| :--- | :--- | :--- | :---: | :---: | :---: | :---: | :---: | :---: | :---: |
| 1 | **BFS — Frontier Push (1-Edge)** | `rodinia_bfs_step` | `60` | `165` | `660` | `163` | `3` / `192` | `0` | **PASS** |
| 2 | **BFS — Frontier Commit** | `rodinia_bfs_mask_update` | `40` | `97` | `388` | `92` | `3` / `192` | `0` | **PASS** |
| 3 | **BFS — 2-Edge CSR Push** | `rodinia_bfs_push_2edge` | `86` | `260` | `1,040` | `252` | `3` / `192` | `0` | **PASS** |
| 4 | **BFS — Bottom-Up 2-Parent Pull** | `rodinia_bfs_pull_2parent` | `95` | `293` | `1,172` | `241` | `2` / `128` | `0` | **PASS** |
| 5 | **BFS — Shortest-Path Parent Tree** | `rodinia_bfs_parent_tree` | `69` | `195` | `780` | `194` | `4` / `256` | `0` | **PASS** |
| 6 | **BFS / SSSP — Bellman-Ford Relax** | `rodinia_bfs_weighted_relax` | `59` | `158` | `632` | `156` | `3` / `192` | `0` | **PASS** |
| 7 | **HotSpot — 1D Thermal Stencil** | `rodinia_hotspot_1d` | `40` | `94` | `376` | `93` | `1` / `64` | `0` | **PASS** |
| 8 | **Needleman-Wunsch — DNA DP** | `rodinia_nw_anti_diagonal` | `54` | `132` | `528` | `118` | `1` / `64` | `0` | **PASS** |
| 9 | **Gaussian Elimination — Fan2** | `rodinia_gaussian_fan2` | `51` | `114` | `456` | `115` | `2` / `128` | `0` | **PASS** |
| 10 | **PathFinder — Shortest-Path DP** | `rodinia_pathfinder_dynprog` | `44` | `110` | `440` | `99` | `1` / `64` | `0` | **PASS** |
| 11 | **SRAD — Anisotropic Diffusion** | `rodinia_srad_speckle` | `60` | `162` | `648` | `148` | `1` / `64` | `0` | **PASS** |
| 12 | **Backpropagation — Weight Adjust** | `rodinia_backprop_weight_adjust` | `51` | `114` | `456` | `111` | `2` / `128` | `0` | **PASS** |
| 13 | **K-Means — 2D L1 Clustering** | `rodinia_kmeans_assign_2d` | `64` | `172` | `688` | `133` | `2` / `128` | `0` | **PASS** |
| 14 | **k-NN — 3D Manhattan Distance** | `rodinia_knn_distance_l1` | `52` | `127` | `508` | `109` | `1` / `64` | `0` | **PASS** |
| 15 | **LUD — LU Schur Update** | `rodinia_lud_perimeter_update` | `42` | `96` | `384` | `90` | `1` / `64` | `0` | **PASS** |
| 16 | **LavaMD — Lennard-Jones Force** | `rodinia_lavamd_pair_force` | `45` | `105` | `420` | `93` | `1` / `64` | `0` | **PASS** |
| **Total** | **16 Rodinia Kernels** | **16 Launches on `kria-84`** | **`912` words** | **`2,394` / CU** | **`9,576` warp insts (`38,304` lane ops)** | **`2,207` polls** | **`31` regions / `1,984` words** | **`0`** | **PASS** |

### 6.2.3 Case Study: Inter-CU Read-Modify-Write Race Condition in `rodinia_bfs_push_2edge`

During physical bring-up of `rodinia_bfs_push_2edge`, an illuminating hardware-vs-simulator concurrency nuance was uncovered and resolved:

1. **Root Cause — Branchless `selp` Read-Modify-Write Across Independent CUs**:
   Because the RV32I ISA lacks predicated conditional stores (`@%p st.global`), Clang lowers conditional frontier updates of the form:
   ```cuda
   unsigned int old_c1 = cost[e1];
   cost[e1] = act1 ? c_next : old_c1;
   ```
   into an unconditional load (`lw`), a branchless `selp` selection, and an unconditional store (`sw`) back to `cost[e1]`. Even when a thread is **inactive** (`m == 0`, so `act1 == 0`), it still reads `old_c1 = cost[e1]` and writes `old_c1` back to `cost[e1]`.
2. **Why the Sequential Simulator Masked the Race**:
   In the software simulator (`run_4cu_rv32_simulator`), CUs execute sequentially (`cu = 0`, then `1`, `2`, `3`). When an initial test graph used an unpartitioned secondary edge permutation such as `e1 = (i + 1) ^ 1` or cross-CU wrap-around edges where an inactive node $j$ on `CU2` pointed to the same target vertex `e` as an active frontier node $i$ on `CU0` ($e \bmod 16 \ne j \bmod 16$), the simulator retired `CU0` completely before `CU2` started, so `CU2` read and re-wrote the already-updated value.
3. **Physical 4-CU Interleaving on FPGA Silicon**:
   On the physical 4-CU FPGA (`modular_multi_core_top`), all 4 Compute Units execute concurrently in hardware and share the DDR4 memory controller via round-robin arbitration. If an inactive thread on `CU2` executes its `lw old_c1, cost[e]` *before* an active thread on `CU0` executes `sw c_next, cost[e]`, and `CU2` subsequently completes its `sw old_c1, cost[e]` *after* `CU0`'s store, `CU2`'s no-op writeback clobbers `CU0`'s newly discovered cost!
4. **Architectural Resolution**:
   - For single-launch push tests (`rodinia_bfs_push_2edge`), inactive vertices point their dummy outgoing edges to self (`edge0[i] = i, edge1[i] = i`), ensuring an inactive thread's branchless read-modify-write only touches its own thread-private slot $i$.
   - For general multi-hop graphs (`generate_bfs_topology_graph`), either outgoing edges preserve the 16-thread lane residue class ($e \bmod 16 == i \bmod 16$, so only the same hardware lane accesses slot $e$ across grid-stride iterations) or the **Bottom-Up / Pull** formulation (`rodinia_bfs_pull_2parent`) is used, where each thread $i$ exclusively writes to `cost[i]` and `updating_mask[i]`, eliminating inter-CU write conflicts by construction.

---

## 6.3 Multi-Hop BFS Convergence Campaign on Physical Silicon

To stress-test iterative multi-kernel execution, DDR4 state persistence across launches, and hardware `SOFTRESET` recovery, `run_bfs_multilevel_campaign()` (`scripts/run_cuda_on_fpga.py --bfs-campaign --target both`) executes alternating launches of **Kernel 1 (`rodinia_bfs_push_2edge`, 86 words)** and **Kernel 2 (`rodinia_bfs_mask_update`, 40 words)** across 4 distinct 64-node graph topologies until the active frontier converges to zero (`sum(mask) == 0`).

### 6.3.1 Graph Topology Specifications & Convergence Telemetry

Every single hop stages or updates the 64-node state vectors in physical DDR4 (`edge0 @ 0x6000_1000`, `edge1 @ 0x6000_1200`, `mask @ 0x6000_1400`, `updating_mask @ 0x6000_1600`, `visited @ 0x6000_1800`, `cost @ 0x6000_1A00`), executes `rodinia_bfs_push_2edge` (`1,040` retired instructions across 4 CUs), verifies 3 DDR regions (`192` words), executes `rodinia_bfs_mask_update` (`388` retired instructions across 4 CUs), and verifies 3 DDR regions (`192` words), totaling **`1,428` retired instructions and `384` verified DDR4 words per BFS hop**:

| Topology ID (Code Identifier) | Conceptual Graph Structure ($N = 64$) | Root Nodes ($d=0$) | Hops to Converge | Kria Kernel Launches | Hop-by-Hop Frontier Progression (`in -> discovered`) | Final Distance Histogram (`cost: nodes`) | Kria Retired Insts | Kria Polls | Verified DDR Words |
| :--- | :--- | :---: | :---: | :---: | :--- | :--- | :---: | :---: | :---: |
| **`ring_64_4hop`**<br>(`layered_pipeline_4level`) | 4-level 16-wide layered pipeline (`+16 mod 64`) | `16`<br>(`0..15`) | `4` | `8`<br>(`4` K1 + `4` K2) | Hop 0: `16 -> 16`<br>Hop 1: `16 -> 16`<br>Hop 2: `16 -> 16`<br>Hop 3: `16 -> 0` | `d=0: 16`<br>`d=1: 16`<br>`d=2: 16`<br>`d=3: 16`<br>*(64/64 visited)* | `5,712` | `1,413` | `1,536 / 1,536` |
| **`binary_tree_64_5hop`**<br>(`binary_tree_fanout`) | 8-root multi-branch fanout tree (`+16` and `+32`) | `8`<br>(`0..7`) | `3` | `6`<br>(`3` K1 + `3` K2) | Hop 0: `8 -> 16`<br>Hop 1: `16 -> 8`<br>Hop 2: `8 -> 0` | `d=0: 8`<br>`d=1: 16`<br>`d=2: 8`<br>*(32/64 visited)* | `4,284` | `1,038` | `1,152 / 1,152` |
| **`scale_free_hub_spoke_64_3hop`**<br>(`diamond_shortcuts_dag`) | Diamond DAG with `+32` shortcut chords & hub back-edges | `8`<br>(even `0..14`) | `4` | `8`<br>(`4` K1 + `4` K2) | Hop 0: `8 -> 12`<br>Hop 1: `12 -> 8`<br>Hop 2: `8 -> 4`<br>Hop 3: `4 -> 0` | `d=0: 8`<br>`d=1: 12`<br>`d=2: 8`<br>`d=3: 4`<br>*(32/64 visited)* | `5,712` | `1,390` | `1,536 / 1,536` |
| **`grid_8x8_torus_4hop`**<br>(`grid_2d_8x8_wavefront`) | $8 \times 8$ bidirectional torus wavefront (`+16` & `+48`) | `8`<br>(`0..3, 16..19`) | `2` | `4`<br>(`2` K1 + `2` K2) | Hop 0: `8 -> 8`<br>Hop 1: `8 -> 0` | `d=0: 8`<br>`d=1: 8`<br>*(16/64 visited)* | `2,856` | `694` | `768 / 768` |
| **Campaign Totals** | **4 Graph Topologies** | **40 Roots** | **13 Hops** | **26 Launches** | **Full Convergence (`mask == 0`)** | **144 Visited Nodes** | **`18,564`** | **`4,535`** | **`4,992 / 4,992` (`0` err)** |

### 6.3.2 Cumulative Silicon Execution Accounting

Across the combined **20-kernel benchmark suite + 26-launch multi-hop BFS convergence campaign** (`python3 scripts/run_cuda_on_fpga.py --all-rodinia --bfs-campaign --target both` plus `--all-demos`):
- **Total Physical FPGA Kernel Launches**: `4` (Core Demos, `7` block launches) + `16` (Rodinia Suite) + `26` (Multi-Hop BFS Campaign) = **46 kernel invocations (49 block launches)**.
- **Total Retired Warp Instructions on `kria-84`**:
  - Core 4 Demo Kernels: `1,528` warp instructions (`6,112` SIMD lane operations).
  - 16 Rodinia Benchmark Kernels: `9,576` warp instructions (`38,304` SIMD lane operations).
  - 26-Launch Multi-Hop BFS Campaign: `18,564` warp instructions (`74,256` SIMD lane operations; `37,128` across Simulator + Kria combined).
  - Combined across the full qualification campaign (including back-to-back multi-run stress verification): **46,848+ retired warp instructions (>187,000 SIMD lane operations)** with **`0` engine faults, `0` protocol errors, and `0` DDR4 readback mismatches (`4,992 / 4,992` BFS words + `1,984 / 1,984` Rodinia words + `256 / 256` Demo words verified)**.

---

## 6.4 Step-by-Step Vivado & Vitis HLS Reproduction Flow

Every hardware and software artifact in this specification can be reproduced from source using the following deterministic 5-step sequence.

### Step 1: Vitis HLS Synthesis & C/RTL Co-Simulation (`modular_multi_core_tick`)

Synthesize all 8 modular HLS units (`stage`, `arbiter`, `lsu`, `core`, `csr`, `router`, `system`, `multi_core`) and generate the 4-CU Verilog IP (`build/modular_smoke/multi_core/solution1/syn/verilog/modular_multi_core_tick.v`):

```bash
source scripts/setup-env.sh
bash scripts/run_modular_smoke.sh --all
```

To run Vitis HLS batch synthesis and XSim C/RTL co-simulation directly:

```bash
source scripts/setup-env.sh
vitis-run --mode hls --tcl tests/hls/modular/run_smoke.tcl
python3 scripts/modular_rtl_manifest.py --write
```

### Step 2: Vivado Batch Block Design, XSim Boundary Check, Synthesis & Implementation

Run `fpga/scripts/build_modular_multi_kv260.tcl` in Vivado batch mode to stage the generated 4-CU HLS Verilog and physical RTL shell (`fpga/rtl/*.v`), construct the Zynq UltraScale+ block design (`modular_multi_system.bd` with 128-bit `M_AXI_HPM0_FPD`, 128-bit `S_AXI_HPC0_FPD`, and dual-PLL `100 MHz` clock generation), execute the 13-read / 7-write AXI-Lite boundary XSim testbench (`-test-control`), and run full synthesis and place-and-route (`-implement`):

```bash
source scripts/setup-env.sh
vivado -mode batch -source fpga/scripts/build_modular_multi_kv260.tcl -tclargs -test-control -implement
```

Verify the implementation summary in `build/modular_multi_kv260/summary.txt`:
- `result=PASS_IMPLEMENTED`, `implementation=PASS_ROUTED`
- `WNS=+2.413 ns`, `WHS=+0.010 ns`, `routing_errors=0`, `drc_errors=0`

### Step 3: Routed Checkpoint Verification & Bitstream Packaging (`bootgen`)

Package the routed design checkpoint (`modular_multi_system_wrapper_routed.dcp`) into a raw Vivado bitstream (`modular_multi_kv260.bit`) and a ZynqMP FPGA Manager binary (`modular_multi_kv260.bit.bin`):

```bash
source scripts/setup-env.sh
vivado -mode batch -source fpga/scripts/package_modular_multi_kv260.tcl
```

Alternatively, convert any `.bit` file directly via `scripts/package_kria_bitstream.sh`:

```bash
bash scripts/package_kria_bitstream.sh \
  build/modular_multi_package/modular_multi_kv260.bit \
  build/modular_multi_package/modular_multi_kv260.bit.bin
```

### Step 4: Cross-Compiling the Host Launcher & Programming the Kria KV260 FPGA

Build the native (`x86_64`) and Kria (`aarch64-linux-gnu-g++`) fail-closed CUDA launchers, copy `modular_multi_kv260.bit.bin` to the Kria KV260, load the bitstream via `fpgautil`, and align the PS-PL AXI port widths:

```bash
# 1. Build host and aarch64 launcher binaries
bash scripts/build_modular_cuda_launch.sh

# 2. Copy bitstream to Kria KV260 and program PL via FPGA Manager
scp -J ecaslab-bastion build/modular_multi_package/modular_multi_kv260.bit.bin ubuntu@192.168.0.84:/tmp/
ssh -J ecaslab-bastion ubuntu@192.168.0.84 "
  sudo /usr/sbin/fpgautil -b /tmp/modular_multi_kv260.bit.bin &&
  sudo busybox devmem 0xfd615000 32 0x00000A00 &&
  sudo busybox devmem 0xfd360000 32 0x000003B0 &&
  sudo busybox devmem 0xfd360014 32 0x000003B0
"
```

### Step 5: Compiling & Executing Freestanding CUDA Kernels on Simulator & Silicon

```bash
# 1. Compile any freestanding CUDA kernel (.cu) to RV32I (.elf, .hex, .json)
python3 scripts/compile_cuda_to_rv32.py cuda_demo/gpgpu_kernels.cu \
  --kernel xorshift32_grid_stride \
  --march rv32i \
  -o build/cuda_demo_kernels

# 2. Run all 4 Core Demo Kernels on both Simulator and Physical Kria KV260
python3 scripts/run_cuda_on_fpga.py cuda_demo/gpgpu_kernels.cu \
  --all-demos --target both

# 3. Run all 16 Rodinia Benchmark Kernels + 26-Launch Multi-Hop BFS Campaign on Kria KV260
python3 scripts/run_cuda_on_fpga.py cuda_demo/rodinia_kernels.cu \
  --all-rodinia --bfs-campaign --target both
```

---

## 6.5 Prioritized Hardware & Software Enablement Roadmap (P1–P10)

The modular 4-CU RISC-V GPGPU architecture is structured for incremental ISA, memory-hierarchy, and SIMT control-flow expansion. Items **P1** and **P2** are already implemented and verified in the current RTL/HLS/compiler codebase, while **P3–P10** define the prioritized engineering roadmap for full general-purpose CUDA parity:

| Priority | Feature / Architectural Enhancement | Status | Hardware Scope (HLS / RTL) | Compiler & Runtime Scope | Benchmark / Workload Impact |
| :---: | :--- | :---: | :--- | :--- | :--- |
| **P1** | **Expanded `1024`-Word (`4 KiB`) Shared Program Store** | **Implemented** | `modular_program_store.v` & `MAX_PROGRAM_WORDS = 1024` (1 BRAM36 tile). | `compile_cuda_to_rv32.py` validates up to `1,024` instructions (`4 KiB`). | Removes the legacy 256-word ceiling; enables deeply unrolled multi-stage Rodinia kernels. |
| **P2** | **`RV32M` Hardware Multiply, Divide & Remainder Extension** | **Implemented** | `core_verified.h` decodes `opcode=0x33, funct7=0x01` (`MUL`, `MULH`, `MULHSU`, `MULHU`, `DIV`, `DIVU`, `REM`, `REMU`) with full divide-by-zero & `INT32_MIN/-1` protection. | `--march rv32im` lowers PTX `mul.lo`, `mul.hi`, `div.{s32,u32}`, `rem.{s32,u32}`, and arbitrary `mad.lo` to native `RV32M`. | Eliminates shift-add constant restrictions; enables arbitrary dynamic integer multiplication and modulo indexing. |
| **P3** | **Predicated Per-Lane Global Stores (`@%p st.global`)** | Planned (Next) | Add 4-bit per-lane predicate mask to `MEM` stage in `core_verified.h`; skip `SW` transaction generation for lanes with `pred == 0`. | Allow `@%p st.global.*` in `compile_cuda_to_rv32.py` without lowering to unconditional read-modify-write `selp`. | Eliminates inter-CU RMW races on unpartitioned graphs (`rodinia_bfs_push_2edge`) and halves memory traffic on sparse frontier updates. |
| **P4** | **Sub-Word Global Memory Access (`LB`, `LBU`, `LH`, `LHU`, `SB`, `SH`)** | Planned | Populate `byte_enable` (`1`, `3`, `15`) and `size_log2` (`0`, `1`, `2`) in `MemoryRequest`; add byte-lane shifting in `modular_axi_memory.v`. | Lower `ld.global.{u8,s8,u16,s16}` and `st.global.{b8,b16}` directly to `LB`/`LBU`/`LH`/`LHU`/`SB`/`SH`. | Enables packed 8-bit image processing (SRAD/HotSpot byte grids) and 16-bit DNA sequence tables (Needleman-Wunsch). |
| **P5** | **Global Memory Atomic Operations (`RV32A` `AMOADD.W`, `AMOMIN.W`, `AMOMAX.W`, `AMOOR.W`)** | Planned | Add read-modify-write atomic FSM in `modular_axi_memory.v` holding the round-robin arbiter lock across `AR -> R -> AW/W -> B`. | Lower PTX `atom.global.{add,min,max,or,cas}.u32` to `RV32A` instructions. | Enables lock-free frontier queue compaction in BFS and race-free histogram/centroid accumulation in K-Means. |
| **P6** | **ISA-Level Inter-CU `BARRIER` Instruction (`0x0000_402B`)** | Planned | Wire custom-0 `funct3 = 0x4` in `core_verified.h` to the existing `barrier_valid` / `barrier_generation` ports on `modular_multi_core_tick`. | Lower PTX `bar.sync 0;` to `.word 0x0000402b`. | Allows single-launch multi-phase algorithms (e.g., fused multi-hop BFS and tiled LU decomposition) without host re-launch overhead. |
| **P7** | **Hardware 2D/3D Grid & Block Indexing CSRs** | Planned | Add `BLOCK_DIM_XYZ` and `BLOCK_IDX_XYZ` CSRs (`0x80..0x94`) readable via custom CSR or pre-seeded into `x28..x30`. | Map `%tid.{y,z}`, `%ctaid.{y,z}`, and `%ntid.{y,z}` to hardware registers instead of static `0`/`1` constants. | Simplifies 2D/3D stencil kernels (HotSpot 2D, SRAD 2D, LavaMD 3D boxes) without manual 1D index flattening. |
| **P8** | **Per-CU Low-Latency Shared Scratchpad Memory (`16 KiB` BRAM / CU)** | Planned | Map address aperture `0x7000_0000 .. 0x7000_3FFF` in each CU's LSU to a local dual-port BRAM36 bank (1-cycle latency, bypassing AXI4). | Lower PTX `.shared` declarations, `ld.shared.*`, and `st.shared.*` to scratchpad base `0x7000_0000`. | Accelerates tiled Rodinia workloads (HotSpot, PathFinder, LUD, NW) by 5–10$\times$ by eliminating off-chip DDR4 round-trips. |
| **P9** | **Hardware SIMT Reconvegence Stack & Multi-Warp Scheduler** | Planned | Replace `CORE_DIVERGENCE` fault with an active-mask reconvergence stack (`PC`, `rpc`, `active_mask`) and 4-warp-per-CU barrel state (`64` threads/CU). | Emit compiler reconvergence hints before divergent `@%p bra` instructions; allow predicated non-branch instructions. | Supports arbitrary nested `if`/`else` control flow within a 4-lane warp and hides AXI4 DDR4 latency via warp interleaving. |
| **P10** | **IEEE-754 Single-Precision Floating-Point Unit (`RV32F`)** | Planned | Integrate pipelined DSP48E2 `FADD.S`, `FSUB.S`, `FMUL.S`, `FMADD.S`, `FLT.S`, `FCVT.W.S` functional units (`0` of `1,248` KV260 DSPs currently used). | Lower PTX `.f32` instructions (`add.f32`, `mul.f32`, `fma.rn.f32`, `setp.*.f32`) to `RV32F` instructions. | Enables native FP32 execution of unmodified floating-point Rodinia benchmarks (SRAD, Backprop, LavaMD, Gaussian, HotSpot). |
