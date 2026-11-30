# Chapter 1: Executive Summary & System Architecture Overview

**Book**: *Open RISC-V 4-CU GPGPU on Kria KV260: Complete Hardware & Software Implementation Specification*  
**Architecture Identifier**: `MCS1` (`0x4D435301`) — Version `1.4` (`0x00010004`)  
**Target Silicon**: AMD/Xilinx Zynq UltraScale+ MPSoC (`xck26-sfvc784-2LV-c`, Kria KV260 Vision AI Starter Kit)

---

## 1.1 Purpose & Scope of this Specification

This book provides a complete, bit-accurate, clean-room hardware and software engineering specification for the **Open RISC-V 4-CU GPGPU (`MCS1` v1.4)**. The document is structured so that any competent FPGA architect, RTL designer, HLS engineer, or systems compiler developer can independently reproduce the entire accelerator stack—from C++/HLS compute pipelines and Verilog AXI4 shell wrappers down to the PTX-to-RV32 compiler backend and Linux user-space `/dev/mem` runtime—from scratch on an AMD/Xilinx Zynq UltraScale+ MPSoC (`xck26-sfvc784-2LV-c`) or any compatible AXI4-capable FPGA platform.

### Scope of Coverage

1. **Cycle- and Bit-Accurate Microarchitecture**: Complete behavioral and structural definitions for the 4-Compute-Unit (4-CU) $\times$ 4-SIMD-lane processor array, non-overlapping 5-stage (`IF` $\rightarrow$ `ID` $\rightarrow$ `EX` $\rightarrow$ `MEM` $\rightarrow$ `WB`) SIMT execution engine, internal 160-bit memory request and 128-bit memory response packet protocols, round-robin memory arbitration, and exact-tag response routing.
2. **Instruction Set Architecture (ISA)**: Full bit-level encodings and operational semantics for the supported 32-bit RISC-V base integer instruction set (`RV32I`), standard integer multiply/divide extension (`RV32M`), uniform warp control transfer, serialized multi-lane global memory load/store (`LW`/`SW`), and custom GPGPU kernel termination (`HALT` / `0x0000302B`).
3. **RTL Shell & Bus Interfacing**: Pin-accurate Verilog specifications for the AXI4-Lite slave control plane (`S_AXI`), AXI4 master DDR4 data plane (`M_AXI`), dual-aperture host address decoder, committed instruction RAM (`modular_program_store`), hardware thread autoseeder (`CFG_AUTOSEED`), and `ap_ctrl_hs` HLS tick sequencer (`modular_multi_core_adapter`).
4. **Programming Model, Compiler, and Host Runtime**: Complete Application Binary Interface (ABI) register conventions (`x0..x31`), physical DDR4 memory layout (`0x6000_0000..0x63FF_FFFF`), CUDA-to-PTX-to-RV32 lowering algorithms (including branchless `selp` predication to avoid SIMT divergence faults), and deterministic host launch/relaunch protocols.

### Architectural Design Philosophy

Unlike complex out-of-order GPU designs that obscure execution behavior behind speculative caches, coalescing queues, and opaque hardware schedulers, the `MCS1` v1.4 architecture prioritizes **strict determinism, architectural inspectability, and hardware-enforced safety**:

- **Non-Overlapped 5-Stage Warp Execution**: At most one pipeline stage is active per CU at any tick, eliminating read-after-write (RAW), write-after-write (WAW), and write-after-read (WAR) register hazards without complex forwarding networks or stall matrix logic.
- **Strict Fault Containment**: Every illegal opcode, unaligned memory address, out-of-aperture physical DDR access, AXI bus error, instruction fetch overrun, or intra-warp branch divergence immediately halts the offending CU and latches an exact architectural fault code (`CoreFault` and `MemoryFault`).
- **Zero-Cache Coherent/Non-Coherent Direct DDR4 Access**: Global memory instructions (`LW`/`SW`) translate directly into single-beat 32-bit AXI4 transactions (`AWSIZE=2`, `ARSIZE=2`, `LEN=0`) bounded by a hardware aperture guard (`0x6000_0000..0x63FF_FFFF`), ensuring predictable memory visibility between the ARM Cortex-A53 host and the 4 GPGPU Compute Units.

