# Kria Deployment Report

## 4-CU (16-Thread) Modular GPGPU Physical Qualification — 2026-11-30

- Date: 2026-11-30 15:35 UTC
- Architecture: **4 RISC-V Compute Units $\times$ 4 SIMD Lanes = 16 Parallel Threads** (`modular_multi_system_wrapper`)
- Board: `ubuntu@kria` (`ZynqMP KV260 revB`)
- Kernel: `Linux kria 5.15.0-1027-xilinx-zynqmp #31-Ubuntu SMP Wed Feb 21 04:33:09 UTC 2024 aarch64`
- PS/PL Bus Contract: `M_AXI_HPM0_FPD = 128-bit` (`FPD_SLCR_AFI_FS @ 0xfd615000 = 0x00000A00`), `S_AXI_HPC0_FPD = 128-bit` (`AFIFM0_RDCTRL/WRCTRL @ 0xfd360000/0xfd360014 = 0x000003B0`)
- Bitstream: `modular_multi_kv260.bit.bin`
- Bitstream SHA-256: `2cef8b5870caccaaad27a59c1bb9f6f24386350c3d566fa3bab224dd15a905aa`
- Vivado Implementation Summary (`xck26-sfvc784-2LV-c`, 100 MHz):
  - `WNS = +2.413 ns`, `WHS = +0.010 ns`, `33,857 / 33,857` nets routed, `0` routing errors, `0` DRC errors
  - Utilization: `15,942` CLB LUTs (`13.61%`), `20,344` CLB Registers (`8.69%`), `28` RAMB36 (`19.44%`), `0` DSPs
- Runner: `modular_board_multi_cu_aarch64` (`--control-fd 3 --ddr-fd 4 --timeout-ms 1000 --poll-budget 2048` over `/dev/uio4` and `/dev/mem` with `O_RDWR | O_SYNC`)
- Captured JSON Artifact: [docs/verification/modular_multi_4cu_kria_2026-11-30.json](modular_multi_4cu_kria_2026-11-30.json)
- Result: **PASS (Both 16-Thread Sentinel and 16-Thread Compiled CUDA `vector_add`)**

### Physical Execution Output

```
Time taken to load BIN is 135.000000 Milli Seconds
BIN FILE loaded through FPGA manager successfully
0xa0000000: 0x4D435301
0xa0000004: 0x00010004
0xa0000008: 0x0004000F
0xa0000100: 0x4C445231
EXIT_CODE= 0
{"result":"PASS","architecture":"4_CU_4_LANE_16_THREADS","phase":"complete","error":"none","gpu_may_be_running":false,"uncertain":false,"may_have_outstanding":false,"last_address":1610614332,"transport_error":0,"observed_id":1296257793,"observed_version":65540,"observed_caps":262159,"observed_loader_id":1279545905,"test1_sentinel":{"name":"sentinel_16t","ok":true,"status":3846,"pending":1,"polls":4,"snapshot_sequence":2,"total_retired":24,"cu_retired":[6,6,6,6],"cu_status":[2,2,2,2],"expected":[1280,1281,1282,1283,1284,1285,1286,1287,1288,1289,1290,1291,1292,1293,1294,1295],"actual":[1280,1281,1282,1283,1284,1285,1286,1287,1288,1289,1290,1291,1292,1293,1294,1295]},"test2_cuda_vector_add":{"name":"cuda_vector_add_16t","ok":true,"status":3846,"pending":1,"polls":18,"snapshot_sequence":5,"total_retired":96,"cu_retired":[24,24,24,24],"cu_status":[2,2,2,2],"expected":[3000,3010,3020,3030,3040,3050,3060,3070,3080,3090,3100,3110,3120,3130,3140,3150],"actual":[3000,3010,3020,3030,3040,3050,3060,3070,3080,3090,3100,3110,3120,3130,3140,3150]},"sessions":[{"phase":"test1_discovery","worker_pid":2039896,"uncertain":false,"may_have_outstanding":false,"reads":8,"writes":0},{"phase":"test1_poison","worker_pid":2039897,"uncertain":false,"may_have_outstanding":false,"reads":16,"writes":16},{"phase":"test1_execute","worker_pid":2039899,"uncertain":false,"may_have_outstanding":false,"reads":95,"writes":68},{"phase":"test1_verify_ddr","worker_pid":2039901,"uncertain":false,"may_have_outstanding":false,"reads":16,"writes":0},{"phase":"test2_reset","worker_pid":2039903,"uncertain":false,"may_have_outstanding":false,"reads":17,"writes":1},{"phase":"test2_stage_ddr","worker_pid":2039904,"uncertain":false,"may_have_outstanding":false,"reads":52,"writes":52},{"phase":"test2_execute","worker_pid":2039905,"uncertain":false,"may_have_outstanding":false,"reads":134,"writes":83},{"phase":"test2_verify_ddr","worker_pid":2039906,"uncertain":false,"may_have_outstanding":false,"reads":16,"writes":0}]}
```

