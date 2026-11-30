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