---

## 1.2 Architectural Identity & Constants

Software drivers and diagnostic utilities identify and validate the presence of the `MCS1` v1.4 hardware shell before issuing any commands by reading a fixed set of read-only discovery registers and verifying canonical completion states.

### Table 1-1: Hardware Discovery, Capability, and Completion Constants

| Symbolic Constant | Hexadecimal Value | ASCII / Decoded Meaning | Register Offset | Source RTL Module |
| :--- | :--- | :--- | :--- | :--- |
| **`CSR_ID`** | `0x4D435301` | `"MCS1"` (`0x4D`='M', `0x43`='C', `0x53`='S', `0x01`=Rev 1) | `0xA000_0000` | `modular_multi_core_adapter.v` |
| **`CSR_VERSION`** | `0x00010004` | Major Version `1` (`[31:16]=0x0001`), `4` CUs (`[15:0]=0x0004`) | `0xA000_0004` | `modular_multi_core_adapter.v` |
| **`CSR_CAPS`** | `0x0004000F` | `4` SIMD Lanes/CU (`[19:16]=0x4`), `4` Active CUs (`[3:0]=0xF`) | `0xA000_0008` | `modular_multi_core_adapter.v` |
| **`LOADER_ID`** | `0x4C445231` | `"LDR1"` (`0x4C`='L', `0x44`='D', `0x52`='R', `0x31`='1') | `0xA000_0100` | `modular_host_backend.v` |
| **`DONE_STATUS`** | `0x00000F06` | `any_busy=0`, `all_halted=1`, `enabled=1`, `s_done=0xF`, `s_fault=0x0` | `0xA000_000C` | `modular_multi_core_adapter.v` |
| **`DEFAULT_WORK`** | `0x000FFFFF` | `cu_mask=0xF` (`[19:16]`), `lane_masks=0xFFFF` (`[15:0]`, 16 threads) | `0xA000_002C` | `modular_multi_core_adapter.v` |
| **`INST_HALT`** | `0x0000302B` | Custom GPGPU kernel exit instruction (`opcode=0x2B`, `funct3=3`) | Instruction RAM | `rv_core.h` |

### Bit-Level Breakdown of Canonical `DONE_STATUS` (`0x0000_0F06`)

When all four Compute Units successfully execute the `HALT` (`0x0000302B`) instruction without encountering a core or memory fault, reading `CSR_STATUS` (`0xA000_000C`) yields `0x0000_0F06`:

- `Bit [0]` (`any_busy`) = `1'b0` (All 4 CUs have transitioned `running` $\rightarrow$ `0`)
- `Bit [1]` (`all_halted`) = `1'b1` (All active CUs have asserted `halted == 1`)
- `Bit [2]` (`enabled`) = `1'b1` (`CSR_ENABLE` remains asserted)
- `Bits [7:3]` = `5'b00000` (Reserved `0`)
- `Bits [11:8]` (`s_done[3:0]`) = `4'b1111` (`0xF` — `CU0`, `CU1`, `CU2`, and `CU3` completed cleanly)
- `Bits [15:12]` (`s_fault[3:0]`) = `4'b0000` (`0x0` — Zero hardware faults across all 4 CUs)
- `Bits [31:16]` = `16'h0000` (Reserved `0`)

---

## 1.3 High-Level System Topology

The system is partitioned across the Zynq UltraScale+ Processing System (`PS8`, quad-core ARM Cortex-A53 running Ubuntu Linux) and the Programmable Logic (`PL`, clocked at a unified `100 MHz` from `pl_clk0`).

### Figure 1-1: Full System Block Diagram (PS8 Host, AXI Interconnects, and PL Hierarchy)