### Expanded 4-Kernel Complex Workload & Stress Suite (4 CUs $\times$ 4 Lanes = 16 Parallel Threads)

Verified end-to-end on the exact 4-CU RTL (`modular_multi_kv260_wrapper` + `modular_multi_core_top` + generated `modular_multi_core_tick` HLS IP) in Vivado XSim ([tests/rtl/modular_multi_core_tb.sv](../../tests/rtl/modular_multi_core_tb.sv)) and integrated into the supervised Kria KV260 runner (`modular_board_multi_cu` / `modular_board_multi_cu_aarch64`):

| Test | Kernel | Description | Retired / CU | Total Retired (4 CUs) | AXI4 Memory Ops | Cumulative XSim Cycles / Ticks | Status |
| --- | --- | --- | --- | --- | --- | --- | --- |
| **Test 1** | `sentinel_16t` | 16-Thread Parallel Sentinel Store (`DDR[tid] = 0x500 + tid`) | `6` | `24` | `16` stores | `117,612` cycles / `110` ticks | **PASS** |
| **Test 2** | `cuda_vector_add_16t` | 16-Thread Real Compiled Clang CUDA `vector_add` (`C[tid] = A[tid] + B[tid]`) | `24` | `96` | `96` loads + `16` stores | `519,190` cycles / `482` ticks | **PASS** |
| **Test 3** | `stencil_3tap_64` | 16-Thread 64-Element Grid-Stride 1D 3-Tap Stencil / Convolution (`OUT[i] = IN[i] + 2*IN[i+1] + IN[i+2]`, 4 loop iterations/thread, backward `BLT`) | `55` | `220` | `204` loads + `64` stores (`268` ops) | `1,503,872` cycles / `1,395` ticks | **PASS** |
| **Test 4** | `xorshift_hash_64` | 16-Thread 64-Element Nested-Loop 4-Round XORShift32 + Golden-Ratio Stream Cipher/Hash (`x ^= x<<13; x ^= x>>17; x ^= x<<5; x += 0x9E3779B9`, outer grid-stride loop $\times$ inner 4-round loop) | `188` | `752` | `80` loads + `64` stores (`144` ops) | `3,301,502` cycles / `3,050` ticks | **PASS** |
| **Total** | **4 Kernels** | **Full 4-CU 16-Thread Suite** | **`273` / CU** | **`1,092` warp instructions (`4,368` lane ops)** | **`464` AR/R + `160` AW/W/B = `624` AXI4 transactions** | **`3,301,502` cycles / `3,050` ticks** | **PASS** |

### Physical Kria KV260 Execution of All 4 Kernels (`kria-84`, 2 Consecutive Runs) — PASS

- Board: `ubuntu@kria-84` (`192.168.0.84`, `ZynqMP KV260 revB`, `Linux kria-84 5.15.0-1027-xilinx-zynqmp #31-Ubuntu SMP aarch64`)
- Runner SHA-256 (`modular_board_multi_cu_aarch64`): `05aa357e96b977a74713a0bf80056e8a76281f5db9c99b6c9847780f25e43707`
- Captured Physical Artifact: [docs/verification/modular_multi_4cu_4kernels_kria_2026-11-30.json](modular_multi_4cu_4kernels_kria_2026-11-30.json)
- Physical Results across **17 supervised sessions per run** (verified over **2 consecutive back-to-back runs** without reloading the bitstream, `snapshot_sequence = 2, 5, 8, 11` on Run 1 and `14, 17, 20, 23` on Run 2):
  - **Test 1 (`sentinel_16t`)**: `ok=true`, `polls=6`, `total_retired=24`, `cu_retired=[6,6,6,6]`, `cu_status=[2,2,2,2]`, `verified_words=16` (`1280..1295`).
  - **Test 2 (`cuda_vector_add_16t`)**: `ok=true`, `polls=24`, `total_retired=96`, `cu_retired=[24,24,24,24]`, `cu_status=[2,2,2,2]`, `verified_words=16` (`3000..3150`).
  - **Test 3 (`stencil_3tap_64`)**: `ok=true`, `polls=56`, `total_retired=220`, `cu_retired=[55,55,55,55]`, `cu_status=[2,2,2,2]`, `verified_words=64` (all 64 stencil elements verified in physical DDR at `0x60000900..0x600009FC`, first 16: `[424, 448, 468, 484, ..., 724]`).
  - **Test 4 (`xorshift_hash_64`)**: `ok=true`, `polls=112`, `total_retired=752`, `cu_retired=[188,188,188,188]`, `cu_status=[2,2,2,2]`, `verified_words=64` (all 64 4-round XORShift32 + Golden-Ratio cipher/hash elements verified in physical DDR at `0x60000D00..0x60000DFC`, first 16: `[3535818631, 3473320581, 3608568446, 1976460794, ..., 3965236999]`).
  - **`final_reset`**: `SOFTRESET` returns all 4 CUs to clean idle (`status=0`, `pending=0`), allowing immediate back-to-back re-execution (`RUN2_EXIT_CODE = 0`).

### End-to-End Host CUDA (`.cu`) $\rightarrow$ PTX32 $\rightarrow$ RV32I $\rightarrow$ 4-CU Physical Kria KV260 Pipeline (`kria-84`) — PASS

- Host Compiler: [scripts/compile_cuda_to_rv32.py](../../scripts/compile_cuda_to_rv32.py) (`clang-21 --cuda-device-only -m32 --cuda-gpu-arch=sm_70 -O2` $\rightarrow$ PTX32 $\rightarrow$ RV32I linear-scan lowering $\rightarrow$ `clang-21 --target=riscv32-unknown-elf -march=rv32i` + `ld.lld-21`)
- CUDA Showcase Source: [cuda_demo/gpgpu_kernels.cu](../../cuda_demo/gpgpu_kernels.cu)
- Generic 4-CU Supervised Launcher: `modular_cuda_launch` / `modular_cuda_launch_aarch64` ([driver/src/modular_cuda_launch.h](../../driver/src/modular_cuda_launch.h), [driver/src/modular_cuda_launch_flow.cpp](../../driver/src/modular_cuda_launch_flow.cpp))
- Single-Command Host Runner: [scripts/run_cuda_on_fpga.py](../../scripts/run_cuda_on_fpga.py)
- Captured Physical Artifact: [docs/verification/host_cuda_to_4cu_kria_2026-11-30.json](host_cuda_to_4cu_kria_2026-11-30.json)

| CUDA Kernel (`cuda_demo/gpgpu_kernels.cu`) | Compiled RV32I Words | Launch Geometry (`CFG_AUTOSEED`) | Retired / CU | Total Retired (4 CUs) | Physical Kria Polls | Verified DDR Output Words | Status |
| --- | --- | --- | --- | --- | --- | --- | --- |
| `vector_add` | `25` words | 4 blocks $\times$ 16 threads (`THREAD_BASES = 0, 16, 32, 48`) | `25` / block (`100` total/CU) | `400` (`100` $\times$ 4 blocks) | `108` (`27` / block) | `64 / 64` (`0` mismatches) | **PASS** |
| `saxpy_grid_stride` | `29` words | 1 block $\times$ 16 threads, 4 grid-stride loop iterations/thread | `62` | `248` | `62` | `64 / 64` (`0` mismatches) | **PASS** |
| `stencil_3tap_grid_stride` | `28` words | 1 block $\times$ 16 threads, 4 grid-stride loop iterations/thread (negative PTX offsets `[%r24+-8]`, `[%r24+-4]`) | `64` | `256` | `69` | `64 / 64` (`0` mismatches) | **PASS** |
| `xorshift32_grid_stride` | `51` words | 1 block $\times$ 16 threads, 4 grid-stride loop iterations/thread (unrolled 4-round XORShift32 + Golden-Ratio cipher) | `156` | `624` | `103` | `64 / 64` (`0` mismatches) | **PASS** |

### Rodinia CUDA Benchmark Suite (16 Kernels) & Multi-Hop BFS Campaign on 4-CU Physical Kria KV260 (`kria-84`) — PASS