```text
+==========================================================================================+
|                 ZYNQ ULTRASCALE+ MPSoC PROCESSING SYSTEM (PS8 - ARM Cortex-A53)          |
|                                                                                          |
|  +-----------------------------------+          +-------------------------------------+  |
|  | Linux Host Driver / CUDA Launcher |          |  PS DDR4 Memory Controller (2 GiB)  |  |
|  |  - compile_cuda_to_rv32.py        |          |  Reserved GPGPU Physical Aperture:  |  |
|  |  - modular_cuda_launch (/dev/mem) |          |  0x6000_0000 .. 0x63FF_FFFF (64MiB) |  |
|  |  - UIO Interrupt (/dev/uio4)      |          |   - 0x6000_0300: Kernel Param Block |  |
|  +-----------------+-----------------+          |   - 0x6000_0400+: Device Buffers    |  |
|                    |                            +------------------+------------------+  |
|                    | M_AXI_HPM0_FPD                                ^ S_AXI_HP0_FPD       |
|                    | (AXI4-Lite Control Plane)                     | (AXI4 Data Plane)   |
|                    | Base: 0xA000_0000 (64 KiB)                    | 32-bit, Single-Beat |
+====================|===============================================|=====================+
                     | s_axi_*                                       | m_axi_*
                     v                                               v
+==========================================================================================+
| PROGRAMMABLE LOGIC (PL) — modular_multi_kv260_wrapper.v (Single 100 MHz Clock: aclk)     |
|                                                                                          |
|  Address Filter: s_axi_awaddr/araddr[31:16] == 16'hA000 -> 0x0000_xxxx else 0xFFFF_xxxx  |
|                                                                                          |
|  +------------------------------------------------------------------------------------+  |
|  | modular_multi_core_top.v (Parameterized Shell: PROGRAM_WORDS=1024, BASE_PC=0x0)    |  |
|  |                                                                                    |  |
|  |  +------------------------+     host_req / host_rsp     +-----------------------+  |  |
|  |  |  modular_axil_bridge   | <=========================> | modular_host_backend  |  |  |
|  |  | (AXI4-Lite Slave FSM)  |                             |  0x000..0x0FC -> CSR  |  |  |
|  |  +------------------------+                             |  0x100..0x11C -> LDR1 |  |  |
|  |                                                         +-----+-----------+-----+  |  |
|  |                                             system_req/rsp    |           |        |  |
|  |                                       +-----------------------+           |        |  |
|  |                                       |                      load_valid   |        |  |
|  |                                       v                                   v        |  |
|  |  +--------------------------------------------------------+   +-----------------+  |  |
|  |  |              modular_multi_core_adapter.v              |   |     modular_    |  |  |
|  |  |  - CSR Bank (0x00..0x84) & Sequence Command Validator  |   |  program_store  |  |  |
|  |  |  - 4-Tick Hardware Thread Autoseeder (CFG_AUTOSEED)    |   |  ("LDR1" RAM)   |  |  |
|  |  |  - Round-Robin Instruction Fetch Arbiter (CU0..CU3)    |<=>|  256/1024 Words |  |  |
|  |  |  - HLS Tick Sequencer (IDLE -> START -> RUN -> COMMIT) |   |  + Valid Bitmap |  |  |
|  |  +---------------------------+----------------------------+   +-----------------+  |  |
|  |                              | ap_ctrl_hs                                          |  |
|  |                              v                                                     |  |
|  |  +------------------------------------------------------------------------------+  |  |
|  |  |        modular_multi_core_tick (Vitis HLS Generated Compute Cluster)         |  |  |
|  |  |                                                                              |  |  |
|  |  |  +----------------+  +----------------+  +----------------+  +------------+  |  |  |
|  |  |  | CoreState<4>   |  | CoreState<4>   |  | CoreState<4>   |  |CoreState<4>|  |  |  |
|  |  |  |      CU0       |  |      CU1       |  |      CU2       |  |    CU3     |  |  |  |
|  |  |  | 4 SIMD Lanes   |  | 4 SIMD Lanes   |  | 4 SIMD Lanes   |  |4 SIMD Lanes|  |  |  |
|  |  |  | 128x32b Regs   |  | 128x32b Regs   |  | 128x32b Regs   |  |128x32b Regs|  |  |  |
|  |  |  | IF-ID-EX-MEM-WB|  | IF-ID-EX-MEM-WB|  | IF-ID-EX-MEM-WB|  |IF-ID-EX-.. |  |  |  |
|  |  |  +-------+--------+  +-------+--------+  +-------+--------+  +-----+------+  |  |  |
|  |  |          |                   |                   |                 |         |  |  |
|  |  |          +-------------------+---------+---------+-----------------+         |  |  |
|  |  |                                        |                                     |  |  |
|  |  |          +-----------------------------v------------------------------+      |  |  |
|  |  |          | Stateful Round-Robin Memory Request Arbiter (rr_ptr[1:0])  |      |  |  |
|  |  |          | & Exact-Tag Response Router (CU / Warp / Lane / Epoch / Tx)|      |  |  |
|  |  |          +-----------------------------+------------------------------+      |  |  |
|  |  +----------------------------------------|-------------------------------------+  |  |
|  |                                           | 160-bit RequestBits / 128-bit RspBits  |  |
|  |                                           v                                        |  |
|  |  +------------------------------------------------------------------------------+  |  |
|  |  |                         modular_axi_memory.v                                 |  |  |
|  |  |  - Hardware Aperture Guard: [0x6000_0000 .. 0x63FF_FFFF]                     |  |  |
|  |  |  - Single-Beat 32-bit AXI4 Master FSM (IDLE->WRITE_AW_W->WRITE_B / READ_AR_R)|  |  |
|  |  +------------------------------------------------------------------------------+  |  |
|  +------------------------------------------------------------------------------------+  |
+==========================================================================================+
```