- Rodinia CUDA Source: [cuda_demo/rodinia_kernels.cu](../../cuda_demo/rodinia_kernels.cu)
- Single-Command Runner: `python3 scripts/run_cuda_on_fpga.py --all-rodinia --bfs-campaign --target both`
- Captured Physical Artifacts:
  - [docs/verification/rodinia_full_4cu_kria_2026-11-30.json](rodinia_full_4cu_kria_2026-11-30.json)
  - [docs/verification/rodinia_4cu_kria_2026-11-30.json](rodinia_4cu_kria_2026-11-30.json)

#### Part A: 16 Rodinia CUDA Kernels (6 BFS Graph Variants + 10 Core Rodinia Domains)

| # | Rodinia Benchmark / Variant | CUDA Kernel (`cuda_demo/rodinia_kernels.cu`) | Compiled RV32I Words | Retired / CU | Total Retired (4 CUs) | Physical Kria Polls | Verified DDR Regions / Words | Status |
| --- | --- | --- | --- | --- | --- | --- | --- | --- |
| 1 | **BFS — Kernel 1 (1-Edge Push)** | `rodinia_bfs_step` | `60` words | `165` | `660` | `163` | `3` regions / `192` words (`0` mismatches) | **PASS** |
| 2 | **BFS — Kernel 2 (Mask/Visited Commit)** | `rodinia_bfs_mask_update` | `40` words | `97` | `388` | `92` | `3` regions / `192` words (`0` mismatches) | **PASS** |
| 3 | **BFS — 2-Edge CSR Frontier Push** | `rodinia_bfs_push_2edge` | `86` words | `260` | `1,040` | `252` | `3` regions / `192` words (`0` mismatches) | **PASS** |
| 4 | **BFS — Bottom-Up / Pull (2-Parent)** | `rodinia_bfs_pull_2parent` | `95` words | `293` | `1,172` | `241` | `2` regions / `128` words (`0` mismatches) | **PASS** |
| 5 | **BFS — Shortest-Path Parent Tree** | `rodinia_bfs_parent_tree` | `69` words | `195` | `780` | `194` | `4` regions / `256` words (`0` mismatches) | **PASS** |
| 6 | **BFS / SSSP — Weighted Bellman-Ford** | `rodinia_bfs_weighted_relax` | `59` words | `158` | `632` | `156` | `3` regions / `192` words (`0` mismatches) | **PASS** |
| 7 | **HotSpot (1D Thermal Diffusion)** | `rodinia_hotspot_1d` | `40` words | `94` | `376` | `93` | `1` region / `64` words (`0` mismatches) | **PASS** |
| 8 | **Needleman-Wunsch (DNA Wavefront)** | `rodinia_nw_anti_diagonal` | `54` words | `132` | `528` | `118` | `1` region / `64` words (`0` mismatches) | **PASS** |
| 9 | **Gaussian Elimination (Fan2 Row/RHS)** | `rodinia_gaussian_fan2` | `51` words | `114` | `456` | `115` | `2` regions / `128` words (`0` mismatches) | **PASS** |
| 10 | **PathFinder (Shortest-Path DP)** | `rodinia_pathfinder_dynprog` | `44` words | `110` | `440` | `99` | `1` region / `64` words (`0` mismatches) | **PASS** |
| 11 | **SRAD (Speckle Anisotropic Diffusion)** | `rodinia_srad_speckle` | `60` words | `162` | `648` | `148` | `1` region / `64` words (`0` mismatches) | **PASS** |
| 12 | **Backpropagation (Momentum Weight Adjust)** | `rodinia_backprop_weight_adjust` | `51` words | `114` | `456` | `111` | `2` regions / `128` words (`0` mismatches) | **PASS** |
| 13 | **K-Means (2D L1 Cluster Assignment)** | `rodinia_kmeans_assign_2d` | `64` words | `172` | `688` | `133` | `2` regions / `128` words (`0` mismatches) | **PASS** |
| 14 | **k-Nearest Neighbors (3D L1 Distance)** | `rodinia_knn_distance_l1` | `52` words | `127` | `508` | `109` | `1` region / `64` words (`0` mismatches) | **PASS** |
| 15 | **LUD (LU Schur Perimeter Update)** | `rodinia_lud_perimeter_update` | `42` words | `96` | `384` | `90` | `1` region / `64` words (`0` mismatches) | **PASS** |
| 16 | **LavaMD (Short-Range Pair Force)** | `rodinia_lavamd_pair_force` | `45` words | `105` | `420` | `93` | `1` region / `64` words (`0` mismatches) | **PASS** |
| **Total** | **All 16 Rodinia Kernels** | **`912` words** | **`2,394` / CU** | **`9,576` warp insts (`38,304` lane ops)** | **`2,207` polls** | **`31` regions / `1,984` words (`0` mismatches)** | **PASS** |

#### Part B: Multi-Hop Iterative BFS Convergence Campaign (`rodinia_bfs_push_2edge` $\leftrightarrow$ `rodinia_bfs_mask_update`)

| Graph Topology (`N = 64` nodes) | BFS Hops to Convergence | Physical Kria Kernel Launches | Total Retired on Kria (4 CUs) | Total Kria Polls | Nodes Visited | Final Distance Histogram (`cost -> count`) | Verified DDR Words | Status |
| --- | --- | --- | --- | --- | --- | --- | --- | --- |
| `layered_pipeline_4level` | `4` hops | `8` launches (`4` $\times$ K1 + `4` $\times$ K2) | `5,712` | `1,419` | `64 / 64` | `{0: 16, 1: 16, 2: 16, 3: 16}` | `1,536` (`0` mismatches) | **PASS** |
| `binary_tree_fanout` | `3` hops | `6` launches (`3` $\times$ K1 + `3` $\times$ K2) | `4,284` | `1,048` | `32 / 64` | `{0: 8, 1: 16, 2: 8}` | `1,152` (`0` mismatches) | **PASS** |
| `diamond_shortcuts_dag` | `4` hops | `8` launches (`4` $\times$ K1 + `4` $\times$ K2) | `5,712` | `1,366` | `32 / 64` | `{0: 8, 1: 12, 2: 8, 3: 4}` | `1,536` (`0` mismatches) | **PASS** |
| `grid_2d_8x8_wavefront` | `2` hops | `4` launches (`2` $\times$ K1 + `2` $\times$ K2) | `2,856` | `702` | `16 / 64` | `{0: 8, 1: 8}` | `768` (`0` mismatches) | **PASS** |
| **Total BFS Campaign** | **`13` hops** | **`26` Kria launches** | **`18,564` warp insts (`74,256` lane ops)** | **`4,535` polls** | **4 Topologies** | **Full Frontier Convergence (`mask == 0`)** | **`4,992` words (`0` mismatches)** | **PASS** |

### RV32IM + `SW.COND` + 1024-Word Program Store Architecture Upgrade on Physical Kria KV260 (`kria-84`) — PASS

- Date: 2026-11-30 15:25 UTC
- Branch: `feat/arch-roadmap-rv32im`
- Hardware & Compiler Upgrades:
  - **P1**: Per-CU Program Store expanded $4\times$ from `256` words (`1 KB`) to `1,024` words (`4 KB`, byte PC `0x000..0xFFC`).
  - **P2**: Native synthesizable `RV32M` integer multiply/divide/remainder (`MUL`, `MULH`, `MULHSU`, `MULHU`, `DIV`, `DIVU`, `REM`, `REMU`, opcode `0x33`, `funct7 = 0x01`) across all 4 SIMD lanes per CU.
  - **P3**: Custom opcode `0x2B` (`SW.COND rs2, imm(rs1)`, `funct3 = 0x2`) predicated conditional lane store (`mem_mask[l] = (rs1[l] != 0)`), eliminating read-modify-write memory races for inactive SIMD lanes.
  - **P7**: Host CUDA-to-RV32IM compiler ([scripts/compile_cuda_to_rv32.py](../../scripts/compile_cuda_to_rv32.py)) extended with `--march rv32im`, PTX `cvt.*` integer casts, sub-word global loads (`ld.global.u8/s8/u16/s16`), and 2D/3D grid/block indexing (`tid.y/z`, `ctaid.y/z`, `ntid.y/z`).
- Bitstream: `modular_multi_kv260.bit.bin`
- Bitstream SHA-256: `c51ae7fa3bfd74082b2c8e8b0c070a8ef092a6b417725de8da67d45341f4680a`
- Launcher SHA-256 (`modular_cuda_launch_aarch64`): `53fd00a86b8e99ff852a7e828014a6c66dd008f9be7fc914ccb6f7611244f72c`
- Vivado Implementation Summary (`xck26-sfvc784-2LV-c`, 100 MHz):
  - `WNS = +0.127 ns`, `WHS = +0.010 ns`, `40,455 / 40,455` nets routed, `0` routing errors, `0` DRC errors, `0` blackboxes
  - Utilization: `21,111` CLB LUTs (`18.03%`), `22,773` CLB Registers (`9.72%`), `28` RAMB36 (`19.44%`), `4` DSP48E2 (`0.32%`)