### Subsystem Roles and Dataflow

1. **PS8 Host & `M_AXI_HPM0_FPD` Control Plane (`0xA000_0000`)**:
   - The ARM Cortex-A53 host interacts with the PL accelerator over the High-Performance Master port `M_AXI_HPM0_FPD`, mapped at physical address `0xA000_0000`.
   - In `modular_multi_kv260_wrapper.v`, incoming 32-bit AXI4-Lite addresses (`s_axi_awaddr`, `s_axi_araddr`) are checked against `addr[31:16] == 16'hA000`. Matching addresses are translated to local shell offsets `{16'h0000, addr[15:0]}`; non-matching upper bits are mapped to `{16'hFFFF, addr[15:0]}` so downstream decode logic deterministically returns `AXI_DECERR` (`2'b11`).
2. **`modular_axil_bridge` & `modular_host_backend`**:
   - `modular_axil_bridge` decouples AXI4-Lite channel timing into a clean single-outstanding internal request/response bus (`host_req_*` / `host_rsp_*`).
   - `modular_host_backend` partitions the local address space into two distinct apertures:
     - **`0x0000 .. 0x00FC` (`256 B`)**: Routed to `modular_multi_core_adapter` (`system_req_*`) for CSR access, register seeding, kernel launch, and telemetry readback.
     - **`0x0100 .. 0x011C` (`32 B`)**: Decoded internally by `modular_host_backend` to drive the `modular_program_store` loader interface (`load_valid`, `load_opcode`, `load_address`, `load_data`, `load_words`).
3. **`modular_program_store` (`"LDR1"`)**:
   - Maintains the synchronous instruction array (`ram[0 .. WORDS-1]`) and per-word validity bitmap (`word_valid[0 .. WORDS-1]`).
   - Enforces strict mutual exclusion: host program modifications (`CLEAR`, `WRITE_WORD`, `COMMIT`) are rejected with `LOAD_ERR_BUSY` whenever `engine_busy == 1`, and instruction fetches from the CUs are faulted (`instruction_fault = 1` $\rightarrow$ `CORE_FETCH`) if the store is not `committed` or if the fetch address falls outside `[BASE_PC, BASE_PC + image_words*4)`.