- Captured Physical Artifact: [docs/verification/rv32im_4cu_kria_2026-11-30.json](rv32im_4cu_kria_2026-11-30.json)
- Regression Status: All **24** CUDA kernels (`4` Demo + `16` Rodinia + `4` RV32IM/`SW.COND`) passed on physical Kria KV260 silicon with **`0` DDR mismatches**.

| # | RV32IM / `SW.COND` Benchmark | CUDA Kernel ([cuda_demo/rv32im_kernels.cu](../../cuda_demo/rv32im_kernels.cu)) | Features Exercised | Compiled RV32IM Words | Retired / CU | Total Retired (4 CUs) | Physical Kria Polls | Verified DDR Regions / Words | Status |
| --- | --- | --- | --- | --- | --- | --- | --- | --- | --- |
| 1 | **Sub-Word Dot-Product GEMV** | `rv32im_int32_gemv_row` | `MUL`, `ld.global.s8/u8`, `cvt.s32.s16` | `66` words | `264` (`66` $\times$ 4 blocks) | `1,056` | `299` | `1` region / `64` words (`0` mismatches) | **PASS** |
| 2 | **True 3D Euclidean $L_2^2$ kNN** | `rv32im_euclidean_knn_3d` | `MUL` (`dx*dx + dy*dy + dz*dz`) | `39` words | `156` (`39` $\times$ 4 blocks) | `624` | `175` | `1` region / `64` words (`0` mismatches) | **PASS** |
| 3 | **Signed/Unsigned Div/Rem + Hash Mix** | `rv32im_hash_divrem_mix` | `DIV`, `DIVU`, `REM`, `REMU`, `MUL` | `65` words | `260` (`65` $\times$ 4 blocks) | `1,040` | `274` | `5` regions / `320` words (`0` mismatches) | **PASS** |
| 4 | **Predicated Multi-Edge BFS Push** | `rv32im_bfs_predicated_push` | Custom `SW.COND` (`0x2B`), `MUL` | `93` words | `372` (`93` $\times$ 4 blocks) | `1,488` | `289` | `3` regions / `192` words (`0` mismatches) | **PASS** |
| **Total** | **All 4 RV32IM + `SW.COND` Kernels** | **`263` words** | **`P1 + P2 + P3 + P7`** | **`263` words** | **`1,052` / CU** | **`4,208` warp insts (`16,832` lane ops)** | **`1,037` polls** | **`10` regions / `640` words (`0` mismatches)** | **PASS** |

#### Part C: High-Volume Physical Stress Campaign (`N = 256`, 16 Blocks/Kernel, `567`-Word `P1` Mega-Pipeline, `P7` Sub-Word/2D Conv, & `P3` Non-Partitioned Cross-Lane BFS)

- Single-Command Runner: `python3 scripts/run_cuda_on_fpga.py --all-rv32im --rv32im-stress-campaign --n 256 --target both`
- Captured Physical Artifact: [docs/verification/rv32im_stress_4cu_kria_2026-11-30.json](rv32im_stress_4cu_kria_2026-11-30.json)
- Key Stress Milestones Verified on Physical Kria KV260 Silicon (`kria-84`):
  - **P1 (`1,024`-Word Program Store Over-256-Word Stress)**: `rv32im_mega_pipeline_stress` compiles to **`567` RV32IM instruction words (`2,268` bytes)**—more than **$2.2\times$ the legacy `256`-word (`1 KB`) limit**—and executes across 16 consecutive 16-thread block launches (`36,288` retired warp instructions = `145,152` lane operations) with **`0` mismatches**.
  - **P7 (`ld.global.u8/s8/u16/s16` + 2D Indexing + `bfe.u32`) + P2 (`MUL`/`DIV`/`REM`) + P3 (`SW.COND`)**: `rv32im_subword_2d_conv_quant` (`82` words) exercises signed and unsigned 8-bit and 16-bit global loads, 2D thread/block coordinates (`tid.y`, `ctaid.y`, `ntid.y`), signed quantization division/remainder (`acc / -7`, `acc % -7`), and predicated `SW.COND` outlier flagging across `256` elements (`16` blocks) with **`0` mismatches**.
  - **P3 (`SW.COND` Cross-Lane / Cross-CU Non-Partitioned BFS Convergence)**: Unlike legacy branchless read-modify-write BFS (`rodinia_bfs_push_2edge`), which required lane-partitioned edges (`target % 16 == i % 16`) so inactive threads wouldn't overwrite active neighbor updates, `rv32im_bfs_predicated_push` uses hardware `SW.COND` (`0x2B`) so inactive stores are true hardware no-ops (`mem_req_valid = 0`). Tested across **4 non-partitioned cross-lane/cross-CU graph topologies** (`30` BFS hops, `150` physical Kria block launches, `56,280` retired warp instructions, `11,520` verified DDR words) to 100% 64/64 node reachability with **`0` mismatches**.