4. **`modular_multi_core_adapter` & `modular_multi_core_tick`**:
   - Bridges the event-driven RTL shell to the Vitis HLS generated compute cluster (`modular_multi_core_tick`).
   - Because `multiCoreSystemTick` is synthesized as an `ap_ctrl_hs` transaction block that computes one logical system transition (`state` $\rightarrow$ `next_state`) per invocation, `modular_multi_core_adapter` sequences each tick through `TICK_IDLE` $\rightarrow$ `TICK_START` $\rightarrow$ `TICK_RUN` $\rightarrow$ `TICK_COMMIT`, latching all 4 CUs' updated architectural state vectors (`2520 bits` per CU) atomically on `TICK_COMMIT`.
5. **`modular_axi_memory` & `S_AXI_HP0_FPD` Data Plane (`0x6000_0000 .. 0x63FF_FFFF`)**:
   - Receives 160-bit `RequestBits` packets from the HLS round-robin memory arbiter.
   - Validates protocol framing (`size_log2 == 2`, `byte_enable == 4'hF`, reserved bits `0`), 4-byte alignment (`address[1:0] == 2'b00`), and physical DDR aperture bounds (`0x6000_0000 <= address <= 0x63FF_FFFC`) *before* driving any AXI4 transaction onto the Zynq `S_AXI_HP0_FPD` (or `S_AXI_HPC0_FPD`) slave port.

---

## 1.4 Compute Hierarchy (`Grid` $\rightarrow$ `Block` $\rightarrow$ `CU/Warp` $\rightarrow$ `SIMD Lane`)

The `MCS1` v1.4 GPGPU maps the standard CUDA SIMT execution hierarchy directly onto its four Compute Units and 16 hardware threads.

### Table 1-2: CUDA Execution Model to Hardware Hierarchy Mapping

| CUDA Concept | Hardware Entity | Multiplicity | Architectural State & Execution Semantics |
| :--- | :--- | :--- | :--- |
| **Thread** | SIMD Lane (`l`) | `16` total (`4` per CU) | Dedicated 32-entry $\times$ 32-bit general-purpose register file (`registers[l][0..31]`), unique hardware thread ID in `x3` (`tid`). |
| **Warp** | Compute Unit (`CU0..CU3`) | `4` CUs (`1` warp/CU) | Shared Program Counter (`pc`), shared 5-stage pipeline (`if/id/ex/mem/wb_stage`), 4-bit active lane mask (`mask[3:0]`), lockstep SIMD execution. |
| **Thread Block (`CTA`)** | Full 4-CU Cluster Launch | `1` Block (`16` threads) per Launch | Dispatched simultaneously via `CSR_WORK = 0x000FFFFF` (`cu_mask = 0xF`, `lane_masks = 0xFFFF`). Synchronizes via inter-CU barrier or host completion. |
| **Grid (`gridDim.x`)** | Multi-Block Host Relaunch Loop or Grid-Stride Loop | Arbitrary $N$ elements | Executed either via a single launch using a 16-thread grid-stride loop (`i += 16`) or via consecutive host block launches updating `CSR_CFG_AUTOSEED`. |

### Hardware Thread ID Mapping & `CSR_CFG_AUTOSEED` (`0xA000_0050`)

Within a 16-thread block launch, each hardware thread is uniquely identified by its Compute Unit index $\text{cu} \in \{0, 1, 2, 3\}$ and its intra-CU SIMD lane index $\text{lane} \in \{0, 1, 2, 3\}$. Given a block base thread offset $\text{base\_tid}$ (a multiple of 16), the global thread index assigned to register `x3` (`gp`) is:

$$\text{x3}(\text{cu}, \text{lane}) = \text{base\_tid} + 4 \cdot \text{cu} + \text{lane}$$

Rather than requiring 64 individual AXI4-Lite register writes (`4 CUs × 4 lanes × 4 CSR writes`) to initialize `x3` before each kernel launch, `modular_multi_core_adapter` implements a dedicated **Hardware 16-Thread Autoseeder** triggered by a single write to `CSR_CFG_AUTOSEED` (`0xA000_0050`):

1. Host writes `base_tid` (aligned to 16 threads, i.e., `{csr_req_data[31:4], 4'b0000}`) to `0xA000_0050` while the CUs are stopped.
2. `modular_multi_core_adapter` asserts `autoseed_active <= 1'b1` and walks `autoseed_lane` through `2'd0` $\rightarrow$ `2'd1` $\rightarrow$ `2'd2` $\rightarrow$ `2'd3` across **4 consecutive HLS ticks**.
3. On each tick $k \in \{0, 1, 2, 3\}$, the adapter broadcasts `config_valid = 4'b1111`, `config_register = 5'd3` (`x3`), `config_lane = k`, and drives four parallel per-CU data buses simultaneously:
   - `CU0`: `autoseed_base + 0 + k` (Threads `0..3`)
   - `CU1`: `autoseed_base + 4 + k` (Threads `4..7`)
   - `CU2`: `autoseed_base + 8 + k` (Threads `8..11`)
   - `CU3`: `autoseed_base + 12 + k` (Threads `12..15`)
4. After 4 ticks, all 16 threads across all 4 CUs hold their exact global thread ID in `x3`, and `autoseed_active` clears to `0`.

---

## 1.5 Clocking, Reset, and Physical Implementation Summary

### Single-Clock Synchronous Domain & Two-Flip-Flop Reset Synchronizer

The entire PL design operates inside a **single synchronous clock domain** driven by Zynq UltraScale+ PL reference clock `pl_clk0` at `100 MHz` (`99.999 MHz` actual PLL frequency, `10.000 ns` period). Having a single clock domain eliminates asynchronous FIFO crossing latency and metastability hazards between the AXI4-Lite slave, the 4-CU HLS compute cluster, the instruction RAM, and the AXI4 master memory controller.

External active-low reset `aresetn` (`pl_resetn0`) is synchronized inside `modular_multi_core_top.v` using a two-stage shift register with `ASYNC_REG = "TRUE"` placement attributes:

```verilog
(* ASYNC_REG = "TRUE" *) reg [1:0] reset_release;
wire resetn = reset_release[1];
always @(posedge aclk or negedge aresetn) begin
    if (!aresetn) reset_release <= 2'b00;
    else reset_release <= {reset_release[0], 1'b1};
end
```

This guarantees asynchronous reset assertion and clean, synchronous reset deassertion (`resetn`) across all child modules.

### Physical Silicon Resource Utilization & Timing (`xck26-sfvc784-2LV-c`)

Table 1-3 summarizes the post-route physical implementation results on the Kria KV260 (`xck26-sfvc784-2LV-c`) from Vivado `2022.2`.

### Table 1-3: Kria KV260 Post-Route Resource Utilization & Timing Closure

| Resource / Timing Metric | Used | Available (`xck26`) | Utilization (%) | Architectural Notes |
| :--- | :--- | :--- | :--- | :--- |
| **CLB LUTs** | `15,942` | `117,120` | **`13.61%`** | Over `101,000` LUTs (`86.39%`) remain free. |
| **CLB Flip-Flops (Registers)** | `20,344` | `234,240` | **`8.69%`** | Includes 4-CU state latches (`4 × 2520b`) and CSR bank. |
| **Block RAM Tiles (`RAMB36`)** | `28` | `144` | **`19.44%`** | `116` `RAMB36` tiles (`80.56%`) remain free. |
| **UltraRAM (`URAM288`)** | `0` | `64` | **`0.00%`** | `64` UltraRAM blocks (`18 Mb`) untouched. |
| **DSP Slices (`DSP48E2`)** | `0` | `1,248` | **`0.00%`** | `100%` of DSP slices free in baseline `RV32I` build. |
| **Worst Negative Slack (`WNS`)** | `+2.413 ns` | `10.000 ns` (`100 MHz`) | **`0` Failing** | Implies $> 131\text{ MHz}$ maximum achievable clock rate. |
| **Worst Hold Slack (`WHS`)** | `+0.010 ns` | `0.000 ns` | **`0` Failing** | Clean hold closure across `33,857` routed nets. |