| # | High-Volume Stress Kernel (`N = 256`, 16 Blocks $\times$ 16 Threads) | Features Stressed | Compiled RV32IM Words | Retired / CU (16 Blocks) | Total Retired on Kria (4 CUs) | Physical Kria Polls | Verified DDR Regions / Words | Status |
| --- | --- | --- | --- | --- | --- | --- | --- | --- |
| 1 | `rv32im_int32_gemv_row` | `P2` (`MUL`) + `P7` (`cvt.s32.s16`) | `66` words | `1,056` | `4,224` | `1,180` | `1` region / `256` words (`0` mismatches) | **PASS** |
| 2 | `rv32im_euclidean_knn_3d` | `P2` (`MUL` $L_2^2$ 3D distance) | `39` words | `624` | `2,496` | `683` | `1` region / `256` words (`0` mismatches) | **PASS** |
| 3 | `rv32im_hash_divrem_mix` | `P2` (`DIV`, `DIVU`, `REM`, `REMU`, `MUL`) | `65` words | `1,040` | `4,160` | `1,109` | `5` regions / `1,280` words (`0` mismatches) | **PASS** |
| 4 | `rv32im_bfs_predicated_push` | `P3` (`SW.COND` `0x2B` multi-edge push) | `93` words | `1,488` | `5,952` | `1,137` | `3` regions / `768` words (`0` mismatches) | **PASS** |
| 5 | `rv32im_subword_2d_conv_quant` | `P7` (`ld.global.u8/s8/u16/s16`, 2D `tid.y/ctaid.y/ntid.y`) + `P2` (`MUL`, `DIV`, `REM`) + `P3` (`SW.COND`) | `82` words | `1,312` | `5,248` | `1,202` | `2` regions / `512` words (`0` mismatches) | **PASS** |
| 6 | `rv32im_mega_pipeline_stress` | **`P1` (`567` words $> 256$-word limit)** + 12-stage unrolled `P2` (`MUL`, `MULH`, `MULHU`, `DIV`, `DIVU`, `REM`, `REMU`) + `P3` (`SW.COND`) | **`567` words (`2,268` B)** | `9,072` | **`36,288`** | `4,835` | `3` regions / `768` words (`0` mismatches) | **PASS** |
| **Total** | **All 6 High-Volume Stress Kernels (`96` Kria Block Launches)** | **`P1 + P2 + P3 + P7`** | **`912` words** | **`14,592` / CU** | **`58,368` warp insts (`233,472` lane ops)** | **`10,146` polls** | **`15` regions / `3,840` words (`0` mismatches)** | **PASS** |