### `RV32I` (`256`-Word Loaded Bitstream) vs. Expanded `RV32IM` (`1024`-Word RTL/HLS) Headroom

The codebase supports two closely aligned hardware configurations that share the exact same bus protocol, CSR map, and `MCS1` v1.4 programming model:

1. **Physical Verification Baseline (`RV32I`, `PROGRAM_WORDS = 256`)**: The factory-qualified bitstream deployed during the Kria KV260 Rodinia and multi-hop BFS campaigns uses a 256-word (`1 KiB`) instruction store and pure `RV32I` integer ALU datapaths (`0` DSP48E2 slices, `13.61%` LUTs).
2. **Expanded Source RTL/HLS Configuration (`RV32IM`, `PROGRAM_WORDS = 1024`)**: In the current source tree, `modular_multi_kv260_wrapper.v` and `modular_multi_core_top.v` parameterize `PROGRAM_WORDS = 1024` (`4 KiB` instruction store), and `hls/src/modular/rv_core.h` includes full `RV32M` (`MUL`, `MULH`, `MULHSU`, `MULHU`, `DIV`, `DIVU`, `REM`, `REMU`) execution under `opcode == 0x33 && funct7 == 0x01`. Because the baseline design consumes only `13.61%` of LUTs, `19.44%` of BRAMs, and `0%` of the `1,248` `DSP48E2` slices on the `xck26` device, enabling `1024` instruction words (`+1` `RAMB36`) and 4-lane `RV32M` multiplier/divider units (`~16–48` `DSP48E2` slices, `< 4%` of available DSPs) fits comfortably within the same `100 MHz` timing envelope with over `80%` of the FPGA fabric still unused.

---

## 1.6 End-to-End Execution Lifecycle (10-Step Walkthrough)

The following 10-step sequence traces the complete lifecycle of a GPGPU kernel from CUDA C++ source code to verified physical DDR4 output on the Kria KV260:

### Step 1: CUDA C++ to 32-Bit PTX Compilation
The host compiler script (`scripts/compile_cuda_to_rv32.py`) invokes `nvcc -ptx -m32 -arch=sm_50 -O3` (or parses pre-generated 32-bit PTX), lowering the `__global__` CUDA C++ kernel into virtual-register 32-bit PTX assembly.

### Step 2: PTX-to-RV32 Lowering & Linear-Scan Register Allocation
`compile_cuda_to_rv32.py` maps PTX special registers (`%tid.x`, `%ctaid.x`, `%ntid.x`) onto hardware thread ID `x3`, maps kernel parameter loads (`ld.param.u32`) to `LW` offsets from `x4` (`0x6000_0300`), lowers predicated selects (`selp.b32`) and `min`/`max`/`abs` into branchless arithmetic sequences to preserve warp uniformity, allocates virtual registers across `x5..x30` (`x31` reserved as scratch), and appends the custom `HALT` instruction (`0x0000302B`).

### Step 3: Device Discovery & Soft Reset (`CMD_SOFTRESET`)
The host launcher (`modular_cuda_launch.h` / `run_cuda_on_fpga.py`) maps `0xA000_0000` via `/dev/mem`, verifies `CSR_ID == 0x4D435301` (`"MCS1"`), `CSR_VERSION == 0x00010004`, and `LOADER_ID == 0x4C445231` (`"LDR1"`), and writes `CSR_COMMAND = (seq << 16) | 5` (`CMD_SOFTRESET`) to clear all 4 CUs to a known quiescent state (`CSR_STATUS == 0x00000000`).

### Step 4: Physical DDR4 Buffer & Parameter Block Staging (`0x6000_0300+`)
The host maps physical DDR4 aperture `0x6000_0000 .. 0x63FF_FFFF`, writes input arrays to `0x100`-aligned device buffer addresses starting at `0x6000_0400`, and writes the 32-bit kernel argument table (device buffer pointers and scalar parameters) into the Parameter Block at `0x6000_0300`.