| Non-Partitioned Cross-Lane BFS Topology (`target % 16 != i % 16`, `N = 64`) | Cross-Lane / Cross-CU Edge Pattern | BFS Hops to Full Convergence | Physical Kria Block Launches | Total Retired on Kria (4 CUs) | Physical Kria Polls | Nodes Visited | Final Distance Histogram (`cost -> count`) | Verified DDR Words | Status |
| --- | --- | --- | --- | --- | --- | --- | --- | --- | --- |
| `cross_lane_ring_shift` | `(i + 1) % 64` and `(i + 5) % 64` from 4 roots (`0, 16, 32, 48`) | `7` hops | `35` (`28` K1 + `7` K2) | `13,132` | `2,671` | `64 / 64` | `{0: 4, 1: 8, 2: 12, 3: 16, 4: 12, 5: 8, 6: 4}` | `2,688` (`0` mismatches) | **PASS** |
| `cross_cu_butterfly_perm` | `(i ^ 13) % 64` and `(i + 17) % 64` from 4 roots (`0, 1, 2, 3`) | `8` hops | `40` (`32` K1 + `8` K2) | `15,008` | `3,037` | `64 / 64` | `{0: 4, 1: 8, 2: 10, 3: 13, 4: 14, 5: 11, 6: 3, 7: 1}` | `3,072` (`0` mismatches) | **PASS** |
| `non_partitioned_mesh_2d` | `(i + 1) % 64` and `(i + 9) % 64` from 8 column roots | `8` hops | `40` (`32` K1 + `8` K2) | `15,008` | `3,040` | `64 / 64` | `{0: 8, 1: 8, 2: 8, 3: 8, 4: 8, 5: 8, 6: 8, 7: 8}` | `3,072` (`0` mismatches) | **PASS** |
| `scrambled_expander_digraph` | `(3*i + 7) % 64` and `(i + 19) % 64` from 2 seeds (`0, 31`) | `7` hops | `35` (`28` K1 + `7` K2) | `13,132` | `2,648` | `64 / 64` | `{0: 2, 1: 4, 2: 7, 3: 13, 4: 19, 5: 16, 6: 3}` | `2,688` (`0` mismatches) | **PASS** |
| **Total `SW.COND` BFS Stress** | **4 Non-Partitioned Cross-Lane Topologies** | **`30` hops** | **`150` Kria block launches** | **`56,280` warp insts (`225,120` lane ops)** | **`11,396` polls** | **`256 / 256` (`100%`)** | **Zero Cross-Lane RMW Races (`SW.COND`)** | **`11,520` words (`0` mismatches)** | **PASS** |

---

## Historical Legacy Deployment Report — 2026-09-06

- Date: 2026-09-06 21:29 UTC
- Source commit: `fc2703867056e2d06cff69bef3dc0feeb5f00b22`
- Source tree: DIRTY
- Board: ubuntu@kria
- Model: ZynqMP KV260 revB
- Kernel: Linux kria 5.15.0-1027-xilinx-zynqmp #31-Ubuntu SMP Wed Feb 21 04:33:09 UTC 2024 aarch64 aarch64 aarch64 GNU/Linux
- Command line:  root=LABEL=writable rootwait earlycon console=ttyPS1,115200 console=tty1 clk_ignore_unused uio_pdrv_genirq.of_id=generic-uio xilinx_tsn_ep.st_pcp=4 cma=1000M 
- Bitstream: gpgpu_system_wrapper.bit.bin
- Bitstream SHA-256: `bc57970e19d00e2d192a7c5d4d9b17c4f35eccb56960f1b8a64fdecedbf88835`
- Kernel ELF: kria_sentinel_ddr.elf
- Kernel SHA-256: `434cd6a87598b0b34cda9f058002aac7b7c310d65dbd757f0eb423224a86a387`
- Test: kria_first_kernel_test
- Test SHA-256: `e1821840edb4c1cf8a1a23e9b68451aa3ecc41d7a61a34d04f0ca533ac9ba3c4`
- Hardware metadata: gpgpu_system.hwh
- Hardware metadata SHA-256: `5cf1a53d24da6a68f2654a11bc7295f27315d22288a5f837ae7fb59523312261`
- Required marker: `PASS: KRIA_FIRST_KERNEL`
- Result: **FAILED**

## Test output

```
Time taken to load BIN is 136.000000 Milli Seconds

BIN FILE loaded through FPGA manager successfully

KRIA_FIRST_KERNEL region=ddr physical_base=0x60000000 result_offset=0x00010000
mapped scheduler-control [0xa0000000,0xa0001000)
mapped scheduler-pointers [0xa0010000,0xa0011000)
mapped memory-control [0xa0020000,0xa0021000)
mapped scheduler-status [0xa0030000,0xa0031000)
mapped ddr [0x60000000,0x64000000)
PT_LOAD vaddr=0x60000000 filesz=24 memsz=24 readback=OK
program=0x60000000 words=6 regs=0x60100000 result=0x60010000 poison=0xdeadbeef
control after launch scheduler_ap=0x00000001 start_r=0x00000001 memory_ap=0x00000081 status=0x00098fd1
status ready_seen=0 busy_seen=1 done=0 fault=0 elapsed_ms=10001 actual=0xdeadbeef final_status=0x00098fd1
FAIL: KRIA_FIRST_KERNEL expected=0x47504750 actual=0xdeadbeef done=0 fault=0
Connection to 192.168.0.83 closed.
```