### Step 5: Program Store Upload & Commit (`0xA000_0110 .. 0xA000_011C`)
The host writes `LOADER_DOORBELL = 0` (`CLEAR`) to unlock `modular_program_store`, loops over each 32-bit instruction word $i \in [0, N-1]$ writing `LOADER_STAGE_ADDR = i * 4`, `LOADER_STAGE_DATA = insn[i]`, and `LOADER_DOORBELL = 1` (`WRITE_WORD`), and finally seals the program image by writing `LOADER_STAGE_ADDR = 0x00000000` (`entry_pc`), `LOADER_STAGE_COUNT = N`, and `LOADER_DOORBELL = 2` (`COMMIT`). The hardware verifies that all $N$ words have `word_valid[i] == 1` and asserts `LOADER_STATUS[0] = 1` (`image_valid`).

### Step 6: Hardware Thread ID Autoseeding (`CSR_CFG_AUTOSEED`)
The host writes the block's base thread ID (`base_tid`, e.g., `0` for Block 0) to `CSR_CFG_AUTOSEED` (`0xA000_0050`). Over 4 internal HLS ticks, `modular_multi_core_adapter` seeds `x3 = base_tid + cu*4 + lane` across all 16 hardware threads (`CU0..CU3`, `Lane 0..3`).

### Step 7: Parameter Pointer Seeding (`x4 = 0x6000_0300`)
The host iterates over `cu = 0..3` and `lane = 0..3`, writing `CSR_CFG_CU = cu`, `CSR_CFG_LANE = lane`, `CSR_CFG_REG = 4` (`x4`), and `CSR_CFG_DATA = 0x60000300`. Each write triggers a 1-tick stopped-state configuration update in the target CU, initializing `x4` to point to the DDR4 parameter block.

### Step 8: Kernel Launch (`CMD_START`)
The host configures `CSR_PC_LO = 0x00000000`, `CSR_PC_HI = 0x00000000`, `CSR_WORK = 0x000FFFFF` (enabling all 4 CUs and all 4 lanes per CU), and `CSR_ENABLE = 1`. It then issues `CSR_COMMAND = (seq << 16) | 1` (`CMD_START`) with a fresh non-zero sequence number `seq`. On the next HLS tick, all 4 CUs transition `running <= 1`, set `mask <= 4'hF`, and assert `fetch_valid` at `pc = 0x00000000`.

### Step 9: Lockstep Execution & Round-Robin DDR4 Memory Access
During execution, `modular_multi_core_adapter` continuously steps `modular_multi_core_tick` (`IDLE -> START -> RUN -> COMMIT`):
- Instruction fetches from `CU0..CU3` are serviced round-robin from `modular_program_store`.
- Global memory loads and stores (`LW`/`SW`) are serialized across active lanes (`0..3`) within each CU, arbitrated fairly across the 4 CUs by the stateful round-robin pointer (`rr_ptr`), validated and executed as 32-bit AXI4 single-beat transfers by `modular_axi_memory`, and routed back to the exact requesting `(cu, warp, lane, epoch, transaction)` by `ResponseRouter`.
- When each CU executes `HALT` (`0x0000302B`), it sets `running <= 0` and `halted <= 1`.

### Step 10: Completion Polling, Telemetry Snapshot (`CMD_SNAPSHOT`), and DDR4 Verification
The host polls `CSR_STATUS` (`0xA000_000C`) until it reads `0x00000F06` (`DONE_STATUS`). The host then issues `CSR_COMMAND = (seq << 16) | 6` (`CMD_SNAPSHOT`) to capture the 512-bit architectural snapshot across all 4 CUs, reads per-CU retired instruction counts from `CSR_CU0_RETIRED .. CSR_CU3_RETIRED` (`0x70..0x7C`) and aggregate retired counts from `CSR_SNAP_LO`/`CSR_SNAP_HI` (`0x30..0x34`), and reads the output buffers from physical DDR4 (`0x6000_0400+`) to verify bit-exact agreement against the golden CPU/CUDA reference.
