# OPEN RISC-V 4-CU GPGPU ON KRIA KV260
## Complete Hardware & Software Implementation Specification (`MCS1` v1.4)

| Attribute | Value |
| :--- | :--- |
| **Document ID** | `SPEC-BOOK-MODULAR-4CU-MCS1-V1.4` |
| **Hardware Identity** | `CSR_ID = 0x4D435301 ("MCS1")`, `CSR_VERSION = 0x00010004 (v1.4)` |
| **Capability & Loader ID** | `CSR_CAPS = 0x0004000F (4 CUs x 4 Lanes)`, `LOADER_ID = 0x4C445231 ("LDR1")` |
| **Target Device** | AMD/Xilinx Kria KV260 (`xck26-sfvc784-2LV-c` Zynq UltraScale+ MPSoC) |
| **Clock & Timing Closure** | `100.0 MHz` (`pl_clk0`), Post-Route `WNS = +2.413 ns`, `WHS = +0.012 ns`, `0` Failing Endpoints |
| **Publication Date** | `2026-11-30` |

---

## Master Table of Contents

- **Chapter 1: Executive Summary & System Architecture Overview**
  - 1.1 Purpose & Scope of this Specification
  - 1.2 Architectural Identity & Constants
  - 1.3 High-Level System Topology
  - 1.4 Compute Hierarchy (Grid $\rightarrow$ Block $\rightarrow$ CU/Warp $\rightarrow$ SIMD Lane)
  - 1.5 Clocking, Reset, and Physical Implementation Summary
  - 1.6 End-to-End Execution Lifecycle (10-Step Walkthrough)
- **Chapter 2: Compute Unit Microarchitecture & RV32I/RV32M SIMD ISA Specification**
  - 2.1 4-Lane SIMD Compute Unit Datapath (CoreState<4>)
  - 2.2 Per-Lane Register File Organization & ABI Conventions
  - 2.3 Complete Instruction Set Encodings (RV32I + RV32M + Custom HALT)
  - 2.4 Uniform Warp Control Flow & Fault Model (CoreFault)
  - 2.5 Per-CU Status Word (128-bit) & Snapshot Packet (512-bit)
- **Chapter 3: 4-CU Cluster Interconnect, Memory Protocol & AXI4 DDR Subsystem**
  - 3.1 4-CU Compute Cluster Composition (VerifiedMultiCoreState)
  - 3.2 Round-Robin Memory Request Arbiter (rr_ptr)
  - 3.3 Tag-Matched Response Router & Anti-Aliasing Guarantees
  - 3.4 Hardware Barrier Unit (BarrierUnitState<4>)
  - 3.5 Internal Memory Protocol (160-bit RequestBits & 128-bit ResponseBits)
  - 3.6 AXI4 Master DDR Bridge (modular_axi_memory.v)
  - 3.7 Multi-Port Instruction Program Store (modular_program_store.v)
- **Chapter 4: AXI4-Lite Control Plane, CSR Register Map & Program Loader Protocol**
  - 4.1 Control Aperture Address Decoding (0xA000_0000..0xA000_FFFF)
  - 4.2 Complete CSR Register Map (0x0000..0x0084)
  - 4.3 Sequenced Command Protocol (COMMAND / ACK)
  - 4.4 Staged Program Loader (0x0100..0x011C)
- **Chapter 5: Host CUDA-to-RV32I/RV32IM Compiler, ABI & Runtime Software Stack**
  - 5.1 End-to-End Compilation Pipeline Architecture
  - 5.2 Hardware ABI & Parameter Passing Convention
  - 5.3 Liveness Analysis & Loop-Aware Linear-Scan Register Allocator
  - 5.4 Complete PTX32-to-RV32I/RV32IM Instruction Lowering Rules
  - 5.5 Host Runtime Driver & Fail-Closed MMIO Sandbox (modular_cuda_launch)
- **Chapter 6: Verification Methodology, Rodinia & BFS Campaigns, Vivado Build Flow & Roadmap**
  - 6.1 Multi-Tier Verification Architecture
  - 6.2 Complete 20-Kernel Benchmark Suite & Silicon Telemetry (kria-84)
  - 6.3 Multi-Hop BFS Convergence Campaign on Physical Silicon
  - 6.4 Step-by-Step Vivado & Vitis HLS Reproduction Flow
  - 6.5 Prioritized Hardware & Software Enablement Roadmap (P1–P10)

---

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


---


# Chapter 2: Compute Unit Microarchitecture & RV32I/RV32M SIMD ISA Specification

**Book**: *Open RISC-V 4-CU GPGPU on Kria KV260: Complete Hardware & Software Implementation Specification*  
**Primary Source Reference**: `hls/src/modular/rv_core.h` (`coreTick`, `CoreState<4>`, `CoreInputs<4>`, `CoreOutputs`)

---

## 2.1 4-Lane SIMD Compute Unit Datapath (`CoreState<4>`)

Each of the four Compute Units (`CU0..CU3`) in the `MCS1` v1.4 GPGPU is an independent, deterministic 4-lane Single-Instruction Multiple-Data (SIMD) processor instantiated from the C++ template `CoreState<4>` and stepped by `coreTick<4>()`. Within a Compute Unit, all four hardware lanes (`Lane 0..3`) form a single 4-thread warp that shares instruction fetch, decode, control flow, and pipeline sequencing while maintaining private 32-bit general-purpose registers and per-lane ALU/memory execution paths.

### Non-Overlapping 5-Stage State Machine (`IF` $\rightarrow$ `ID` $\rightarrow$ `EX` $\rightarrow$ `MEM` $\rightarrow$ `WB`)

Unlike conventional pipelined scalar processors that overlap five instructions simultaneously and require complex register scoreboards, bypass multiplexers, and branch-flush logic, `coreTick<4>()` implements a **strictly non-overlapped 5-stage execution state machine**. At any given HLS tick while `state.running == true`, **exactly one stage valid flag** (`if_stage.valid`, `id_stage.valid`, `ex_stage.valid`, `mem_stage.valid`, or `wb_stage.valid`) is asserted:

```text
+=========================================================================================+
|                        CoreState<4> Non-Overlapping 5-Stage FSM                         |
|                                                                                         |
|   [CMD_START] (stopped && active_mask != 0 && start_pc[1:0] == 0)                       |
|        |                                                                                |
|        v                                                                                |
|  +-----------+   instruction_valid && !instruction_fault   +-----------+                |
|  |  1. IF    | ==========================================> |  2. ID    |                |
|  | Fetch PC  |   (If instruction_fault -> CORE_FETCH)      | Reg Read  |                |
|  +-----------+                                             +-----+-----+                |
|        ^                                                         | (1 Tick)             |
|        |                                                         v                      |
|  +-----+-----+          !m.memory (1 Tick)                 +-----------+                |
|  |  5. WB    | <------------------------------------------ |  3. EX    |                |
|  | Writeback |                                             | 4-Lane ALU|                |
|  | & Retire  |          m.memory (LW / SW)                 | & Branch  |                |
|  |           | <-------------------+                       +-----+-----+                |
|  +-----+-----+                     |                             |                      |
|        |                           | following == 4              | Legal, Aligned,      |
|        | wb.halt == 1              | (All active lanes done)     | Uniform Target       |
|        v                           |                             v                      |
|  [HALTED: running=0, halted=1]     |                       +-----------+                |
|                                    +-----------------------|  4. MEM   |                |
|                                                            | Serialized|<--+ Next Active|
|                                                            | Lane LSU  |---+ Lane Req/  |
|                                                            +-----------+     Rsp Loop   |
+=========================================================================================+
```

### Architectural Advantages of Non-Overlapped Execution

1. **Zero Data Hazards (`RAW`, `WAW`, `WAR`)**: Because instruction $I_k$ completes its register writeback in stage `WB` before instruction $I_{k+1}$ is even fetched in `IF` (or decoded in `ID`), `ID` is guaranteed to read the architectural register values committed by all preceding instructions. No forwarding multiplexers or load-use stall interlocks are required.
2. **Zero Control-Flow Flush Penalty**: Branch and jump targets (`m.next_pc = common_target`) are resolved in `EX` and committed in `WB` before the next `IF` stage begins. Speculative instruction fetches never occur.
3. **Exact Fault Attribution**: If an instruction faults in `IF` (`CORE_FETCH`), `EX` (`CORE_ILLEGAL`, `CORE_ALIGNMENT`, `CORE_DIVERGENCE`), or `MEM` (`CORE_MEMORY`, `CORE_PROTOCOL`), `coreStop()` immediately clears all five stage valid bits, deasserts `running`, and preserves `state.pc` at the exact faulting instruction address.

### Pipeline Stage Data Structures (`rv_core.h`)

Each stage latch is explicitly represented inside `CoreState<4>`:

```cpp
struct CoreFetchStage {
    bool valid = false;
    ap_uint<32> pc = 0, instruction = 0;
};

template<unsigned LANES> struct CoreExecuteStage : CoreFetchStage {
    ap_uint<32> a[LANES] = {}, b[LANES] = {};
};

template<unsigned LANES> struct CoreResultStage {
    bool valid = false, writeback = false, memory = false, store = false, halt = false;
    ap_uint<5> rd = 0;
    ap_uint<32> pc = 0, next_pc = 0;
    ap_uint<32> value[LANES] = {}, address[LANES] = {};
};
```

### Tick-by-Tick Stage Semantics

- **Stage 1 — `IF` (`if_stage.valid == 1`)**:
  - Asserts `out.fetch_valid = true` and drives `out.fetch_address = state.if_stage.pc`.
  - Holds `if_stage.valid` active across ticks until the external instruction arbiter asserts `in.instruction_valid`.
  - When `in.instruction_valid == true`: if `in.instruction_fault == true`, invokes `coreStop(next, CORE_FETCH)`; otherwise copies `pc` and `in.instruction` into `next.id_stage`, sets `next.id_stage.valid = true`, and clears `next.if_stage.valid = false`.
- **Stage 2 — `ID` (`id_stage.valid == 1`)**:
  - Extracts source register indices `rs1 = (w >> 15) & 31` and `rs2 = (w >> 20) & 31` from `state.id_stage.instruction`.
  - Reads operands across all 4 lanes in parallel (`#pragma HLS PIPELINE off`):
    - `next.ex_stage.a[l] = rs1 ? state.registers[l][rs1] : 0`
    - `next.ex_stage.b[l] = rs2 ? state.registers[l][rs2] : 0`
  - Advances to `EX` (`next.ex_stage.valid = true`, `next.id_stage.valid = false`) in **1 tick**.
- **Stage 3 — `EX` (`ex_stage.valid == 1`)**:
  - Decodes `opcode = w & 0x7F`, `rd = (w >> 7) & 0x1F`, `funct3 = (w >> 12) & 0x7`, `funct7 = w >> 25`, and sign-extended `imm = coreImmediate(ex.instruction)`.
  - Evaluates the operation across all active lanes (`if (state.mask[l])`), populating `next.mem_stage.value[l]`, `next.mem_stage.address[l]`, and checking instruction legality (`legal`), address/target 4-byte alignment (`alignment`), and cross-lane branch target uniformity (`divergent`).
  - Initializes the serialized memory lane pointer to the first active lane: `next.lane = coreNextLane<4>(state.mask, 0)`.
  - If `!legal`, `alignment`, or `divergent`, halts immediately via `coreStop()` with `CORE_ILLEGAL`, `CORE_ALIGNMENT`, or `CORE_DIVERGENCE`. Otherwise transitions to `MEM` (`next.mem_stage.valid = true`, `next.ex_stage.valid = false`) in **1 tick**.
- **Stage 4 — `MEM` (`mem_stage.valid == 1`)**:
  - **Non-Memory Instructions (`!m.memory`)**: Copies `state.mem_stage` into `next.wb_stage` and transitions to `WB` in **1 tick**.
  - **Memory Instructions (`m.memory == true`, `LW` or `SW`)**: Steps sequentially through each active lane `lane = state.lane` using a two-phase request/response handshake:
    1. *Request Phase (`!state.waiting_response`)*: Packs a 160-bit `MemoryRequest` for `m.address[lane]` (and `m.value[lane]` if `m.store`) tagged with `(state.transaction, state.epoch, state.cu, state.warp, state.lane)` and asserts `out.memory_valid = true`. When `in.memory_ready == true`, sets `next.waiting_response = true` and increments `next.requests`.
    2. *Response Phase (`state.waiting_response`)*: Asserts `out.response_ready = true`. When `in.response_valid == true`, unpacks `in.response` and verifies exact tag equality via `matches(request, response)`. If the tag mismatches, increments `next.bad_responses` and latches `next.bad_transaction = true` while continuing to wait for the real response. Once the matching response arrives, increments `next.responses` and `next.transaction`, checks for protocol/bus faults, captures `next.mem_stage.value[lane] = response.data` on loads (`!m.store`), and computes `following = coreNextLane<4>(state.mask, lane + 1)`. If `following == 4` (all active lanes serviced), transitions to `WB`; otherwise sets `next.lane = following` and repeats for the next active lane.
- **Stage 5 — `WB` (`wb_stage.valid == 1`)**:
  - For every active lane `l` (`state.mask[l] == 1`), if `wb.writeback && wb.rd != 0`, commits `next.registers[l][wb.rd] = wb.value[l]`.
  - Increments `next.retired = state.retired + 1` and updates `next.pc = wb.next_pc`.
  - If `wb.halt == true` (`0x0000302B`), sets `next.running = false` and `next.halted = true`. Otherwise re-enters `IF` (`next.if_stage.valid = true`, `next.if_stage.pc = wb.next_pc`) in **1 tick**.

---

## 2.2 Per-Lane Register File Organization & ABI Conventions

Each `CoreState<4>` instance contains a 2D array `ap_uint<32> registers[4][32]`, providing **32 general-purpose 32-bit registers per SIMD lane** (`128` registers / `512 B` per CU; `512` registers / `2 KiB` total across all 4 CUs).

### Table 2-1: Per-Lane Register File Map & Compiler ABI Conventions

| Register(s) | RISC-V ABI Name | Mutability | GPGPU ABI Role & Hardware / Compiler Usage |
| :--- | :--- | :--- | :--- |
| **`x0`** | `zero` | Hardwired `0` | Always reads as `0x0000_0000` in `ID` (`rs1 ? registers[l][rs1] : 0`). Writes in `WB` (`wb.rd != 0`) and via `config_valid` (`config_register != 0`) are ignored. |
| **`x1`** | `ra` | RW | Return address / general scratch if inlined (all CUDA helper calls are inlined before lowering). |
| **`x2`** | `sp` | RW | Reserved for per-thread stack pointer (unused in register-allocated kernels). |
| **`x3`** | `gp` | RW (Pre-seeded) | **Global Hardware Thread ID (`tid`)**: Seeded before launch via `CSR_CFG_AUTOSEED` (`0x50`) to `base_tid + cu*4 + lane`. Preserved as read-only by compiled kernels. |
| **`x4`** | `tp` | RW (Pre-seeded) | **Kernel Parameter Block Base Pointer**: Seeded before launch via `CSR_CFG_CU/LANE/REG/DATA` (`0x40..0x4C`) to `0x6000_0300`. Used as base register for `LW` parameter loads. |
| **`x5 .. x30`** | `t0..t5`, `s0..s11`, `a0..a7` | RW | **26 General-Purpose / Predicate Allocatable Registers**: Allocated by the linear-scan register allocator in `scripts/compile_cuda_to_rv32.py` for PTX virtual registers (`%r*`, `%rd*`, `%f*`, and boolean predicates `%p*` stored as `0`/`1`). |
| **`x31`** | `t6` | RW (Scratch) | **Dedicated Compiler Scratch Register**: Reserved exclusively by the code generator to materialize 32-bit immediates, compute branchless `selp` masks (`0 - cond`), evaluate `BGE`/`BGEU` condition inversions, and hold multi-instruction address offsets. |

### Stopped-State Register Seeding & Diagnostic Readback

While a Compute Unit is stopped (`state.running == false`), the host can directly read or write any register `x1..x31` of any lane `0..3`:

- **Combinational Readback (`out.register_data`)**: On every tick, if `in.config_lane < 4 && in.config_register != 0`, the core outputs `out.register_data = state.registers[in.config_lane][in.config_register]`.
- **Synchronous Write (`in.config_valid`)**: When `in.config_valid == true`:
  - If `stopped && !in.start && in.config_lane < 4`: writes `next.registers[in.config_lane][in.config_register] = in.config_data` (when `in.config_register != 0`) and asserts `out.events[4] = 1` (`CFG_ACCEPTED`).
  - Otherwise (if the core is running, starting on the same tick, or `config_lane >= 4`): rejects the write and asserts `out.events[5] = 1` (`CFG_REJECTED`).

---

## 2.3 Complete Instruction Set Encodings (`RV32I` + `RV32M` + Custom `HALT`)

All instructions are 32-bit little-endian words fetched from 4-byte aligned addresses (`pc[1:0] == 2'b00`).

### Standard Instruction Word Formats

```text
  31          25 24      20 19      15 14  12 11       7 6            0
 +--------------+----------+----------+------+----------+--------------+
 |    funct7    |   rs2    |   rs1    |funct3|    rd    |    opcode    |  R-Type (0x33)
 +--------------+----------+----------+------+----------+--------------+
 |          imm[11:0]                 |   rs1|funct3| rd|    opcode    |  I-Type (0x13, 0x03, 0x67, 0x2B)
 +--------------+----------+----------+------+----------+--------------+
 |   imm[11:5]  |   rs2    |   rs1    |funct3| imm[4:0] |    opcode    |  S-Type (0x23)
 +--------------+----------+----------+------+----------+--------------+
 |imm[12|10:5]  |   rs2    |   rs1    |funct3|imm[4:1|11|    opcode    |  B-Type (0x63)
 +--------------+----------+----------+------+----------+--------------+
 |                    imm[31:12]             |    rd    |    opcode    |  U-Type (0x37, 0x17)
 +-------------------------------------------+----------+--------------+
 |            imm[20|10:1|11|19:12]          |    rd    |    opcode    |  J-Type (0x6F)
 +-------------------------------------------+----------+--------------+
```

### Immediate Extraction Rules (`coreImmediate`)

- **U-Type (`0x37`, `0x17`)**: `imm = instruction & 0xFFFFF000u` (upper 20 bits in `[31:12]`, lower 12 bits zero).
- **I-Type (`0x13`, `0x03`, `0x67`)**: `imm = sext32(instruction[31:20])` (12-bit two's complement sign-extended to 32 bits).
- **S-Type (`0x23`)**: `imm = sext32({instruction[31:25], instruction[11:7]})`.
- **B-Type (`0x63`)**: `imm = sext32({instruction[31], instruction[7], instruction[30:25], instruction[11:8], 1'b0})`.
- **J-Type (`0x6F`)**: `imm = sext32({instruction[31], instruction[19:12], instruction[20], instruction[30:21], 1'b0})`.

---

### 2.3.1 Upper Immediate Instructions (`0x37`, `0x17`)

| Mnemonic | Format | `opcode` (`[6:0]`) | `rd` (`[11:7]`) | `imm[31:12]` | Per-Lane Operation (`state.mask[l] == 1`) |
| :--- | :--- | :--- | :--- | :--- | :--- |
| **`LUI`** | U-Type | `7'b0110111` (`0x37`) | `0..31` | `20-bit` | `R[l][rd] = {imm[31:12], 12'h000}` |
| **`AUIPC`** | U-Type | `7'b0010111` (`0x17`) | `0..31` | `20-bit` | `R[l][rd] = ex.pc + {imm[31:12], 12'h000}` |

---

### 2.3.2 Integer Register-Immediate ALU Instructions (`opcode = 0x13`)

Note on shifts (`SLLI`, `SRLI`, `SRAI`): In `rv_core.h`, legality for `op == 0x13` requires `f3 == 1 ? (f7 == 0x00) : (f3 == 5 ? (f7 == 0x00 || f7 == 0x20) : true)`, where `f7 = instruction[31:25]` and `shamt = imm[4:0]`.

| Mnemonic | `funct7` (`[31:25]`) | `shamt` / `imm[11:0]` | `rs1` (`[19:15]`) | `funct3` (`[14:12]`) | `rd` (`[11:7]`) | `opcode` (`[6:0]`) | Per-Lane Operation |
| :--- | :--- | :--- | :--- | :--- | :--- | :--- | :--- |
| **`ADDI`** | `imm[11:5]` | `imm[4:0]` | `src` | `3'b000` (`0`) | `dst` | `0x13` | `R[l][rd] = R[l][rs1] + sext32(imm12)` |
| **`SLTI`** | `imm[11:5]` | `imm[4:0]` | `src` | `3'b010` (`2`) | `dst` | `0x13` | `R[l][rd] = (signed(R[l][rs1]) < signed(sext32(imm12))) ? 1 : 0` |
| **`SLTIU`** | `imm[11:5]` | `imm[4:0]` | `src` | `3'b011` (`3`) | `dst` | `0x13` | `R[l][rd] = (unsigned(R[l][rs1]) < unsigned(sext32(imm12))) ? 1 : 0` |
| **`XORI`** | `imm[11:5]` | `imm[4:0]` | `src` | `3'b100` (`4`) | `dst` | `0x13` | `R[l][rd] = R[l][rs1] ^ sext32(imm12)` |
| **`ORI`** | `imm[11:5]` | `imm[4:0]` | `src` | `3'b110` (`6`) | `dst` | `0x13` | `R[l][rd] = R[l][rs1] \| sext32(imm12)` |
| **`ANDI`** | `imm[11:5]` | `imm[4:0]` | `src` | `3'b111` (`7`) | `dst` | `0x13` | `R[l][rd] = R[l][rs1] & sext32(imm12)` |
| **`SLLI`** | `7'b0000000` (`0x00`) | `shamt[4:0]` | `src` | `3'b001` (`1`) | `dst` | `0x13` | `R[l][rd] = R[l][rs1] << shamt` (`f7 != 0x00` $\rightarrow$ `CORE_ILLEGAL`) |
| **`SRLI`** | `7'b0000000` (`0x00`) | `shamt[4:0]` | `src` | `3'b101` (`5`) | `dst` | `0x13` | `R[l][rd] = unsigned(R[l][rs1]) >> shamt` (`f7 != 0x00` $\rightarrow$ `CORE_ILLEGAL`) |
| **`SRAI`** | `7'b0100000` (`0x20`) | `shamt[4:0]` | `src` | `3'b101` (`5`) | `dst` | `0x13` | `R[l][rd] = signed(R[l][rs1]) >> shamt` (`f7 != 0x20` $\rightarrow$ `CORE_ILLEGAL`) |

---

### 2.3.3 Integer Register-Register ALU Instructions (`opcode = 0x33`, `funct7 = 0x00` / `0x20`)

| Mnemonic | `funct7` (`[31:25]`) | `rs2` (`[24:20]`) | `rs1` (`[19:15]`) | `funct3` (`[14:12]`) | `rd` (`[11:7]`) | `opcode` (`[6:0]`) | Per-Lane Operation (`a = R[l][rs1]`, `b = R[l][rs2]`) |
| :--- | :--- | :--- | :--- | :--- | :--- | :--- | :--- |
| **`ADD`** | `7'b0000000` (`0x00`) | `src2` | `src1` | `3'b000` (`0`) | `dst` | `0x33` | `R[l][rd] = a + b` |
| **`SUB`** | `7'b0100000` (`0x20`) | `src2` | `src1` | `3'b000` (`0`) | `dst` | `0x33` | `R[l][rd] = a - b` |
| **`SLL`** | `7'b0000000` (`0x00`) | `src2` | `src1` | `3'b001` (`1`) | `dst` | `0x33` | `R[l][rd] = a << b[4:0]` |
| **`SLT`** | `7'b0000000` (`0x00`) | `src2` | `src1` | `3'b010` (`2`) | `dst` | `0x33` | `R[l][rd] = (signed(a) < signed(b)) ? 1 : 0` |
| **`SLTU`** | `7'b0000000` (`0x00`) | `src2` | `src1` | `3'b011` (`3`) | `dst` | `0x33` | `R[l][rd] = (unsigned(a) < unsigned(b)) ? 1 : 0` |
| **`XOR`** | `7'b0000000` (`0x00`) | `src2` | `src1` | `3'b100` (`4`) | `dst` | `0x33` | `R[l][rd] = a ^ b` |
| **`SRL`** | `7'b0000000` (`0x00`) | `src2` | `src1` | `3'b101` (`5`) | `dst` | `0x33` | `R[l][rd] = unsigned(a) >> b[4:0]` |
| **`SRA`** | `7'b0100000` (`0x20`) | `src2` | `src1` | `3'b101` (`5`) | `dst` | `0x33` | `R[l][rd] = signed(a) >> b[4:0]` |
| **`OR`** | `7'b0000000` (`0x00`) | `src2` | `src1` | `3'b110` (`6`) | `dst` | `0x33` | `R[l][rd] = a \| b` |
| **`AND`** | `7'b0000000` (`0x00`) | `src2` | `src1` | `3'b111` (`7`) | `dst` | `0x33` | `R[l][rd] = a & b` |

Any `opcode == 0x33` encoding with `funct7` outside `{0x00, 0x01, 0x20}`, or with `funct7 == 0x20` on `funct3` other than `0` (`SUB`) or `5` (`SRA`), sets `lane_legal = false` and halts the CU with `CORE_ILLEGAL`.

---

### 2.3.4 `RV32M` Standard Multiply / Divide / Remainder Extension (`opcode = 0x33`, `funct7 = 0x01`)

In `hls/src/modular/rv_core.h` (`lines 194–223`), `opcode == 0x33 && funct7 == 0x01` implements the complete 32-bit RISC-V `RV32M` extension across all 4 SIMD lanes using 64-bit intermediate casts (`sa = ap_int<64>(ap_int<32>(a))`, `sb = ap_int<64>(ap_int<32>(b))`, `ua = ap_uint<64>(a)`, `ub = ap_uint<64>(b)`).

| Mnemonic | `funct7` (`[31:25]`) | `rs2` (`[24:20]`) | `rs1` (`[19:15]`) | `funct3` (`[14:12]`) | `rd` (`[11:7]`) | `opcode` (`[6:0]`) | Exact Hardware Operation (`rv_core.h`) |
| :--- | :--- | :--- | :--- | :--- | :--- | :--- | :--- |
| **`MUL`** | `7'b0000001` (`0x01`) | `src2` | `src1` | `3'b000` (`0`) | `dst` | `0x33` | `R[l][rd] = (ua * ub)[31:0]` (Lower 32 bits of product) |
| **`MULH`** | `7'b0000001` (`0x01`) | `src2` | `src1` | `3'b001` (`1`) | `dst` | `0x33` | `R[l][rd] = (sa * sb)[63:32]` (Signed $\times$ Signed upper 32 bits) |
| **`MULHSU`** | `7'b0000001` (`0x01`) | `src2` | `src1` | `3'b010` (`2`) | `dst` | `0x33` | `R[l][rd] = (sa * ap_int<64>(ub))[63:32]` (Signed $\times$ Unsigned upper 32b) |
| **`MULHU`** | `7'b0000001` (`0x01`) | `src2` | `src1` | `3'b011` (`3`) | `dst` | `0x33` | `R[l][rd] = (ua * ub)[63:32]` (Unsigned $\times$ Unsigned upper 32 bits) |
| **`DIV`** | `7'b0000001` (`0x01`) | `src2` | `src1` | `3'b100` (`4`) | `dst` | `0x33` | Signed 32-bit quotient `sa / sb` (with division-by-zero & overflow guards) |
| **`DIVU`** | `7'b0000001` (`0x01`) | `src2` | `src1` | `3'b101` (`5`) | `dst` | `0x33` | Unsigned 32-bit quotient `ua / ub` (with division-by-zero guard) |
| **`REM`** | `7'b0000001` (`0x01`) | `src2` | `src1` | `3'b110` (`6`) | `dst` | `0x33` | Signed 32-bit remainder `sa % sb` (with division-by-zero & overflow guards) |
| **`REMU`** | `7'b0000001` (`0x01`) | `src2` | `src1` | `3'b111` (`7`) | `dst` | `0x33` | Unsigned 32-bit remainder `ua % ub` (with division-by-zero guard) |

### Table 2-2: `RV32M` Architectural Corner-Case Semantics (`DIV`, `DIVU`, `REM`, `REMU`)

Per the official RISC-V Unprivileged ISA Specification, integer division by zero and signed division overflow **never trap** (`CORE_OK` is maintained). Instead, `rv_core.h` produces the exact architectural values listed below:

| Condition | Dividend (`a = R[l][rs1]`) | Divisor (`b = R[l][rs2]`) | `DIV` (`f3=4`) | `DIVU` (`f3=5`) | `REM` (`f3=6`) | `REMU` (`f3=7`) |
| :--- | :--- | :--- | :--- | :--- | :--- | :--- |
| **Division by Zero** (`b == 0`) | Any 32-bit `a` | `0x0000_0000` | `0xFFFF_FFFF` (`-1`) | `0xFFFF_FFFF` ($2^{32}-1$) | `a` (Dividend) | `a` (Dividend) |
| **Signed Overflow** ($-2^{31} / -1$) | `0x8000_0000` (`-2147483648`) | `0xFFFF_FFFF` (`-1`) | `0x8000_0000` ($-2^{31}$) | `0x0000_0000` (`0`) | `0x0000_0000` (`0`) | `0x8000_0000` |
| **Normal Case** | `a` | `b != 0` | `ap_int<32>(sa / sb)` | `ap_uint<32>(ua / ub)` | `ap_int<32>(sa % sb)` | `ap_uint<32>(ua % ub)` |

---

### 2.3.5 Global Memory Instructions (`LW` `0x03`, `SW` `0x23`)

| Mnemonic | Format | `imm[11:0]` | `rs2` (`[24:20]`) | `rs1` (`[19:15]`) | `funct3` (`[14:12]`) | `rd` (`[11:7]`) | `opcode` (`[6:0]`) | Per-Lane Semantics |
| :--- | :--- | :--- | :--- | :--- | :--- | :--- | :--- | :--- |
| **`LW`** | I-Type | `inst[31:20]` | — (`imm[4:0]`) | `base` | `3'b010` (`2`) | `dst` | `7'b0000011` (`0x03`) | `addr[l] = R[l][rs1] + sext32(imm12)`; `R[l][rd] = MEM32[addr[l]]` |
| **`SW`** | S-Type | `{inst[31:25], inst[11:7]}` | `src` | `base` | `3'b010` (`2`) | — (`imm[4:0]`) | `7'b0100011` (`0x23`) | `addr[l] = R[l][rs1] + sext32(imm12)`; `MEM32[addr[l]] = R[l][rs2]` |

### Multi-Lane Address Pre-Validation & Serialization Guarantees

1. **Word-Only Access (`funct3 == 3'b010`)**: Sub-word loads and stores (`LB`, `LH`, `LBU`, `LHU`, `SB`, `SH` with `funct3 != 2`) set `lane_legal = false` in `EX` and immediately halt the CU with `CORE_ILLEGAL`.
2. **Pre-Validation of All Active Lanes Before External Side Effects**: During the `EX` stage, `m.address[l] = a + imm` is computed and checked for 4-byte alignment (`if (m.address[l].range(1, 0) != 0) alignment = true`) across **all active lanes** (`state.mask[l] == 1`) before entering `MEM`. Consequently, if Lane 3 has an unaligned store address (`addr[1:0] != 0`), `coreStop(next, CORE_ALIGNMENT)` aborts the instruction in `EX` *before* Lane 0, 1, or 2 can issue a `SW` request to physical DDR4.
3. **Deterministic Active-Lane Serialization (`coreNextLane`)**: In the `MEM` stage, the helper `coreNextLane<4>(state.mask, begin)` scans active lanes in ascending order (`0` $\rightarrow$ `1` $\rightarrow$ `2` $\rightarrow$ `3`), skipping any masked-off lane (`state.mask[l] == 0`) with zero bus overhead. Each active lane issues its own tagged 160-bit `MemoryRequest` and waits for its matching 128-bit `MemoryResponse` before `state.lane` advances to the next active lane.

---

### 2.3.6 Control Transfer (`0x63`, `0x6F`, `0x67`) & Custom GPGPU `HALT` (`0x2B`)

| Mnemonic | Format | `imm` | `rs2` (`[24:20]`) | `rs1` (`[19:15]`) | `funct3` (`[14:12]`) | `rd` (`[11:7]`) | `opcode` (`[6:0]`) | Per-Lane Target & Link Semantics |
| :--- | :--- | :--- | :--- | :--- | :--- | :--- | :--- | :--- |
| **`BEQ`** | B-Type | `imm13` | `src2` | `src1` | `3'b000` (`0`) | — | `0x63` | `target = (a == b) ? (ex.pc + imm) : (ex.pc + 4)` |
| **`BNE`** | B-Type | `imm13` | `src2` | `src1` | `3'b001` (`1`) | — | `0x63` | `target = (a != b) ? (ex.pc + imm) : (ex.pc + 4)` |
| **`BLT`** | B-Type | `imm13` | `src2` | `src1` | `3'b100` (`4`) | — | `0x63` | `target = (signed(a) < signed(b)) ? (ex.pc + imm) : (ex.pc + 4)` |
| **`BGE`** | B-Type | `imm13` | `src2` | `src1` | `3'b101` (`5`) | — | `0x63` | `target = (signed(a) >= signed(b)) ? (ex.pc + imm) : (ex.pc + 4)` |
| **`BLTU`** | B-Type | `imm13` | `src2` | `src1` | `3'b110` (`6`) | — | `0x63` | `target = (unsigned(a) < unsigned(b)) ? (ex.pc + imm) : (ex.pc + 4)` |
| **`BGEU`** | B-Type | `imm13` | `src2` | `src1` | `3'b111` (`7`) | — | `0x63` | `target = (unsigned(a) >= unsigned(b)) ? (ex.pc + imm) : (ex.pc + 4)` |
| **`JAL`** | J-Type | `imm21` | — | — | — | `dst` | `0x6F` | `R[l][rd] = ex.pc + 4`; `target = ex.pc + imm` |
| **`JALR`** | I-Type | `imm12` | — | `base` | `3'b000` (`0`) | `dst` | `0x67` | `R[l][rd] = ex.pc + 4`; `target = (a + imm) & 0xFFFFFFFEu` |
| **`HALT`** (`RET`) | Custom | `12'h000` | `5'd0` | `5'd0` | `3'b011` (`3`) | `5'd0` | `0x2B` | Exact 32-bit word **`0x0000302B`**: sets `wb.halt = true` (`running=0, halted=1`) |

Note on `HALT` (`0x0000302B`): `rv_core.h` checks `m.halt = (w == 0x302bu)` across the full 32-bit instruction word (`bits[31:15] == 0`, `funct3 == 3'b011`, `rd == 0`, `opcode == 7'b0101011`). Any other bit pattern with `opcode == 0x2B` fails `w == 0x302bu` and raises `CORE_ILLEGAL`.

---

## 2.4 Uniform Warp Control Flow & Fault Model (`CoreFault`)

### Uniform Branch Verification & `CORE_DIVERGENCE` Detection

In `coreTick<4>()`, all active lanes within a Compute Unit share a single Program Counter (`state.pc`). During the `EX` stage loop over lanes `l = 0..3`, each active lane computes its own next PC (`target`), which defaults to `ex.pc + 4` and is updated by `BEQ`/`BNE`/`BLT`/`BGE`/`BLTU`/`BGEU`, `JAL`, or `JALR`. Hardware verifies target alignment and cross-lane uniformity as follows:

```cpp
if (target.range(1, 0) != 0) alignment = true;
if (target_set && target != common_target) divergent = true;
common_target = target;
target_set = true;
```

- The first active lane initializes `common_target = target` and sets `target_set = true`.
- Every subsequent active lane compares its `target` against `common_target`. If any two active lanes within the same CU resolve to different target addresses (for example, Lane 0 takes a branch to `pc + imm` while Lane 1 falls through to `pc + 4`, or two lanes execute `JALR` with different register targets), `divergent` is set to `true`.
- At the end of `EX`, if `!legal` and `!alignment` are clean but `divergent == true`, the CU immediately halts via `coreStop(next, CORE_DIVERGENCE)` (`fault = 5`).

### Why Branchless Predication (`selp`) is Used for Lane-Varying Conditions

Because the hardware enforces strict warp uniformity on control-flow instructions (`0x63`, `0x67`), control-flow branches (`BEQ`, `BNE`, `BLT`, `BGE`, `BLTU`, `BGEU`) are reserved for **warp-uniform conditions**—such as loop termination checks where the induction counter advances uniformly across all 4 lanes in a CU or where all 4 lanes fall within the same grid bound.

For **lane-divergent data conditions** (such as `if (tid < n)`, clamp bounds, `min`/`max`, `abs`, or active frontier checks in BFS where individual lanes in the same CU take different paths), the compiler (`scripts/compile_cuda_to_rv32.py`) lowers PTX predicates (`setp.*`) and conditional selects (`selp.b32 d, a, b, p`) into **branchless arithmetic masks** using scratch register `x31`:

```text
# Branchless lowering of: d = (p != 0) ? a : b   (where p in {0, 1})
sub  x31, x0,  p      # x31 = 0 - p  => 0xFFFFFFFF if p==1, 0x00000000 if p==0
xor  d,   a,   b      # d   = a ^ b
and  d,   d,   x31    # d   = (a ^ b) & mask
xor  d,   d,   b      # d   = ((a ^ b) & mask) ^ b  => a if p==1, b if p==0
```

This 4-instruction sequence executes across all 4 SIMD lanes in lockstep without any branch instruction, guaranteeing `divergent == false` while computing per-lane conditional results in deterministic time.

### Complete Hardware Fault Model (`CoreFault`)

When `coreStop(next, fault)` is invoked, hardware sets `next.running = false`, `next.halted = false`, `next.fault = fault`, clears all five stage valid flags (`if/id/ex/mem/wb_stage.valid = false`), and clears `next.waiting_response = false`. Notice the priority order in `EX`: `!legal` (`CORE_ILLEGAL`) takes precedence over `alignment` (`CORE_ALIGNMENT`), which takes precedence over `divergent` (`CORE_DIVERGENCE`).

### Table 2-3: `CoreFault` Codes (`status[5:2]`) and Exact Triggering Conditions

| `CoreFault` Code | Symbolic Name | Pipeline Stage | Exact Hardware Trigger Condition (`rv_core.h`) |
| :--- | :--- | :--- | :--- |
| **`4'd0` (`0x0`)** | `CORE_OK` | All | Normal operation; no fault latched. |
| **`4'd1` (`0x1`)** | `CORE_ILLEGAL` | `EX` | `!legal`: Unsupported `opcode`, illegal `funct3` (e.g., non-word `0x03`/`0x23`, `0x63` `f3=2,3`, `0x67` `f3!=0`), or illegal `funct7` on `0x13`/`0x33`. |
| **`4'd2` (`0x2`)** | `CORE_ALIGNMENT` | `START` / `EX` | `in.start_pc[1:0] != 0` on `CMD_START`; or `m.address[l][1:0] != 0` on `LW`/`SW` for any active lane; or `target[1:0] != 0` on branch/jump for any active lane. |
| **`4'd3` (`0x3`)** | `CORE_MEMORY` | `MEM` | Matching memory response arrived with `response.fault == MEMORY_BUS_ERROR (1)` (or any non-zero fault $\le 1$ when `!bad_transaction && response[127:100] == 0`). |
| **`4'd4` (`0x4`)** | `CORE_PROTOCOL` | `MEM` | Matching memory response arrived after an earlier tag mismatch (`state.bad_transaction == 1`), or `in.response[127:100] != 0`, or `response.fault > MEMORY_BUS_ERROR` (`MEMORY_PROTOCOL_ERROR=2`, `MEMORY_ALIGNMENT_ERROR=3`, `MEMORY_UNSUPPORTED=4`). Also latches `memory_fault = MEMORY_PROTOCOL_ERROR`. |
| **`4'd5` (`0x5`)** | `CORE_DIVERGENCE` | `EX` | `divergent == true`: Two or more active lanes (`state.mask[l] == 1`) computed different `target` PCs during `EX` (and `!legal` and `!alignment` were false). |
| **`4'd6` (`0x6`)** | `CORE_FETCH` | `IF` | `in.instruction_valid && in.instruction_fault`: Instruction fetch address outside `[BASE_PC, BASE_PC + image_words*4)` or `modular_program_store` not committed. |

---

## 2.5 Per-CU Status Word (`128-bit`) & Snapshot Packet (`512-bit`)

Every tick, each Compute Unit exports a live 128-bit status vector `out.status = coreStatus(state)` (whose lower 32 bits are mapped directly to `CSR_CU{0..3}_STATUS` at `0xA000_0060..0x6C` and whose upper 64 bits `[127:64]` are mapped to `CSR_CU{0..3}_RETIRED` at `0xA000_0070..0x7C`). When `in.snapshot_request == true` (`CMD_SNAPSHOT`), each CU captures a 512-bit telemetry packet `next.snapshot = coreSnapshot(state, in.snapshot_sequence)`.

### Table 2-4: 128-Bit Per-CU Live Status Word (`coreStatus(state)`)

| Bit Range | Width | Field Name | Source in `CoreState<4>` | Description |
| :--- | :--- | :--- | :--- | :--- |
| **`[0]`** | `1` | `running` | `s.running` | `1` when CU is actively executing instructions; `0` when idle, halted, or faulted. |
| **`[1]`** | `1` | `halted` | `s.halted` | `1` when CU cleanly retired `HALT` (`0x0000302B`). |
| **`[5:2]`** | `4` | `fault` | `s.fault` | `CoreFault` code (`0` = `CORE_OK` .. `6` = `CORE_FETCH`). |
| **`[6]`** | `1` | `if_valid` | `s.if_stage.valid` | `1` when CU is in Stage 1 (`IF`). |
| **`[7]`** | `1` | `id_valid` | `s.id_stage.valid` | `1` when CU is in Stage 2 (`ID`). |
| **`[8]`** | `1` | `ex_valid` | `s.ex_stage.valid` | `1` when CU is in Stage 3 (`EX`). |
| **`[9]`** | `1` | `mem_valid` | `s.mem_stage.valid` | `1` when CU is in Stage 4 (`MEM`). |
| **`[10]`** | `1` | `wb_valid` | `s.wb_stage.valid` | `1` when CU is in Stage 5 (`WB`). |
| **`[11]`** | `1` | `waiting_response` | `s.waiting_response` | `1` when `MEM` stage has issued a `MemoryRequest` and awaits its `MemoryResponse`. |
| **`[15:12]`** | `4` | `reserved_0` | `4'h0` | Hardwired `0`. |
| **`[19:16]`** | `4` | `memory_fault` | `s.memory_fault` | `MemoryFault` code (`0` = `MEMORY_OK`, `1` = `BUS_ERROR`, `2` = `PROTOCOL_ERROR`, `3` = `ALIGNMENT_ERROR`, `4` = `UNSUPPORTED`). |
| **`[23:20]`** | `4` | `reserved_1` | `4'h0` | Hardwired `0`. |
| **`[31:24]`** | `8` | `lane` | `s.lane` | Current active SIMD lane index (`0..3`, or `4` when no active lanes remain) in `MEM`. |
| **`[63:32]`** | `32` | `pc` | `s.pc` | Last committed Program Counter (or `start_pc` upon launch). |
| **`[127:64]`** | `64` | `retired` | `s.retired` | Cumulative 64-bit count of instructions retired in `WB` since last `SOFTRESET`. |

### Table 2-5: 512-Bit Per-CU Telemetry Snapshot Packet (`coreSnapshot(state, sequence)`)

| Bit Range | Width | Field Name | Source in `CoreState<4>` | Description |
| :--- | :--- | :--- | :--- | :--- |
| **`[127:0]`** | `128` | `status` | `coreStatus(s)` | Full 128-bit `coreStatus` word at the instant `CMD_SNAPSHOT` was sampled. |
| **`[191:128]`** | `64` | `cycles` | `s.cycles` | Cumulative 64-bit count of HLS ticks elapsed on this CU since last `SOFTRESET`. |
| **`[255:192]`** | `64` | `requests` | `s.requests` | Cumulative 64-bit count of `MemoryRequest` packets accepted (`memory_valid && memory_ready`). |
| **`[319:256]`** | `64` | `responses` | `s.responses` | Cumulative 64-bit count of matching `MemoryResponse` packets received. |
| **`[383:320]`** | `64` | `bad_responses` | `s.bad_responses` | Cumulative 64-bit count of tag-mismatched responses rejected by `matches(req, rsp)`. |
| **`[399:384]`** | `16` | `sequence` | `sequence` | 16-bit command sequence number (`CSR_COMMAND[31:16]`) that triggered `CMD_SNAPSHOT`. |
| **`[431:400]`** | `32` | `mask` | `zext32(s.mask)` | Active lane bitmask (`bits[403:400] = s.mask[3:0]`, `bits[431:404] = 0`). |
| **`[447:432]`** | `16` | `transaction` | `s.transaction` | Current 16-bit per-CU memory transaction sequence counter (persists across `CMD_START`). |
| **`[463:448]`** | `16` | `epoch` | `s.epoch` | Current 16-bit launch epoch identifier. |
| **`[479:464]`** | `16` | `warp` | `s.warp` | Warp identifier (`16'h0000` in single-warp-per-CU configuration). |
| **`[487:480]`** | `8` | `cu` | `s.cu` | Compute Unit hardware ID (`8'd0`, `8'd1`, `8'd2`, or `8'd3`). |
| **`[511:488]`** | `24` | `reserved` | `24'h000000` | Hardwired `0`. |

### Per-Tick Event Bitmask (`out.events[31:0]`)

In addition to `status` and `snapshot`, `coreTick<4>()` produces a transient 32-bit `out.events` bitmask on every tick for hardware verification and testbench assertions:

- `events[0]`: `soft_reset` accepted (CU was stopped and state was cleared to `CoreState<4>()`).
- `events[1]`: `soft_reset` rejected (CU was `running`; accepted work is never cancelled mid-run by soft reset).
- `events[2]`: `start` accepted (CU was stopped with `active_mask != 0`).
- `events[3]`: `start` rejected (CU was already `running` or `active_mask == 0`).
- `events[4]`: `config_valid` register write accepted (`stopped && !start && config_lane < 4`).
- `events[5]`: `config_valid` register write rejected.
- `events[6]`: `snapshot_request` processed and latched into `next.snapshot`.


---


# Chapter 3: 4-CU Cluster Interconnect, Memory Protocol & AXI4 DDR Subsystem

This chapter specifies the hardware architecture and bit-exact RTL/HLS implementation of the 4-Compute-Unit (`4-CU`) cluster interconnect, the round-robin memory request arbiter, the exact-tag response router, the inter-CU barrier unit, the `160-bit`/`128-bit` internal memory packet protocol, the single-outstanding AXI4 master DDR bridge, and the shared instruction program store.

All behavioral rules, bit slice definitions, and state machine transitions in this chapter correspond 1-to-1 with the synthesized sources in [hls/src/modular/multi_core_system_verified.h](../../hls/src/modular/multi_core_system_verified.h), [hls/src/modular/multi_core_system.h](../../hls/src/modular/multi_core_system.h), [hls/src/modular/response_router.h](../../hls/src/modular/response_router.h), [hls/src/modular/memory_protocol.h](../../hls/src/modular/memory_protocol.h), [fpga/rtl/modular_axi_memory.v](../../fpga/rtl/modular_axi_memory.v), [fpga/rtl/modular_program_store.v](../../fpga/rtl/modular_program_store.v), and [fpga/rtl/modular_multi_core_adapter.v](../../fpga/rtl/modular_multi_core_adapter.v).

---

## 3.1 4-CU Compute Cluster Composition (`VerifiedMultiCoreState`)

The compute cluster (`VERIFIED_MULTI_CUS = 4`) is composed inside the bounded Vitis HLS tick engine `verifiedMultiCoreTick` ([hls/src/modular/multi_core_system_verified.h](../../hls/src/modular/multi_core_system_verified.h#L56)), synthesized as the RTL IP core `modular_multi_core_tick` ([tests/hls/modular/multi_core_smoke_top.cpp](../../tests/hls/modular/multi_core_smoke_top.cpp#L5)) and clocked by the physical shell adapter [fpga/rtl/modular_multi_core_adapter.v](../../fpga/rtl/modular_multi_core_adapter.v#L181).

### 3.1.1 Cluster Architectural State (`VerifiedMultiCoreState`)

```
+-----------------------------------------------------------------------------------+
|                         modular_multi_core_tick (HLS IP)                          |
|                                                                                   |
|  +-----------------+  +-----------------+  +-----------------+  +-----------------+
|  |  CoreState<4>   |  |  CoreState<4>   |  |  CoreState<4>   |  |  CoreState<4>   |
|  |      CU0        |  |      CU1        |  |      CU2        |  |      CU3        |
|  | (4 SIMD Lanes)  |  | (4 SIMD Lanes)  |  | (4 SIMD Lanes)  |  | (4 SIMD Lanes)  |
|  | launch_epoch[0] |  | launch_epoch[1] |  | launch_epoch[2] |  | launch_epoch[3] |
|  +---+---------+---+  +---+---------+---+  +---+---------+---+  +---+---------+---+
|      |         ^          |         ^          |         ^          |         ^   |
|      | Req     | Rsp      | Req     | Rsp      | Req     | Rsp      | Req     |   |
|      v         |          v         |          v         |          v         |   |
|  +------------------------------------------------------------------+         |   |
|  |          Round-Robin Request Arbiter (state.rr_ptr[2:0])         |         |   |
|  +-------------------------------+----------------------------------+         |   |
|                                  | 160-bit RequestBits                        |   |
|                                  v                                            |   |
|  +----------------------------------------------------------------------------+   |
|  |        Exact-ID Response Router (ResponseRouterState, 128-bit ResponseBits)    |
|  +--------------------------------------------------------------------------------+
|                                                                                   |
|  +--------------------------------------------------------------------------------+
|  |   Generation-Counted Barrier Unit (cu_active[3:0], arrivals[3:0], gen[31:0])   |
|  +--------------------------------------------------------------------------------+
+-----------------------------------------------------------------------------------+
```

`VerifiedMultiCoreState` ([hls/src/modular/multi_core_system_verified.h](../../hls/src/modular/multi_core_system_verified.h#L11)) maintains the complete architectural state of the 4-CU cluster across `ap_ctrl_hs` invocations:

| Field | Type | Reset Value | Architectural Role |
| --- | --- | --- | --- |
| `core[4]` | `CoreState<4>[4]` | Default (`running=0`) | Four independent 4-lane SIMD `RV32I` compute units (`CU0..CU3`). Array-partitioned completely along dimension 1 (`#pragma HLS ARRAY_PARTITION complete dim=1`) for parallel per-tick evaluation. |
| `router` | `ResponseRouterState` | Default (`valid=0`) | Single-entry opaque 128-bit response buffer and per-CU delivery telemetry. |
| `launch_epoch[4]` | `ap_uint<16>[4]` | `{0, 0, 0, 0}` | Per-CU monotonically increasing launch counter (`0..65535`). Tagged onto every memory request emitted by `CU[i]` to isolate in-flight transactions across kernel relaunches. |
| `cu_active` | `ap_uint<4>` | `4'b0000` | Bitmask of CUs currently participating in an active kernel launch (`cu_active[cu] = 1` on launch, cleared on `soft_reset[cu]` when stopped). |
| `barrier_arrivals` | `ap_uint<4>` | `4'b0000` | Bitmask of active CUs that have reached the current inter-CU barrier generation. |
| `barrier_generation` | `ap_uint<32>` | `32'd0` | Monotonically increasing barrier epoch counter; increments when `(cu_active & barrier_arrivals) == cu_active`. |
| `rr_ptr` | `ap_uint<3>` | `3'd0` | Stateful round-robin priority pointer (`0..3`) selecting which requesting CU wins downstream memory admission. |
| `cycles` | `ap_uint<64>` | `64'd0` | Total logical cluster ticks executed since the last `hard_reset`. |
| `requests` | `ap_uint<64>` | `64'd0` | Total memory requests admitted downstream (`selected < 4 && in.memory_ready`). |
| `responses` | `ap_uint<64>` | `64'd0` | Total memory responses accepted into the cluster router (`in.response_valid && routed.input_ready`). |

### 3.1.2 Per-CU Launch Epochs (`launch_epoch[0..3]`)

Each compute unit `cu` (`0..3`) is bound to its hardwired identity (`ci[cu].cu = cu`, `ci[cu].warp = cu`) and maintains an independent 16-bit launch epoch `state.launch_epoch[cu]` ([hls/src/modular/multi_core_system_verified.h](../../hls/src/modular/multi_core_system_verified.h#L103)):

1. **Increment on Valid Launch**: When `in.launch_valid[cu] == 1`, `!state.core[cu].running`, `in.launch_masks[cu*4 +: 4] != 0`, and `state.launch_epoch[cu] != 16'hFFFF`, the cluster increments `state.launch_epoch[cu]` by `1`, sets `state.cu_active[cu] = 1`, and passes the updated `next_epoch` into `ci[cu].epoch`.
2. **Saturation Guard**: Once `launch_epoch[cu]` reaches `65535` (`0xFFFF`), it saturates rather than wrapping to `0`, preventing epoch aliasing with reset state `0`.
3. **Persistence Across Soft Reset**: When `in.soft_reset[cu] == 1` and `!state.core[cu].running`, the cluster clears `state.cu_active[cu] = 0` and `state.barrier_arrivals[cu] = 0`, and resets `state.core[cu]` to `CoreState<4>()`. Critically, neither `state.launch_epoch[cu]` nor the per-CU `transaction` counter is cleared on a soft launch transition, ensuring any delayed bus response from a prior run carries a stale `(epoch, transaction)` tuple that cannot alias a newly launched kernel.

### 3.1.3 Top-Level Port Interface (`modular_multi_core_tick`)

The synthesized `modular_multi_core_tick` IP ([fpga/rtl/modular_multi_core_adapter.v](../../fpga/rtl/modular_multi_core_adapter.v#L181)) exposes an `ap_ctrl_hs` control handshake (`ap_clk`, `ap_rst`, `ap_start`, `ap_done`, `ap_idle`, `ap_ready`), 16 frozen input ports, and 11 output ports with companion `*_ap_vld` strobes captured into `seen[10:0]` by the RTL adapter:

| Port Name | Direction | Width | Slice / Encoding Specification |
| --- | --- | --- | --- |
| `ap_clk` / `ap_rst` | Input | `1` / `1` | `100 MHz` single clock domain (`aclk`) and active-high synchronous reset (`!aresetn`). |
| `ap_start` / `ap_done` / `ap_idle` / `ap_ready` | Control | `1` each | Standard Vitis HLS `ap_ctrl_hs` tick execution handshake driven by adapter `phase` (`IDLE -> START -> RUN -> COMMIT`). |
| `hard_reset` | Input | `1` | Asserted (`1'b1`) on the first initialization tick (`!initialized`) to zero `VerifiedMultiCoreState`. |
| `soft_reset` | Input | `4` | Per-CU soft reset pulse (`bit[cu]` resets `CU[cu]` if stopped). |
| `launch_valid` | Input | `4` | Per-CU kernel start pulse (`bit[cu]` launches `CU[cu]`). |
| `launch_pcs` | Input | `128` | Four 32-bit entry PCs: `bits[cu*32 + 31 : cu*32]` = `start_pc` for `CU[cu]`. |
| `launch_masks` | Input | `16` | Four 4-bit active SIMD lane masks: `bits[cu*4 + 3 : cu*4]` = `active_mask` for `CU[cu]`. |
| `config_valid` | Input | `4` | Per-CU register file write enable (`bit[cu]`). |
| `config_lane` | Input | `32` | Four 8-bit lane selectors: `bits[cu*8 + 7 : cu*8]` = target lane (`0..3`) for `CU[cu]`. |
| `config_register` | Input | `20` | Four 5-bit GPR selectors: `bits[cu*5 + 4 : cu*5]` = target register (`x0..x31`) for `CU[cu]`. |
| `config_data` | Input | `128` | Four 32-bit write payloads: `bits[cu*32 + 31 : cu*32]` = GPR write value for `CU[cu]`. |
| `instruction_valid` | Input | `4` | Per-CU instruction delivery valid strobe (`bit[cu]`). |
| `instruction` | Input | `128` | Four 32-bit `RV32I` instruction words: `bits[cu*32 + 31 : cu*32]` for `CU[cu]`. |
| `instruction_fault` | Input | `4` | Per-CU fetch fault indicator (`bit[cu] = 1` triggers `CORE_FETCH` fault `6` in `CU[cu]`). |
| `memory_ready` | Input | `1` | Downstream memory request admission ready (`initialized && !memory_valid` in adapter). |
| `response_valid` | Input | `1` | Upstream memory response valid (`initialized && response_full` in adapter). |
| `response` | Input | `128` | Upstream `128-bit` `ResponseBits` packet from `modular_axi_memory`. |
| `barrier_valid` | Input | `4` | Per-CU barrier arrival strobe (`bit[cu]`). |
| `barrier_id` | Input | `128` | Four 32-bit expected barrier generations: `bits[cu*32 + 31 : cu*32]`. |
| `done` + `done_ap_vld` | Output | `4` + `1` | Per-CU halted status (`next[cu].halted`). Captured on `vld[0]`. |
| `fault` + `fault_ap_vld` | Output | `4` + `1` | Per-CU fault status (`!next[cu].running && next[cu].fault != CORE_OK`). Captured on `vld[1]`. |
| `memory_valid` + `memory_valid_ap_vld` | Output | `1` + `1` | Arbitrated cluster memory request valid (`out.request_valid`). Captured on `vld[2]`. |
| `memory_request` + `memory_request_ap_vld` | Output | `160` + `1` | Arbitrated `160-bit` `RequestBits` packet from selected CU. Captured on `vld[3]`. |
| `response_ready` + `response_ready_ap_vld` | Output | `1` + `1` | Cluster response router ready (`routed.input_ready`). Captured on `vld[4]`. |
| `fetch_valid` + `fetch_valid_ap_vld` | Output | `4` + `1` | Per-CU instruction fetch request valid (`bit[cu]`). Captured on `vld[5]`. |
| `fetch_address` + `fetch_address_ap_vld` | Output | `128` + `1` | Four 32-bit byte PCs: `bits[cu*32 + 31 : cu*32]` for `CU[cu]`. Captured on `vld[6]`. |
| `status` + `status_ap_vld` | Output | `512` + `1` | Four 128-bit `coreStatus(next[cu])` words (`bits[cu*128 + 127 : cu*128]`). Captured on `vld[7]`. |
| `barrier_generation` + `*_ap_vld` | Output | `32` + `1` | Current 32-bit inter-CU barrier generation (`state.barrier_generation`). Captured on `vld[8]`. |
| `barrier_arrivals` + `*_ap_vld` | Output | `4` + `1` | Current 4-bit barrier arrival bitmap (`state.barrier_arrivals`). Captured on `vld[9]`. |
| `rr_ptr` + `rr_ptr_ap_vld` | Output | `3` + `1` | Current 3-bit round-robin arbiter pointer (`state.rr_ptr`). Captured on `vld[10]`. |

---

## 3.2 Round-Robin Memory Request Arbiter (`rr_ptr`)

All 4 Compute Units share a single serialized downstream AXI4 memory channel (`modular_axi_memory`). Contention across CUs in the `MEM` pipeline stage is resolved deterministically by a work-conserving, starvation-free round-robin arbiter controlled by `state.rr_ptr` ([hls/src/modular/multi_core_system_verified.h](../../hls/src/modular/multi_core_system_verified.h#L67)).

### 3.2.1 Exact Arbitration Algorithm

At the start of each cluster tick, the arbiter scans all `VERIFIED_MULTI_CUS = 4` compute units in cyclic order starting from `state.rr_ptr`:

```cpp
unsigned selected = VERIFIED_MULTI_CUS; // Sentinel 4 = no CU selected
for (unsigned offset = 0; offset < VERIFIED_MULTI_CUS; ++offset) {
#pragma HLS UNROLL
    unsigned pos = state.rr_ptr.to_uint() + offset;
    if (pos >= VERIFIED_MULTI_CUS) pos -= VERIFIED_MULTI_CUS;
    if (selected == VERIFIED_MULTI_CUS &&
        state.core[pos].running &&
        state.core[pos].mem_stage.valid &&
        state.core[pos].mem_stage.memory &&
        !state.core[pos].waiting_response) {
        selected = pos;
    }
}
```

A compute unit `pos` is eligible to request memory on the current tick if and only if all four predicates hold:
1. `state.core[pos].running == true`: The CU is actively executing a kernel.
2. `state.core[pos].mem_stage.valid == true`: The 5-stage non-overlapped pipeline is currently in the `MEM` stage.
3. `state.core[pos].mem_stage.memory == true`: The instruction in `MEM` is a load (`LW`) or store (`SW`).
4. `!state.core[pos].waiting_response`: The current active SIMD lane in `CU[pos]` has not yet had its request accepted downstream.

Note that wrap-around is computed via explicit subtraction (`if (pos >= 4) pos -= 4`) rather than modulo division, avoiding unnecessary divider logic in synthesis while preserving exact 4-input priority rotation:

| `state.rr_ptr` | Priority Order (`offset = 0, 1, 2, 3`) |
| --- | --- |
| `3'd0` | `CU0` $\rightarrow$ `CU1` $\rightarrow$ `CU2` $\rightarrow$ `CU3` |
| `3'd1` | `CU1` $\rightarrow$ `CU2` $\rightarrow$ `CU3` $\rightarrow$ `CU0` |
| `3'd2` | `CU2` $\rightarrow$ `CU3` $\rightarrow$ `CU0` $\rightarrow$ `CU1` |
| `3'd3` | `CU3` $\rightarrow$ `CU0` $\rightarrow$ `CU1` $\rightarrow$ `CU2` |

### 3.2.2 Single-Request Admission Latch & Backpressure Rules

Downstream admission between `modular_multi_core_tick`, `modular_multi_core_adapter`, and `modular_axi_memory` operates as a single-request elastic latch (`memory_valid` / `memory_request`, conceptually the single-entry `inflight_valid` / `inflight_req` staging register between the cluster and the AXI4 bridge):

1. **Exclusive `memory_ready` Gating**: Inside `verifiedMultiCoreTick`, only the winning compute unit (`cu == selected`) receives the downstream ready signal:
   ```cpp
   ci[cu].memory_ready = in.memory_ready && (selected == cu);
   ```
   All non-selected CUs (`cu != selected`) see `ci[cu].memory_ready = false`. Even if multiple CUs simultaneously assert `committed[cu].memory_valid` in their local `MEM` stage, only `CU[selected]` is permitted to transition `next[selected].waiting_response = true` and increment `next[selected].requests`.
2. **Backpressure When `in.memory_ready == 0`**: In [fpga/rtl/modular_multi_core_adapter.v](../../fpga/rtl/modular_multi_core_adapter.v#L497), the adapter computes `t_memready <= initialized && !memory_valid`. Whenever the adapter's outbound request latch `memory_valid` is still occupied waiting for `modular_axi_memory` to return to `IDLE` (`memory_ready == 1`), `t_memready` is `0`. Consequently:
   - `ci[selected].memory_ready` evaluates to `false`.
   - `CU[selected]` holds its `MEM` stage at the current `lane` with `waiting_response = false`.
   - `state.rr_ptr` does **not** advance (`selected < 4 && in.memory_ready` is false).
3. **Commit Latch into Adapter**: When `t_memready == 1` and the HLS tick outputs `s_mem == 1` (`out.request_valid`), the adapter's `COMMIT` phase latches `memory_valid <= 1'b1` and `memory_request <= s_request` ([fpga/rtl/modular_multi_core_adapter.v](../../fpga/rtl/modular_multi_core_adapter.v#L549)), holding the 160-bit request stable until `modular_axi_memory` accepts it on `memory_valid && memory_ready`.

### 3.2.3 Starvation-Free Fairness via `(selected + 1) & 3`

Upon admission of a request from `CU[selected]` (`selected < 4 && in.memory_ready`), the priority pointer advances immediately to the state immediately following the winner ([hls/src/modular/multi_core_system_verified.h](../../hls/src/modular/multi_core_system_verified.h#L139)):

```cpp
if (selected < VERIFIED_MULTI_CUS && in.memory_ready) {
    state.rr_ptr = (selected == VERIFIED_MULTI_CUS - 1)
                 ? ap_uint<3>(0) : ap_uint<3>(selected + 1);
    state.requests = state.requests + 1;
}
```

Advancing `rr_ptr` to `(selected + 1) & 3` (rather than `(rr_ptr + 1) & 3`) guarantees **work-conserving, starvation-free fairness**:
- If `rr_ptr == 0` and only `CU2` and `CU3` have pending requests, `CU2` wins (`selected = 2`) and `rr_ptr` jumps directly to `3`, giving `CU3` highest priority on the next tick.
- `CU2` is placed at the lowest priority slot in the rotation for the next cycle. Because each CU has at most 4 active SIMD lanes and cannot issue a new lane request until its current `waiting_response` clears, any requesting CU is guaranteed service after at most $K - 1 \le 3$ intervening admissions from peer CUs.

---

## 3.3 Tag-Matched Response Router & Anti-Aliasing Guarantees

Returning `128-bit` `ResponseBits` packets from `modular_axi_memory` are buffered in the adapter (`response_full`, `response_q`) and fed into `responseRouterTick` ([hls/src/modular/response_router.h](../../hls/src/modular/response_router.h#L69)).

### 3.3.1 Exact-CU Routing (`rsp.cu < 4`)

The response router (`ResponseRouterState`) is a single-packet registered stage (`state.valid`, `state.response`) that routes responses by comparing the full 8-bit `cu` tag (`response[71:64]`) against each compute unit index `0..3` without truncation or modulo masking:

```
                         128-bit ResponseBits (in.input_data)
                                         |
                                         v
                   +-------------------------------------------+
                   |  Admission Check: cu = input_data[71:64]  |
                   +---------------------+---------------------+
                                         |
                    +--------------------+--------------------+
                    | cu < 4                                  | cu >= 4
                    v                                         v
      +---------------------------+             +---------------------------+
      | Latch next.valid = true   |             | Consume & Drop Packet:    |
      | next.response = input_data|             | next.invalid_ids++        |
      +-------------+-------------+             | next.invalid_fault = true |
                    |                           | next.last_invalid_cu = cu |
                    v                           +---------------------------+
      +---------------------------+
      | Exact 8-bit Equality Demux|
      | destination == cu (0..3)  |
      +---+-------+-------+---+---+
          |       |       |   |
          v       v       v   v
         CU0     CU1     CU2 CU3  (out.valid_bus[cu], out.data_bus[cu*128 +: 128])
```

1. **Per-CU Ready Bus (`ready_bus[3:0]`)**: Each `CU[cu]` asserts `ready_bus[cu] = 1` if and only if `state.core[cu].running && state.core[cu].mem_stage.valid && state.core[cu].mem_stage.memory && state.core[cu].waiting_response` ([hls/src/modular/multi_core_system_verified.h](../../hls/src/modular/multi_core_system_verified.h#L79)).
2. **Drain & Delivery**: When `state.valid == true` and `destination = state.response[71:64]`, the router asserts `out.valid_bus[destination] = 1` and drives `out.data_bus[destination*128 +: 128] = state.response`. If `in.ready_bus[destination] == 1`, `draining` becomes `true`, `next.valid` clears to `false`, and `next.delivered` / `next.delivered_cu[destination]` increment.
3. **Invalid CU ID Rejection (`cu >= 4`)**: When a new packet is accepted (`in.input_valid && out.input_ready`) with `in.input_data[71:64] >= 4`, the router consumes the transfer on the input interface (`next.accepted++`), increments `next.invalid_ids`, latches `next.invalid_fault = true` and `next.last_invalid_cu = cu`, and leaves `next.valid = false` so no misrouted response is ever delivered to `CU0..CU3`.

### 3.3.2 Per-Core 5-Tuple Tag Verification & `bad_responses` Handling

When `routed.valid_bus[cu]` delivers a response to `CU[cu]`, `coreTick` ([hls/src/modular/rv_core.h](../../hls/src/modular/rv_core.h#L256)) reconstructs the expected `MemoryRequest` directly from the frozen `MEM` stage architectural registers (`state.transaction`, `state.epoch`, `state.cu`, `state.warp`, `state.lane`) and calls `matches(request, response)` ([hls/src/modular/memory_protocol.h](../../hls/src/modular/memory_protocol.h#L69)):

$$\text{matches}(p, r) \iff (p.\text{transaction} = r.\text{transaction}) \land (p.\text{epoch} = r.\text{epoch}) \land (p.\text{cu} = r.\text{cu}) \land (p.\text{warp} = r.\text{warp}) \land (p.\text{lane} = r.\text{lane})$$

| Condition | Core Action in `rv_core.h` | Architectural Guarantee |
| --- | --- | --- |
| **`!matches(request, response)`** (Stale/Mismatched Tag) | `next.bad_responses = state.bad_responses + 1;` `next.bad_transaction = true;` `next.waiting_response` remains `true`. | The mismatched packet is **consumed and discarded** from the router (`out.response_ready = true`), but the core **does not** retire the in-flight memory operation. It continues waiting (`waiting_response == true`) so the real in-flight AXI transaction is properly drained when it arrives. |
| **`matches(request, response)` after prior `bad_transaction`**, or `response[127:100] != 0`, or `response.fault > MEMORY_BUS_ERROR` | `next.responses++`, `next.transaction++`, `next.waiting_response = false`, `next.memory_fault = MEMORY_PROTOCOL_ERROR`, `coreStop(next, CORE_PROTOCOL)`. | Once the real in-flight transaction finally arrives and drains the bus, the poisoned `bad_transaction` flag or malformed response header deterministically halts the CU with `CORE_PROTOCOL` (`fault = 4`). |
| **`matches(request, response)` with `response.fault == MEMORY_BUS_ERROR (1)`** | `next.responses++`, `next.transaction++`, `next.waiting_response = false`, `next.memory_fault = response.fault`, `coreStop(next, CORE_MEMORY)`. | Downstream AXI4 `SLVERR`/`DECERR` or out-of-window address halts the CU with `CORE_MEMORY` (`fault = 3`). |
| **`matches(request, response)` with `response.fault == MEMORY_OK (0)` and `!state.bad_transaction`** | Writes `response.data` into `next.mem_stage.value[lane]` (for `LW`), increments `next.transaction`, clears `waiting_response`, and advances `next.lane` to `coreNextLane(mask, lane + 1)` (or `WB` stage if all active lanes finished). | Normal lockstep SIMD lane progression. |

---

## 3.4 Hardware Barrier Unit (`BarrierUnitState<4>`)

The cluster includes a hardware generation-counted inter-CU barrier tracker embedded in `VerifiedMultiCoreState` ([hls/src/modular/multi_core_system_verified.h](../../hls/src/modular/multi_core_system_verified.h#L15)) and `MultiCoreSystemState<4>` ([hls/src/modular/multi_core_system.h](../../hls/src/modular/multi_core_system.h#L18)).

### 3.4.1 Barrier Registers & Participation Mask

- **`cu_active[3:0]`**: Tracks which CUs were launched as part of the current workload. A partial-CU launch (e.g., `eff_cu_mask = 4'b0011` launching only `CU0` and `CU1`) sets `cu_active = 4'b0011`.
- **`barrier_arrivals[3:0]`**: Per-CU arrival bitmap for the current barrier phase.
- **`barrier_generation[31:0]`**: 32-bit generation counter initialized to `0` on `hard_reset` and exposed to the host via `CSR_BARRIER_GEN (0x80)`, while `barrier_arrivals[3:0]` and `rr_ptr[2:0]` are exposed via `CSR_BARRIER_STATE / CFG_READBACK (0x84)`.

### 3.4.2 Generation Matching & Release Semantics

On every cluster tick, each CU's barrier arrival port (`in.barrier_valid[cu]`, `in.barrier_id[cu*32 +: 32]`) is evaluated before checking for cluster-wide release ([hls/src/modular/multi_core_system_verified.h](../../hls/src/modular/multi_core_system_verified.h#L128)):

```cpp
// 1. Per-CU arrival registration (requires exact generation match)
if (in.barrier_valid[cu] &&
    in.barrier_id.range(cu * 32 + 31, cu * 32) == state.barrier_generation) {
    state.barrier_arrivals[cu] = 1;
}

// 2. Cluster-wide release check across all currently active CUs
ap_uint<4> combined = state.cu_active & state.barrier_arrivals;
if (state.cu_active != 0 && combined == state.cu_active) {
    state.barrier_generation = state.barrier_generation + 1;
    state.barrier_arrivals = 0;
}
```

1. **Anti-Stale Generation Guard**: A CU asserting `barrier_valid[cu]` only sets `barrier_arrivals[cu] = 1` if its supplied 32-bit `barrier_id` equals the current `state.barrier_generation`. Duplicate or early/late arrivals with mismatched generation IDs are ignored.
2. **Atomic Release & Epoch Advance**: On the exact tick where the last active CU arrives (`(cu_active & barrier_arrivals) == cu_active` with `cu_active != 0`), `barrier_generation` increments by `1` and `barrier_arrivals` resets to `4'b0000` in the same cycle.

---

## 3.5 Internal Memory Protocol (`160-bit RequestBits` & `128-bit ResponseBits`)

The wire protocol between the HLS compute cluster and the RTL AXI4 memory controller is defined by explicit bit-slice packing functions in [hls/src/modular/memory_protocol.h](../../hls/src/modular/memory_protocol.h) (`MEMORY_MESSAGE_VERSION = 1`). Hardware modules never rely on C++ struct padding.

### 3.5.1 `160-Bit RequestBits` Layout (`packRequest` / `unpackRequest`)

```
 159          135 134    133 132       129 128   127   120 119   104 103    96 95     80 79        64 63     32 31        0
+----------------+----------+-------------+-----+---------+---------+---------+---------+------------+---------+-----------+
|  reserved (0)  |size_log2 | byte_enable |write|  lane   |  warp   |   cu    |  epoch  |transaction |  data   |  address  |
|    (25 bits)   | (2 bits) |  (4 bits)   |(1b) | (8 bits)|(16 bits)| (8 bits)|(16 bits)|  (16 bits) |(32 bits)| (32 bits) |
+----------------+----------+-------------+-----+---------+---------+---------+---------+------------+---------+-----------+
```

| Bit Slice | Width | Field Name | C++ Type | Default / Valid Values & Hardware Semantics |
| --- | --- | --- | --- | --- |
| `[31:0]` | `32` | `address` | `ap_uint<32>` | Absolute 32-bit physical byte address in DDR (`0x6000_0000..0x63FF_FFFF`). Must be 4-byte aligned (`address[1:0] == 2'b00`). |
| `[63:32]` | `32` | `data` | `ap_uint<32>` | 32-bit store write payload when `write == 1` (`SW`); forced to `32'd0` when `write == 0` (`LW`). |
| `[79:64]` | `16` | `transaction` | `ap_uint<16>` | Per-CU monotonically increasing request sequence ID; echoed verbatim in `ResponseBits[47:32]`. |
| `[95:80]` | `16` | `epoch` | `ap_uint<16>` | Per-CU kernel launch epoch (`launch_epoch[cu]`); echoed verbatim in `ResponseBits[63:48]`. |
| `[103:96]` | `8` | `cu` | `ap_uint<8>` | Originating Compute Unit ID (`0..3`); echoed verbatim in `ResponseBits[71:64]`. |
| `[119:104]` | `16` | `warp` | `ap_uint<16>` | Originating warp ID (`cu` in `verifiedMultiCoreTick`); echoed verbatim in `ResponseBits[87:72]`. |
| `[127:120]` | `8` | `lane` | `ap_uint<8>` | Originating SIMD lane ID (`0..3`); echoed verbatim in `ResponseBits[95:88]`. |
| `[128]` | `1` | `write` | `bool` | Transfer direction: `1'b0` = Load (`LW`), `1'b1` = Store (`SW`). |
| `[132:129]` | `4` | `byte_enable` | `ap_uint<4>` | Byte lane strobes. Must be `4'b1111` (`15`) for full 32-bit word accesses; any other value triggers `MEMORY_UNSUPPORTED (4)`. |
| `[134:133]` | `2` | `size_log2` | `ap_uint<2>` | $\log_2(\text{transfer bytes})$. Must be `2'd2` (4 bytes); any other value triggers `MEMORY_UNSUPPORTED (4)`. |
| `[159:135]` | `25` | `reserved` | `ap_uint<25>` | Reserved zero (`25'd0`). Any non-zero bit triggers `MEMORY_UNSUPPORTED (4)` in `modular_axi_memory`. |

### 3.5.2 `128-Bit ResponseBits` Layout (`packResponse` / `unpackResponse`)

```
 127                  100 99       96 95     88 87     72 71     64 63     48 47        32 31        0
+------------------------+-----------+---------+---------+---------+---------+------------+-----------+
|      reserved (0)      |   fault   |  lane   |  warp   |   cu    |  epoch  |transaction |   data    |
|       (28 bits)        | (4 bits)  | (8 bits)|(16 bits)| (8 bits)|(16 bits)|  (16 bits) | (32 bits) |
+------------------------+-----------+---------+---------+---------+---------+------------+-----------+
```

| Bit Slice | Width | Field Name | C++ Type | Hardware Semantics |
| --- | --- | --- | --- | --- |
| `[31:0]` | `32` | `data` | `ap_uint<32>` | 32-bit read payload from `m_axi_rdata` on `LW` (`fault == 0`); `32'd0` on `SW` or faulted transfers. |
| `[47:32]` | `16` | `transaction` | `ap_uint<16>` | Echoed from `memory_request[79:64]`. |
| `[63:48]` | `16` | `epoch` | `ap_uint<16>` | Echoed from `memory_request[95:80]`. |
| `[71:64]` | `8` | `cu` | `ap_uint<8>` | Echoed from `memory_request[103:96]`. Inspected by `ResponseRouter` to select target `CU0..CU3`. |
| `[87:72]` | `16` | `warp` | `ap_uint<16>` | Echoed from `memory_request[119:104]`. |
| `[95:88]` | `8` | `lane` | `ap_uint<8>` | Echoed from `memory_request[127:120]`. |
| `[99:96]` | `4` | `fault` | `ap_uint<4>` | `MemoryFault` completion status code (`0..4`). |
| `[127:100]` | `28` | `reserved` | `ap_uint<28>` | Hardwired to `28'd0`. Non-zero values trigger `CORE_PROTOCOL` (`fault = 4`) inside `rv_core.h`. |

Notice that `memory_request[127:64]` (the 64-bit tag bundle `{lane, warp, cu, epoch, transaction}`) maps directly to `response[95:32]`. In [fpga/rtl/modular_axi_memory.v](../../fpga/rtl/modular_axi_memory.v#L101), the bridge initializes the response register on request acceptance with:

```verilog
response <= {28'b0, request_fault, memory_request[127:64], 32'b0};
```

### 3.5.3 `MemoryFault` Encodings & Architectural Mapping

In [hls/src/modular/memory_protocol.h](../../hls/src/modular/memory_protocol.h#L12) and [fpga/rtl/modular_axi_memory.v](../../fpga/rtl/modular_axi_memory.v#L62), the 4-bit `fault` field (`response[99:96]`) encodes transaction completion status. (Note: In the hardware implementation, aperture/address bounds violations and AXI `SLVERR`/`DECERR` responses share code `1` (`MEMORY_BUS_ERROR` / address-or-bus fault), while `rv_core.h` treats any `response.fault > MEMORY_BUS_ERROR` as a protocol/pre-check fault):

| `fault[3:0]` | Enum Name (`memory_protocol.h`) | Architectural / Spec Role | Trigger Condition in `modular_axi_memory.v` | Resulting `CoreFault` in `rv_core.h` |
| --- | --- | --- | --- | --- |
| `4'd0` | `MEMORY_OK` | Normal completion | `request_fault == 0`, `m_axi_rresp == 2'b00` (or `m_axi_bresp == 2'b00`), `rid/bid == 0`, and `rlast == 1`. | `CORE_OK (0)` |
| `4'd1` | `MEMORY_BUS_ERROR` | Address Aperture Fault / Downstream Bus Error (`MEMORY_ADDRESS_FAULT` / `MEMORY_BUS_ERROR`) | Pre-AXI check `!window_ok` (address outside `0x6000_0000..0x63FF_FFFF`), **or** downstream AXI4 `m_axi_rresp != 2'b00` / `m_axi_bresp != 2'b00`. | `CORE_MEMORY (3)` (`status[19:16] = 1`) |
| `4'd2` | `MEMORY_PROTOCOL_ERROR` | AXI4 Protocol Violation | `m_axi_rid != 0`, `!m_axi_rlast` on single-beat read, or `m_axi_bid != 0` on write completion; also set in `rv_core.h` on tag mismatch (`bad_transaction`). | `CORE_PROTOCOL (4)` (`status[19:16] = 2`) |
| `4'd3` | `MEMORY_ALIGNMENT_ERROR` | Unaligned Address | Pre-AXI check `memory_request[1:0] != 2'b00` when `request_fault` is not `4`. | `CORE_PROTOCOL (4)` (`response.fault > 1`) |
| `4'd4` | `MEMORY_UNSUPPORTED` | Unsupported Request Format | Pre-AXI check `memory_request[159:135] != 0`, `size_log2 != 2'd2`, or `byte_enable != 4'd15`. | `CORE_PROTOCOL (4)` (`response.fault > 1`) |
| `4'd5..15` | Reserved (`> MEMORY_UNSUPPORTED`) | Reserved / Unallocated | Never emitted by `modular_axi_memory.v`; caught by `response.fault > MEMORY_BUS_ERROR` in `rv_core.h`. | `CORE_PROTOCOL (4)` |

---

## 3.6 AXI4 Master DDR Bridge (`modular_axi_memory.v`)

`modular_axi_memory` ([fpga/rtl/modular_axi_memory.v](../../fpga/rtl/modular_axi_memory.v#L8)) bridges the internal `160-bit`/`128-bit` packet interface to a 32-bit uncached AXI4 master interface (`M_AXI`) connected to the Zynq UltraScale+ `S_AXI_HPC0_FPD` port.

### 3.6.1 Physical Window Enforcement (`0x6000_0000..0x63FF_FFFF`)

In [fpga/rtl/modular_multi_kv260_wrapper.v](../../fpga/rtl/modular_multi_kv260_wrapper.v#L121), the bridge is parameterized with 64-bit bounds corresponding to the 64 MiB `no-map` reserved DDR region on the Kria KV260:
- `BASE_ADDR = 64'h0000_0000_6000_0000`
- `LIMIT_ADDR = 64'h0000_0000_63FF_FFFF`

Before issuing any AXI4 transfer, the bridge zero-extends `memory_request[31:0]` to 64 bits (`address_ext = {32'b0, memory_request[31:0]}`), computes the inclusive end byte of the 4-byte word (`last_byte = address_ext + 64'd3`), and evaluates `window_ok` ([fpga/rtl/modular_axi_memory.v](../../fpga/rtl/modular_axi_memory.v#L55)):

```verilog
wire [63:0] address_ext = {32'b0, memory_request[31:0]};
wire [63:0] last_byte   = address_ext + 64'd3;
wire window_ok = (BASE_ADDR <= LIMIT_ADDR) &&
                 (BASE_ADDR <= 64'hffffffff) &&
                 (LIMIT_ADDR <= 64'hffffffff) &&
                 (address_ext >= BASE_ADDR) &&
                 (last_byte <= LIMIT_ADDR) &&
                 (last_byte <= 64'hffffffff);
```

Using 64-bit arithmetic prevents 32-bit wrap-around hazards at `0xFFFF_FFFD..0xFFFF_FFFF` and ensures invalid parameter configurations (`BASE_ADDR > LIMIT_ADDR` or bounds above 4 GiB) fail closed (`window_ok == 0`). Addresses are absolute and are never rebased.

### 3.6.2 Pre-AXI Fault Precedence (`4 -> 3 -> 1 -> 0`)

Combinational pre-validation (`request_fault[3:0]`) enforces a strict deterministic priority order ([fpga/rtl/modular_axi_memory.v](../../fpga/rtl/modular_axi_memory.v#L62)):

```verilog
wire [3:0] request_fault =
    (memory_request[159:135] != 0 || memory_request[134:133] != 2 ||
     memory_request[132:129] != 15) ? 4'd4 : // 1st priority: MEMORY_UNSUPPORTED (4)
    (memory_request[1:0] != 0)      ? 4'd3 : // 2nd priority: MEMORY_ALIGNMENT_ERROR (3)
    !window_ok                      ? 4'd1 : // 3rd priority: MEMORY_BUS_ERROR / Aperture (1)
                                      4'd0 ; // 4th priority: MEMORY_OK (0)
```

When `request_fault != 4'd0`, the FSM transitions directly from `IDLE` to `RESPONSE` in 1 clock cycle without asserting `m_axi_arvalid`, `m_axi_awvalid`, or `m_axi_wvalid`.

### 3.6.3 6-State AXI4 Master FSM Specification

```
                              +-----------------------------------+
                              |               IDLE                |
                              |        (memory_ready = 1)         |
                              +----+------------+------------+----+
                                   |            |            |
            memory_valid &&        |            |            | memory_valid &&
            request_fault == 0 &&  |            |            | request_fault != 0
            !write (LW)            |            |            | (Blocked Pre-AXI)
                                   v            |            |
                        +--------------------+  |            |
                        |     READ_ADDR      |  |            |
                        | (m_axi_arvalid = 1)|  |            |
                        +---------+----------+  |            |
             m_axi_arready == 1   |             |            |
                                  v             |            |
                        +--------------------+  |            |
                        |     READ_DATA      |  |            |
                        | (m_axi_rready = 1) |  |            |
                        +---+------------+---+  |            |
         m_axi_rvalid &&    |            |      |            |
         !m_axi_rlast       |            |      |            |
         (protocol_fault=1) |            |      |            |
                            v            |      |            |
                  +------------------+   |      |            |
                  |    READ_DRAIN    |   |      |            |
                  | (m_axi_rready=1) |   |      |            |
                  +--------+---------+   |      |            |
                           |             |      |            |
         m_axi_rvalid &&   |  rlast == 1 |      | write == 1 |
         m_axi_rlast       |             |      v    (SW)    |
                           |             |  +-------------+  |
                           |             |  |    WRITE    |  |
                           |             |  | aw/w/b SMs  |  |
                           |             |  +------+------+  |
                           |             |         |         |
                           |             |  bvalid & bready  |
                           +-------------+----+----+---------+
                                              |
                                              v
                              +-------------------------------+
                              |           RESPONSE            |
                              |     (response_valid = 1)      |
                              +---------------+---------------+
                                              |
                                              | response_ready == 1
                                              v
                                         (Back to IDLE)
```

| State | Encoding | Active AXI / Internal Outputs | Transition & Data Path Rules |
| --- | --- | --- | --- |
| `IDLE` | `3'd0` | `memory_ready = 1` | On `memory_valid && memory_ready`: latches `address_q <= memory_request[31:0]`, `data_q <= memory_request[63:32]`, clears `aw_done <= 0, w_done <= 0`, and pre-packs `response <= {28'b0, request_fault, memory_request[127:64], 32'b0}`. Branches to `RESPONSE` if `request_fault != 0`, `WRITE` if `memory_request[128] == 1`, or `READ_ADDR` if `memory_request[128] == 0`. |
| `READ_ADDR` | `3'd1` | `m_axi_arvalid = 1`, `araddr = address_q`, `arlen = 0`, `arsize = 3'd2`, `arburst = 2'b01` | Holds read address stable until `m_axi_arvalid && m_axi_arready`, then transitions to `READ_DATA`. |
| `READ_DATA` | `3'd2` | `m_axi_rready = 1` | On `m_axi_rvalid && m_axi_rready`: if `m_axi_rid != 0 || !m_axi_rlast`, sets `response[99:96] <= 4'd2` (`MEMORY_PROTOCOL_ERROR`) and sticky `protocol_fault <= 1`; else if `m_axi_rresp != 0`, sets `response[99:96] <= 4'd1` (`MEMORY_BUS_ERROR`); else captures `response[31:0] <= m_axi_rdata`. Transitions to `RESPONSE` if `m_axi_rlast == 1`, or `READ_DRAIN` if `m_axi_rlast == 0`. |
| `READ_DRAIN` | `3'd3` | `m_axi_rready = 1` | Consumes aberrant multi-beat read bursts after a missing `RLAST` in `READ_DATA`. Remains in `READ_DRAIN` until `m_axi_rvalid && m_axi_rready && m_axi_rlast`, then enters `RESPONSE`. |
| `WRITE` | `3'd4` | `m_axi_awvalid = !aw_done`, `m_axi_wvalid = !w_done`, `m_axi_bready = aw_done && w_done` | Drives `AW` (`awaddr = address_q`, `awlen = 0`, `awsize = 3'd2`) and `W` (`wdata = data_q`, `wstrb = 4'hF`, `wlast = 1`) independently. Sets `aw_done <= 1` on `AW` handshake and `w_done <= 1` on `W` handshake. Once both complete, asserts `m_axi_bready`. On `m_axi_bvalid && m_axi_bready`: if `m_axi_bid != 0`, sets `response[99:96] <= 4'd2` and `protocol_fault <= 1`; else if `m_axi_bresp != 0`, sets `response[99:96] <= 4'd1`. Transitions to `RESPONSE`. |
| `RESPONSE` | `3'd5` | `response_valid = 1` | Holds `response[127:0]` until `response_valid && response_ready`, then returns to `IDLE`. |

All fixed AXI4 master attributes (`m_axi_awid`, `m_axi_arid`, `m_axi_awlock`, `m_axi_arlock`, `m_axi_awcache`, `m_axi_arcache`, `m_axi_awprot`, `m_axi_arprot`, `m_axi_awqos`, `m_axi_arqos`) are tied to `0`, enforcing uncached, non-modifiable single-beat (`LEN = 0`, `SIZE = 3'd2`, `BURST = 2'b01`) transfers.

---

## 3.7 Multi-Port Instruction Program Store (`modular_program_store.v`)

The cluster instruction memory is implemented by `modular_program_store` ([fpga/rtl/modular_program_store.v](../../fpga/rtl/modular_program_store.v#L6)) coupled with the 4-CU fetch multiplexer in `modular_multi_core_adapter` ([fpga/rtl/modular_multi_core_adapter.v](../../fpga/rtl/modular_multi_core_adapter.v#L455)).

### 3.7.1 4-CU Instruction Fetch Multiplexing (`s_fetch[3:0]` $\rightarrow$ Shared Store)

Inside `modular_multi_core_tick`, all 4 CUs present simultaneous combinational instruction fetch requests (`out.fetch_valid[3:0]`, `out.fetch_address[127:0]`). In `modular_multi_core_adapter`, these four per-CU fetch ports (`s_fetch[0..3]`, `s_pc[cu*32 +: 32]`) are buffered into four per-CU instruction registers (`ins_full[3:0]`, `ins_q[127:0]`, `ifault_q[3:0]`) via a deterministic priority multiplexer over the single `modular_program_store`:

```
  CU0..CU3 Fetch Ports (s_fetch[3:0], s_pc[127:0])
         |
         v
  +-----------------------------------------------------------------+
  | Per-CU Ownership Tracker (cu_fetch_owned[3:0], !ins_full[3:0])  |
  | Priority Scan: CU0 -> CU1 -> CU2 -> CU3 when !fetch_owned       |
  +------------------------------+----------------------------------+
                                 | fetch_req_valid, fetch_req_address
                                 v
  +-----------------------------------------------------------------+
  |              modular_program_store (1-Cycle Read)               |
  |  Checks: committed == 1 && fetch_address_ok && word_valid[idx]  |
  +------------------------------+----------------------------------+
                                 | instruction_valid, instruction, instruction_fault
                                 v
  +-----------------------------------------------------------------+
  | Per-CU Instruction Latch: ins_full[fetch_cu] <= 1               |
  | ins_q[fetch_cu*32 +: 32] <= instruction, ifault_q[fetch_cu]     |
  +-----------------------------------------------------------------+
```

1. **Per-CU Fetch Ownership (`cu_fetch_owned[3:0]`)**: At the `COMMIT` boundary of an HLS tick, for each `c` in `0..3`:
   - If `t_instruction_valid[c] && s_fetch[c]`, the CU consumed its buffered instruction, so `ins_full[c] <= 1'b0` and `cu_fetch_owned[c] <= 1'b0`.
   - Else if `s_fetch[c] && !cu_fetch_owned[c]`, the adapter marks `cu_fetch_owned[c] <= 1'b1`.
2. **Store Request Dispatch**: Whenever `initialized && !fetch_owned && !fetch_req_valid`, the adapter selects the lowest-indexed CU `c` (`0..3`) with `cu_fetch_owned[c] && !ins_full[c]`, sets `fetch_owned <= 1'b1`, `fetch_cu <= c`, `fetch_req_valid <= 1'b1`, and `fetch_req_address <= s_pc[c*32 +: 32]`.
3. **1-Cycle Store Read**: When `modular_program_store` accepts `fetch_req_valid && fetch_req_ready`, it registers `fetch_pending <= 1` and returns `instruction_valid = 1` on the next clock edge. The adapter captures `ins_q[fetch_cu*32 +: 32] <= instruction`, `ifault_q[fetch_cu] <= instruction_fault`, sets `ins_full[fetch_cu] <= 1'b1`, and releases `fetch_owned <= 1'b0` so the next requesting CU can be serviced immediately.

### 3.7.2 `WORDS` (`PROGRAM_WORDS`) Parameterization (`256` vs. `1024` Words)

The instruction capacity of `modular_program_store` is governed by the Verilog integer parameter `WORDS` (`BASE_PC = 32'h0000_0000`):

| Parameter Scope | Parameter Value | Byte Capacity | Valid PC Range (`BASE_PC = 0`) | Source Location |
| --- | --- | --- | --- | --- |
| **Module Default (`modular_program_store.v`) & Baseline Bitstream** | `WORDS = 256` | `1 KiB` (`256 x 32-bit`) | `0x0000_0000 .. 0x0000_03FC` | [fpga/rtl/modular_program_store.v](../../fpga/rtl/modular_program_store.v#L7) |
| **Expanded 4-CU Shell & Board Wrapper (`modular_multi_core_top.v` / `modular_multi_kv260_wrapper.v`)** | `PROGRAM_WORDS = 1024` | `4 KiB` (`1024 x 32-bit`) | `0x0000_0000 .. 0x0000_0FFC` | [fpga/rtl/modular_multi_core_top.v](../../fpga/rtl/modular_multi_core_top.v#L8), [fpga/rtl/modular_multi_kv260_wrapper.v](../../fpga/rtl/modular_multi_kv260_wrapper.v#L120) |

Internally, `modular_program_store` allocates:
- `reg [31:0] ram [0:STORAGE_WORDS-1]`: Synchronous instruction RAM without asynchronous reset (allowing Vivado to infer LUTRAM/BRAM primitives cleanly).
- `reg [STORAGE_WORDS-1:0] word_valid`: Per-word validity bitmask cleared on `aresetn == 0` or loader `BEGIN (2'd0)`, and set bit-by-bit (`word_valid[load_index] <= 1`) on loader `WRITE (2'd1)`.

### 3.7.3 Sealed State (`committed`) Enforcement & Fetch Fault Generation

`modular_program_store` enforces strict separation between an open staging image (`image_open == 1, committed == 0`) and a sealed executable image (`image_open == 0, committed == 1`):

```verilog
wire [63:0] fetch_ext   = {32'd0, fetch_req_address};
wire [63:0] image_limit = BASE_EXT + {32'd0, words_q} * 64'd4;
wire [31:0] fetch_index = (fetch_req_address - BASE_PC) >> 2;
wire fetch_address_ok   = CONFIG_OK && (fetch_req_address[1:0] == 0) &&
                          (fetch_ext >= BASE_EXT) && (fetch_ext < image_limit);
```

When a fetch request is accepted (`fetch_req_valid && fetch_req_ready`), the store defaults to a fail-closed fault state (`instruction <= 32'd0`, `instruction_fault <= 1'b1`) and only clears `instruction_fault <= 1'b0` if all three sealing invariants hold ([fpga/rtl/modular_program_store.v](../../fpga/rtl/modular_program_store.v#L140)):

1. **Image Sealed (`committed == 1'b1`)**: A valid `COMMIT (2'd2)` command has sealed the program store (`image_valid == 1`). Fetching from an uninitialized store or after `BEGIN (2'd0)` (while `image_open == 1`) immediately returns `instruction = 0, instruction_fault = 1`.
2. **Aligned & Within Committed Prefix (`fetch_address_ok == 1'b1`)**: `fetch_req_address[1:0] == 2'b00` and `BASE_PC <= fetch_req_address < BASE_PC + words_q * 4`. Words written to RAM at indices `>= words_q` (beyond the committed `image_words` count) are unreachable and generate `instruction_fault = 1`.
3. **Word Valid (`word_valid[fetch_index] == 1'b1`)**: Defense-in-depth check verifying that the addressed word slot was explicitly written prior to commit.

When `instruction_fault == 1` is returned to a running CU in the `IF` stage, `coreTick` immediately halts that CU via `coreStop(next, CORE_FETCH)` (`fault = 6`).


---


# Chapter 4: AXI4-Lite Control Plane, CSR Register Map & Program Loader Protocol

This chapter specifies the bit-accurate architecture of the AXI4-Lite host control plane (`0xA000_0000 .. 0xA000_FFFF`), the address decoding and response-code translation network, the complete Control and Status Register (`CSR`) bank (`0x0000 .. 0x0084`), the hardware 16-thread `CFG_AUTOSEED` engine, the sequenced command/acknowledgment protocol (`COMMAND` / `ACK`), and the staged program loader (`0x0100 .. 0x011C`).

All register offsets, bitfields, strobe checks, and state machine transitions in this specification correspond directly to the synthesized RTL in [fpga/rtl/modular_multi_kv260_wrapper.v](../../fpga/rtl/modular_multi_kv260_wrapper.v), [fpga/rtl/modular_multi_core_top.v](../../fpga/rtl/modular_multi_core_top.v), [fpga/rtl/modular_axil_bridge.v](../../fpga/rtl/modular_axil_bridge.v), [fpga/rtl/modular_host_backend.v](../../fpga/rtl/modular_host_backend.v), [fpga/rtl/modular_multi_core_adapter.v](../../fpga/rtl/modular_multi_core_adapter.v), and [fpga/rtl/modular_program_store.v](../../fpga/rtl/modular_program_store.v).

---

## 4.1 Control Aperture Address Decoding (`0xA000_0000..0xA000_FFFF`)

Host MMIO accesses from the Zynq UltraScale+ Processing System (`M_AXI_HPM0_FPD`, configured to a 32-bit native data width and exposed in Linux via `/dev/uio4` at physical base `0xA000_0000`, `64 KiB` aperture) traverse a four-stage non-aliasing control pipeline:

```
  ARM Cortex-A53 Host MMIO (M_AXI_HPM0_FPD: 0xA000_0000 .. 0xA000_FFFF)
         |
         v
  +-------------------------------------------------------------------------+
  | 1. modular_multi_kv260_wrapper.v (Top-Level High-16 Aperture Guard)     |
  |    addr[31:16] == 16'hA000 -> {16'h0000, addr[15:0]}                    |
  |    addr[31:16] != 16'hA000 -> {16'hFFFF, addr[15:0]} (Poison Address)   |
  +------------------------------------+------------------------------------+
                                       | local_awaddr / local_araddr
                                       v
  +-------------------------------------------------------------------------+
  | 2. modular_axil_bridge.v (Single-Outstanding AXI4-Lite Serialization)   |
  |    Serializes AW+W and AR into backend_req_{valid,write,address,data,   |
  |    strb}; maps reserved 2'b01 (EXOKAY) -> 2'b10 (SLVERR).               |
  +------------------------------------+------------------------------------+
                                       | backend_req_*
                                       v
  +-------------------------------------------------------------------------+
  | 3. modular_host_backend.v (Full 32-Bit Address Decoder & Loader Staging)|
  |    - address_q[1:0] != 2'b00        -> DECERR (2'b11)                   |
  |    - 0x0000_0000 .. 0x0000_00FC     -> Forward to system_req_*          |
  |    - 0x0000_0100 .. 0x0000_011C     -> Local Loader Bank & load_valid   |
  |    - >= 0x0000_0120 (incl. 0xFFFF*) -> DECERR (2'b11)                   |
  +-----------------+-------------------------------------+-----------------+
                    | 0x0000..0x00FC                      | 0x0100..0x011C
                    v                                     v
  +-----------------------------------+ +-----------------------------------+
  | 4a. modular_multi_core_adapter.v  | | 4b. modular_program_store.v       |
  |     System CSR Bank (0x00..0x84)  | |     BEGIN / WRITE / COMMIT FSM    |
  +-----------------------------------+ +-----------------------------------+
```

### 4.1.1 High-16 Aperture Translation (`modular_multi_kv260_wrapper.v`)

Rather than blindly truncating upper address bits (which would cause out-of-aperture addresses to silently alias valid CSRs), [fpga/rtl/modular_multi_kv260_wrapper.v](../../fpga/rtl/modular_multi_kv260_wrapper.v#L114) explicitly checks `s_axi_awaddr[31:16]` and `s_axi_araddr[31:16]` against `16'hA000`:

```verilog
wire [31:0] local_awaddr = s_axi_awaddr[31:16] == 16'ha000 ?
    {16'h0000, s_axi_awaddr[15:0]} : {16'hffff, s_axi_awaddr[15:0]};
wire [31:0] local_araddr = s_axi_araddr[31:16] == 16'ha000 ?
    {16'h0000, s_axi_araddr[15:0]} : {16'hffff, s_axi_araddr[15:0]};
```

- Any transaction within `0xA000_0000 .. 0xA000_FFFF` translates to local offset `0x0000_0000 .. 0x0000_FFFF`.
- Any transaction outside `0xA000_xxxx` is rewritten to the poison prefix `0xFFFF_xxxx`, which is guaranteed to fail the full 32-bit decode in `modular_host_backend.v` and return `AXI_DECERR (2'b11)`.

### 4.1.2 AXI4-Lite Serialization (`modular_axil_bridge.v`)

`modular_axil_bridge` ([fpga/rtl/modular_axil_bridge.v](../../fpga/rtl/modular_axil_bridge.v#L8)) converts independent `AW`, `W`, and `AR` channels into a single serialized request (`backend_req_valid`, `backend_req_ready`, `backend_req_write`, `backend_req_address`, `backend_req_data`, `backend_req_strb`):
- Write channels (`aw_full`, `w_full`) and read channel (`ar_full`) remain occupied until the corresponding `BVALID && BREADY` or `RVALID && RREADY` handshake retires the transaction.
- When both a write (`aw_full && w_full && !write_issued`) and a read (`ar_full && !read_issued`) are simultaneously pending in `IDLE`, the flip-flop `prefer_write` alternates strictly (`1 -> 0 -> 1`) between writes and reads to prevent read/write starvation.
- Response codes (`s_axi_bresp`, `s_axi_rresp`) use standard AXI encodings (`2'b00 = OKAY`, `2'b10 = SLVERR`, `2'b11 = DECERR`), with `2'b01` defensively mapped to `2'b10` (`SLVERR`).

### 4.1.3 Sub-Aperture Routing & Narrow/Unaligned Strobe Rules (`modular_host_backend.v`)

In the `DECODE` state (`state == 3'd1`), `modular_host_backend` ([fpga/rtl/modular_host_backend.v](../../fpga/rtl/modular_host_backend.v#L89)) evaluates the full 32-bit `address_q`:

| Local Offset (`address_q`) | Physical Address | Target Module | Alignment & Write Strobe (`s_axi_wstrb`) Enforcement |
| --- | --- | --- | --- |
| `address_q[1:0] != 2'b00` (Any unaligned byte offset) | `0xA000_xxxx` with `addr[1:0] != 0` | Rejected in `modular_host_backend` | Immediately returns `AXI_DECERR (2'b11)` (`backend_rsp_data = 0`) without forwarding to CSRs or Loader. |
| `0x0000_0000 .. 0x0000_00FC` | `0xA000_0000 .. 0xA000_00FC` | `modular_multi_core_adapter` (`SYSTEM_SEND -> SYSTEM_WAIT`) | Unmapped offsets in `0x00..0xFC` return `AXI_DECERR (2'b11)`. Writes to read-only CSRs, reads of `COMMAND (0x14)`, or narrow strobes (`s_axi_wstrb != 4'hF`) on atomic command/trigger registers (`COMMAND 0x14`, `CFG_DATA 0x4C`, `CFG_AUTOSEED 0x50`) return `AXI_SLVERR (2'b10)`. |
| `0x0000_0100 .. 0x0000_011C` | `0xA000_0100 .. 0xA000_011C` | `modular_host_backend` + `modular_program_store` | Writes to `0x100..0x10C` return `AXI_SLVERR (2'b10)`. Writes to `0x110..0x118` while `engine_busy && strb_q != 0` return `AXI_SLVERR (2'b10)`. Reads or narrow writes (`strb_q != 4'hF`) to `LOADER_CMD (0x11C)` return `AXI_SLVERR (2'b10)`. |
| `0x0000_0120 .. 0xFFFF_FFFC` | `0xA000_0120 .. 0xA000_FFFC` (and out-of-aperture `0xFFFF_xxxx`) | Rejected in `modular_host_backend` | Immediately returns `AXI_DECERR (2'b11)`. |

---

## 4.2 Complete CSR Register Map (`0x0000..0x0084`)

The system CSR bank is implemented in `modular_multi_core_adapter` ([fpga/rtl/modular_multi_core_adapter.v](../../fpga/rtl/modular_multi_core_adapter.v#L339)). All registers are 32 bits wide.

### 4.2.1 Master CSR Summary Table (`0x0000 .. 0x0084`)

| Offset | Physical Addr | Register Name | Access | Reset Value | Tick Sync | Summary Description |
| --- | --- | --- | --- | --- | --- | --- |
| `0x00` | `0xA000_0000` | `ID` | RO | `0x4D435301` | Immediate | ASCII magic `"MCS1"` (`Modular Core System v1`). |
| `0x04` | `0xA000_0004` | `VERSION` | RO | `0x00010004` | Immediate | `[31:16]=1` (Major v1), `[15:0]=4` (4 Compute Units). |
| `0x08` | `0xA000_0008` | `CAPS` | RO | `0x0004000F` | Immediate | `[19:16]=4` (4 SIMD lanes/CU), `[3:0]=0xF` (CU0..CU3 mask). |
| `0x0C` | `0xA000_000C` | `STATUS` | RO | `0x00000000` | Immediate | Aggregate cluster status (`busy`, `halted`, `enabled`, `cu_done[11:8]`, `cu_fault[15:12]`). |
| `0x10` | `0xA000_0010` | `ENABLE` (`IRQ_ENABLE` / Launch Gate) | RW | `0x00000000` | Immediate | `[0]=enabled` master launch gate (`SLVERR` + `irq_pending[2]` if written while `any_busy`). |
| `0x14` | `0xA000_0014` | `COMMAND` | WO | — | `1` tick (`START`/`SOFTRESET`) or Imm (`SNAPSHOT`) | Sequenced command doorbell: `[31:16]=seq`, `[7:0]=opcode` (`1`=START, `5`=SOFTRESET, `6`=SNAPSHOT). |
| `0x18` | `0xA000_0018` | `ACK` | RO | `0x00000000` | Immediate | Last command acknowledgment: `[31:16]=ack_seq`, `[1:0]=ack_err`. |
| `0x1C` | `0xA000_001C` | `IRQ_MASK` (`IRQ_ENABLE`) | RW | `0x00000000` | Immediate | `[3:0]` interrupt output mask (`irq <= |(irq_pending & irq_mask)`). |
| `0x20` | `0xA000_0020` | `IRQ_PENDING` | RW1C | `0x00000000` | Immediate | `[3:0]` write-1-to-clear interrupt pending flags (`DONE`, `FAULT`, `REJECTED`, `SNAPSHOT`). |
| `0x24` | `0xA000_0024` | `PC_LO` | RW | `0x00000000` | Immediate | 32-bit kernel entry byte PC (`pc_lo[1:0]` must be `2'b00` on `START`). |
| `0x28` | `0xA000_0028` | `PC_HI` | RW | `0x00000000` | Immediate | Upper 32 bits of entry PC (must be `32'd0` for `RV32I` `START`). |
| `0x2C` | `0xA000_002C` | `WORK` | RW | `0x00000000` | Immediate | Dual-mode work descriptor (4-bit broadcast mask `0x01..0x0F` or 20-bit explicit `[19:0]`). |
| `0x30` | `0xA000_0030` | `SNAP_LO` | RO | `0x00000000` | Immediate | `snap_val[31:0]`: lower 32 bits of total retired instructions captured by `SNAPSHOT`. |
| `0x34` | `0xA000_0034` | `SNAP_HI` | RO | `0x00000000` | Immediate | `snap_val[63:32]`: upper 32 bits of total retired instructions captured by `SNAPSHOT`. |
| `0x38` | `0xA000_0038` | `SNAP_SEQ` | RO | `0x00000000` | Immediate | `[15:0]=snap_seq`: command sequence number that captured `snap_val`. |
| `0x40` | `0xA000_0040` | `CFG_CU` | RW | `0x00000000` | Immediate | `[1:0]=cfg_cu`: target CU (`0..3`) for manual GPR seeding (`SLVERR` if `any_busy`). |
| `0x44` | `0xA000_0044` | `CFG_LANE` | RW | `0x00000000` | Immediate | `[7:0]=cfg_lane`: target SIMD lane (`0..3`) for manual GPR seeding (`SLVERR` if `any_busy`). |
| `0x48` | `0xA000_0048` | `CFG_REG` | RW | `0x00000000` | Immediate | `[4:0]=cfg_reg`: target RISC-V GPR (`x0..x31`) for manual seeding (`SLVERR` if `any_busy`). |
| `0x4C` | `0xA000_004C` | `CFG_DATA` | RW | `0x00000000` | `1` HLS tick | Triggers 1-tick write of `wdata` into `CU[cfg_cu].registers[cfg_lane][cfg_reg]`. |
| `0x50` | `0xA000_0050` | `CFG_AUTOSEED` | RW | `0x00000000` | `4` HLS ticks | Hardware 16-thread autoseeder: writes `x3 = base + cu*4 + lane` across all 16 threads. |
| `0x60` | `0xA000_0060` | `CU_STATUS0` | RO | `0x00000000` | Immediate | `s_status[31:0]`: live pipeline/fault/lane telemetry for `CU0`. |
| `0x64` | `0xA000_0064` | `CU_STATUS1` | RO | `0x00000000` | Immediate | `s_status[159:128]`: live pipeline/fault/lane telemetry for `CU1`. |
| `0x68` | `0xA000_0068` | `CU_STATUS2` | RO | `0x00000000` | Immediate | `s_status[287:256]`: live pipeline/fault/lane telemetry for `CU2`. |
| `0x6C` | `0xA000_006C` | `CU_STATUS3` | RO | `0x00000000` | Immediate | `s_status[415:384]`: live pipeline/fault/lane telemetry for `CU3`. |
| `0x70` | `0xA000_0070` | `CU_RETIRED0` | RO | `0x00000000` | Immediate | `s_status[95:64]`: lower 32 bits of retired warp instructions on `CU0`. |
| `0x74` | `0xA000_0074` | `CU_RETIRED1` | RO | `0x00000000` | Immediate | `s_status[223:192]`: lower 32 bits of retired warp instructions on `CU1`. |
| `0x78` | `0xA000_0078` | `CU_RETIRED2` | RO | `0x00000000` | Immediate | `s_status[351:320]`: lower 32 bits of retired warp instructions on `CU2`. |
| `0x7C` | `0xA000_007C` | `CU_RETIRED3` | RO | `0x00000000` | Immediate | `s_status[479:448]`: lower 32 bits of retired warp instructions on `CU3`. |
| `0x80` | `0xA000_0080` | `BARRIER_GEN` | RO | `0x00000000` | Immediate | `s_barrier_gen[31:0]`: current inter-CU barrier generation counter. |
| `0x84` | `0xA000_0084` | `CFG_READBACK` (`BARRIER_STATE`) | RO | `0x00000000` | Immediate | `{25'd0, s_barrier_arrivals[3:0], s_rr_ptr[2:0]}`: live barrier arrivals & round-robin pointer. |

---

### 4.2.2 Detailed Bitfield Breakdown by Register Group

#### 1. Identity & Capability Registers (`ID 0x00`, `VERSION 0x04`, `CAPS 0x08`)

- **`ID (0x00)` = `0x4D435301`** (Read-Only):
  - `[31:24] = 0x4D ('M')`, `[23:16] = 0x43 ('C')`, `[15:8] = 0x53 ('S')`, `[7:0] = 0x01`.
- **`VERSION (0x04)` = `0x00010004`** (Read-Only):
  - `[31:16] = 16'h0001`: Major architecture revision `1`.
  - `[15:0] = 16'h0004`: Physical Compute Unit count (`4` CUs; distinguishes the 4-CU cluster from the 1-CU `0x00010000` design).
- **`CAPS (0x08)` = `0x0004000F`** (Read-Only):
  - `[31:20] = 12'h000`: Reserved (`0`).
  - `[19:16] = 4'h4`: SIMD lanes per Compute Unit (`4` lanes/CU).
  - `[15:4] = 12'h000`: Reserved (`0`).
  - `[3:0] = 4'hF`: Bitmask of populated Compute Units (`CU0..CU3`).

#### 2. Aggregate Cluster Status (`STATUS 0x0C`) and Telemetry (`CFG_READBACK 0x84`)

In [fpga/rtl/modular_multi_core_adapter.v](../../fpga/rtl/modular_multi_core_adapter.v#L344), reading `STATUS (0x0C)` returns `{16'd0, s_fault, s_done, 5'd0, enabled, all_halted, any_busy}`, while the live round-robin arbiter pointer `s_rr_ptr[2:0]` and barrier arrival bitmap `s_barrier_arrivals[3:0]` are exposed in `CFG_READBACK / BARRIER_STATE (0x84)` (`{25'd0, s_barrier_arrivals, s_rr_ptr}`):

```
 STATUS (0x0C):
 31               16 15        12 11         8 7          3   2         1          0
+-------------------+------------+------------+------------+-----+------------+----------+
|   reserved (0)    |s_fault[3:0]| s_done[3:0]|reserved (0)| en  | all_halted | any_busy |
+-------------------+------------+------------+------------+-----+------------+----------+
```

| Register & Bits | Field Name | Hardware Derivation & Semantics |
| --- | --- | --- |
| `STATUS[0]` | `any_busy` (`busy`) | `(\|cu_running) \|\| (\|pending_launch)` where `cu_running = {s_status[384], s_status[256], s_status[128], s_status[0]}`. Asserted (`1`) immediately when `START` is accepted and remains `1` until all launched CUs stop running. |
| `STATUS[1]` | `all_halted` (`halted`) | `(active_cu_mask != 4'd0) && ((s_done & active_cu_mask) == active_cu_mask) && !any_busy`. Asserted (`1`) when every CU in `active_cu_mask` has cleanly executed `RET` (`0x0000302B`). |
| `STATUS[2]` | `enabled` | Reflects `ENABLE[0]` (`0x10`). Note: on a successful 4-CU completion (`active_cu_mask == 4'hF`), `STATUS` reads `0x0000_0F06` (`s_done = 4'hF`, `enabled = 1`, `all_halted = 1`, `any_busy = 0`). |
| `STATUS[7:3]` | `reserved` | Hardwired to `5'b00000`. |
| `STATUS[11:8]` | `cu_done[3:0]` (`s_done`) | Per-CU halted flags: `bit[8+i] = next[i].halted` for `CU0..CU3`. |
| `STATUS[15:12]` | `cu_fault[3:0]` (`s_fault`) | Per-CU fault flags: `bit[12+i] = (!next[i].running && next[i].fault != CORE_OK)` for `CU0..CU3`. (Aggregate fault condition is `\|s_fault`). |
| `STATUS[31:16]` | `reserved` | Hardwired to `16'h0000` in [fpga/rtl/modular_multi_core_adapter.v](../../fpga/rtl/modular_multi_core_adapter.v#L344). (Note: `s_rr_ptr[2:0]` and `s_barrier_arrivals[3:0]` are read from offset `0x84`, where `bits[2:0] = s_rr_ptr` and `bits[6:3] = s_barrier_arrivals`). |

#### 3. Enable, Interrupt Mask & Write-1-to-Clear Pending (`0x10`, `0x1C`, `0x20`)

- **`ENABLE (0x10)`**:
  - `bit[0]`: Master execution enable (`enabled`). Must be `1` before issuing `COMMAND = START`.
  - Writing to `0x10` with `csr_req_strb != 0` while `any_busy == 1` is rejected with `AXI_SLVERR (2'b10)` and sets `irq_pending[2] <= 1'b1` (`IRQ_REJECTED`).
- **`IRQ_MASK (0x1C)`** and **`IRQ_PENDING (0x20)`**:
  - The external active-high interrupt line to the Zynq GIC (`PL_PS_IRQ0`) is driven every cycle by `irq <= |(irq_pending & irq_mask)`.
  - Writing to `IRQ_PENDING (0x20)` with `csr_req_strb[0] == 1` performs a **Write-1-to-Clear (`W1C`)** operation:
    ```verilog
    irq_pending <= irq_pending & ~csr_req_data[3:0];
    ```
    Writing `0` to a bit leaves that pending bit unchanged; writing `1` clears it. If a hardware event sets an `irq_pending` bit in the `COMMIT` state on the same cycle, the hardware assignment takes precedence.

| Bit | Flag Name | Set Condition in Hardware | Cleared By |
| --- | --- | --- | --- |
| `[0]` | `IRQ_DONE` | Active CUs transition from running to stopped (`{status[384],..} != 0 -> {s_status[384],..} == 0`) with `(s_done & active_cu_mask) == active_cu_mask`. | `W1C` write `1` to `IRQ_PENDING[0]` or `CMD_SOFTRESET`. |
| `[1]` | `IRQ_FAULT` | Active CUs stop with `(s_fault & active_cu_mask) != 0`, or any CU raises a new fault (`(s_fault & ~fault) != 0`). Also latches `needs_reset <= 1'b1`. | `W1C` write `1` to `IRQ_PENDING[1]` or `CMD_SOFTRESET`. |
| `[2]` | `IRQ_REJECTED` | Any rejected `COMMAND` (`0x14`) write, or any write to `ENABLE (0x10)`, `PC_LO (0x24)`, `PC_HI (0x28)`, or `WORK (0x2C)` while `any_busy == 1`. | `W1C` write `1` to `IRQ_PENDING[2]` or `CMD_SOFTRESET`. |
| `[3]` | `IRQ_SNAPSHOT` | Valid `COMMAND` write with `opcode == 6` (`CMD_SNAPSHOT`). | `W1C` write `1` to `IRQ_PENDING[3]` or `CMD_SOFTRESET`. |

#### 4. Launch Configuration (`PC_LO 0x24`, `PC_HI 0x28`, `WORK 0x2C`)

- **`PC_LO (0x24)` & `PC_HI (0x28)`**: Byte-mergeable (`merge_bytes`) when `!any_busy`. On `START`, `pc_lo` is broadcast to all 4 CUs (`pending_launch_pcs <= {4{pc_lo}}`), requiring `pc_hi == 32'd0` and `pc_lo[1:0] == 2'b00`.
- **`WORK (0x2C)` — Dual-Mode Work Descriptor**: `modular_multi_core_adapter` supports both the **4-bit legacy broadcast lane mask** (`0x0000_0001 .. 0x0000_000F`) and the **20-bit explicit per-CU + per-lane mask** (`0x0001_0001 .. 0x000F_FFFF`) via the combinational decoder in [fpga/rtl/modular_multi_core_adapter.v](../../fpga/rtl/modular_multi_core_adapter.v#L155):

```verilog
wire [3:0]  eff_cu_mask    = (work[19:16] == 4'd0) ? 4'hF : work[19:16];
wire [15:0] eff_lane_masks = (work[19:16] == 4'd0) ? {4{work[3:0]}} : work[15:0];
wire lane_masks_ok =
    (!eff_cu_mask[0] || (eff_lane_masks[3:0]   != 4'd0)) &&
    (!eff_cu_mask[1] || (eff_lane_masks[7:4]   != 4'd0)) &&
    (!eff_cu_mask[2] || (eff_lane_masks[11:8]  != 4'd0)) &&
    (!eff_cu_mask[3] || (eff_lane_masks[15:12] != 4'd0)) &&
    ((work[19:16] != 4'd0) ? (work[31:20] == 12'd0) : (work[31:4] == 28'd0));
```

```
 Mode A — 4-Bit Legacy Broadcast Mask (work[19:16] == 4'h0):
 31                                              4 3               0
+-------------------------------------------------+-----------------+
|               Must be Zero (28'd0)              | bcast_lanes[3:0]|
+-------------------------------------------------+-----------------+
  -> eff_cu_mask    = 4'hF (All 4 CUs active)
  -> eff_lane_masks = {4{work[3:0]}} (Replicated across CU3, CU2, CU1, CU0)

 Mode B — 20-Bit Explicit Multi-CU / Per-Lane Mask (work[19:16] != 4'h0):
 31                   20 19       16 15     12 11      8 7       4 3       0
+-----------------------+-----------+---------+---------+---------+---------+
|  Must be Zero (12'd0) |cu_mask[3:0|cu3_lanes|cu2_lanes|cu1_lanes|cu0_lanes|
+-----------------------+-----------+---------+---------+---------+---------+
  -> eff_cu_mask    = work[19:16]
  -> eff_lane_masks = work[15:0]
```

*(Note on bit positions: in the hardware RTL `modular_multi_core_adapter.v`, `work[19:16]` holds the 4-bit `cu_mask` and `work[15:0]` holds the 16-bit per-CU `lane_masks` `{cu3[3:0], cu2[3:0], cu1[3:0], cu0[3:0]}`. When all 4 CUs and all 16 lanes are enabled, `work = 0x000F_FFFF`, which is identical under either `[19:16] | [15:0]` or `[19:4] | [3:0]` bit conventions!)*

To pass `lane_masks_ok` on `START`:
1. `work != 32'd0` and `eff_cu_mask != 4'd0`.
2. Every enabled CU (`eff_cu_mask[c] == 1`) must have a non-zero 4-bit lane mask (`eff_lane_masks[c*4 +: 4] != 4'd0`).
3. Upper reserved bits must be zero (`work[31:4] == 0` in Mode A; `work[31:20] == 0` in Mode B).

#### 5. Telemetry Snapshot Registers (`SNAP_LO 0x30`, `SNAP_HI 0x34`, `SNAP_SEQ 0x38`)

`total_retired` is continuously summed across all 4 CUs from the upper 64 bits of each CU's 128-bit status word (`s_status[cu*128 + 64 +: 64]`):

$$\text{total\_retired}[63:0] = \sum_{c=0}^{3} \text{CU}_c.\text{retired}[63:0]$$

When `COMMAND` is written with `opcode = 6` (`SNAPSHOT`), the adapter atomically latches `snap_val <= total_retired` (`SNAP_LO = snap_val[31:0]`, `SNAP_HI = snap_val[63:32]`) and `snap_seq <= csr_req_data[31:16]` (`SNAP_SEQ[15:0]`).

#### 6. Manual Register Seeding (`0x40..0x4C`) & 4-Tick Hardware `CFG_AUTOSEED (0x50)`

Because `rv_core.h` initializes all lane GPRs to `0` on reset, thread and parameter pointers are seeded into the CU register files before launch via two mechanisms (both strictly gated by `!any_busy`):

1. **Manual Single-Register Seeding (`0x40..0x4C`)**:
   - Write target CU (`0..3`) to `CFG_CU (0x40)`, target lane (`0..3`) to `CFG_LANE (0x44)`, and target GPR (`0..31`) to `CFG_REG (0x48)`.
   - Write the 32-bit value to `CFG_DATA (0x4C)` with `s_axi_wstrb == 4'hF` (returns `SLVERR` if `any_busy`, `strb != 4'hF`, or `cfg_lane >= 4`).
   - This sets `pending_cfg_valid[cfg_cu] <= 1'b1` and `csr_Wait_tick <= 1'b1`. The AXI4-Lite `BVALID` handshake waits for **1 HLS tick** (`IDLE -> START -> RUN -> COMMIT`) so the GPR write is physically committed inside `CoreState` before the host write returns `OKAY`.

2. **Hardware 16-Thread Autoseeder (`CFG_AUTOSEED 0x50`)**:
   - Writing a base thread ID `wdata` to `0x50` (with `!any_busy && csr_req_strb == 4'hF`) triggers an autonomous hardware FSM (`autoseed_active`, `autoseed_lane[1:0]`, `autoseed_base = {wdata[31:4], 4'd0}`) that seeds `x3` (`gp`, register `5'd3`) across all **4 CUs $\times$ 4 SIMD lanes = 16 threads**:
     $$x3[\text{cu}][\text{lane}] = \text{autoseed\_base} + 4 \cdot \text{cu} + \text{lane}, \quad \text{cu} \in \{0..3\},\; \text{lane} \in \{0..3\}$$
   - Because `modular_multi_core_tick` has 4 parallel per-CU config ports (`t_config_valid[3:0]`), the adapter seeds **all 4 CUs in parallel on each HLS tick**, completing all 16 threads in **4 HLS ticks** (`autoseed_lane = 0, 1, 2, 3`, corresponding to 16 register writes across the 4-tick sequence):

```
 Host Write CFG_AUTOSEED (0x50) = base
         |
         v
 +-------------------------------------------------------------------------+
 | Tick 0 (autoseed_lane = 0): pending_cfg_valid = 4'hF, reg = x3          |
 |   CU0.L0.x3 = base+0 | CU1.L0.x3 = base+4 | CU2.L0.x3 = base+8 | CU3.L0.x3 = base+12
 +-------------------------------------------------------------------------+
         | (COMMIT: autoseed_lane <= 1)
         v
 +-------------------------------------------------------------------------+
 | Tick 1 (autoseed_lane = 1): pending_cfg_valid = 4'hF, reg = x3          |
 |   CU0.L1.x3 = base+1 | CU1.L1.x3 = base+5 | CU2.L1.x3 = base+9 | CU3.L1.x3 = base+13
 +-------------------------------------------------------------------------+
         | (COMMIT: autoseed_lane <= 2)
         v
 +-------------------------------------------------------------------------+
 | Tick 2 (autoseed_lane = 2): pending_cfg_valid = 4'hF, reg = x3          |
 |   CU0.L2.x3 = base+2 | CU1.L2.x3 = base+6 | CU2.L2.x3 = base+10| CU3.L2.x3 = base+14
 +-------------------------------------------------------------------------+
         | (COMMIT: autoseed_lane <= 3)
         v
 +-------------------------------------------------------------------------+
 | Tick 3 (autoseed_lane = 3): pending_cfg_valid = 4'hF, reg = x3          |
 |   CU0.L3.x3 = base+3 | CU1.L3.x3 = base+7 | CU2.L3.x3 = base+11| CU3.L3.x3 = base+15
 +-------------------------------------------------------------------------+
         | (COMMIT: autoseed_active <= 0, csr_rsp_valid <= 1 [AXI OKAY])
         v
 Host Write Handshake Completes (All 16 Threads Seeded)
```

   - While `autoseed_active == 1`, `csr_req_ready` is held low (`0`) and the originating AXI4-Lite write remains stalled until Tick 3 finishes its `COMMIT` phase, making the 16-thread seed atomic to software.

#### 7. Per-CU Diagnostics (`CU_STATUS0..3 0x60..0x6C`, `CU_RETIRED0..3 0x70..0x7C`)

Each `CU_STATUS{i}` (`0x60 + 4*i`) exposes the lower 32 bits of `coreStatus(state.core[i])` ([hls/src/modular/rv_core.h](../../hls/src/modular/rv_core.h#L62)):

| Bits | Field Name | Description |
| --- | --- | --- |
| `[0]` | `running` | `1` while `CU[i]` is actively executing instructions. |
| `[1]` | `halted` | `1` when `CU[i]` retired a `RET` (`0x0000302B`) instruction. |
| `[5:2]` | `fault[3:0]` | `CoreFault` code (`0`=OK, `1`=ILLEGAL, `2`=ALIGNMENT, `3`=MEMORY, `4`=PROTOCOL, `5`=DIVERGENCE, `6`=FETCH). |
| `[6]` | `if_valid` | `IF` pipeline stage occupied. |
| `[7]` | `id_valid` | `ID` pipeline stage occupied. |
| `[8]` | `ex_valid` | `EX` pipeline stage occupied. |
| `[9]` | `mem_valid` | `MEM` pipeline stage occupied. |
| `[10]` | `wb_valid` | `WB` pipeline stage occupied. |
| `[11]` | `waiting_response` | `1` while `MEM` stage is waiting for a 128-bit `MemoryResponse`. |
| `[15:12]` | `reserved` | `4'd0`. |
| `[19:16]` | `memory_fault[3:0]` | `MemoryFault` code (`0..4`) latched from the last faulted memory response. |
| `[23:20]` | `reserved` | `4'd0`. |
| `[31:24]` | `lane[7:0]` | Currently active SIMD lane index (`0..3`) in the `MEM` stage (`4` when idle/done). |

Each `CU_RETIRED{i}` (`0x70 + 4*i`) exposes `s_status[i*128 + 64 +: 32]`, the 32-bit retired instruction count of `CU[i]`.

---

## 4.3 Sequenced Command Protocol (`COMMAND` / `ACK`)

Host commands are submitted by writing a 32-bit word to `COMMAND (0x14)` and verified by reading `ACK (0x18)` ([fpga/rtl/modular_multi_core_adapter.v](../../fpga/rtl/modular_multi_core_adapter.v#L384)):

```
 COMMAND (0x14) — Write-Only (Full Strobe 4'hF Required):
 31                               16 15                 8 7                 0
+-----------------------------------+--------------------+-------------------+
|             seq[15:0]             |   reserved (8'd0)  |    opcode[7:0]    |
+-----------------------------------+--------------------+-------------------+

 ACK (0x18) — Read-Only:
 31                               16 15                         2 1         0
+-----------------------------------+----------------------------+-----------+
|           ack_seq[15:0]           |       reserved (14'd0)     |ack_err[1:0|
+-----------------------------------+----------------------------+-----------+
```

### 4.3.1 Sequence Number Validation (`seq = COMMAND[31:16]`)

Every `COMMAND` write undergoes three front-end envelope checks before opcode decoding:

1. **Full-Word Strobe Check (`csr_req_strb != 4'hF`)**:
   - Returns `AXI_SLVERR (2'b10)` immediately. Does **not** modify `ack_seq`, `ack_err`, or `irq_pending`.
2. **Invalid or Duplicate Sequence Number (`seq == 16'd0 || seq == ack_seq`)**:
   - Why rejected: `seq == 0` is reserved as the post-reset unacknowledged baseline (`ack_seq` resets to `0` on `aresetn == 0`), and `seq == ack_seq` indicates a duplicate/replayed doorbell write (e.g., from an unguarded bus retry).
   - Hardware action: Rejects the write with `AXI_SLVERR (2'b10)` and sets `irq_pending[2] <= 1'b1` (`IRQ_REJECTED`). Crucially, `ack_seq` and `ack_err` are **preserved unchanged** so a duplicate write does not overwrite the prior command's completion status. (In the logical CSR bank model `csr_bank.h`, access errors use code `2` and command rejections use code `3`; in `modular_multi_core_adapter.v`, all rejected commands return `AXI_SLVERR = 2'b10` on the AXI bus and record `ack_err = 2'd3` (`MODULAR_CSR_ERR_REJECTED`) when `seq` is valid).
3. **Non-Zero Reserved Byte (`COMMAND[15:8] != 8'd0`)**:
   - Updates `ack_seq <= seq`, sets `ack_err <= 2'd3`, sets `irq_pending[2] <= 1'b1` (`IRQ_REJECTED`), and returns `AXI_SLVERR (2'b10)`.

### 4.3.2 Precondition & Side-Effect Table for Opcodes `1`, `5`, and `6`

When `csr_req_strb == 4'hF`, `seq != 0`, `seq != ack_seq`, and `COMMAND[15:8] == 0`, the adapter evaluates `opcode = COMMAND[7:0]`:

| Opcode | Name | Exact Hardware Preconditions | Actions on Acceptance (`AXI_OKAY = 2'b00`, `ack_err = 2'd0`) | Actions on Rejection (`AXI_SLVERR = 2'b10`, `ack_err = 2'd3`) |
| --- | --- | --- | --- | --- |
| `8'd1` | `START` | 1. `enabled == 1'b1`<br>2. `!any_busy`<br>3. `!all_halted`<br>4. `!needs_reset`<br>5. `pc_hi == 32'd0`<br>6. `pc_lo[1:0] == 2'b00`<br>7. `work != 32'd0`<br>8. `eff_cu_mask != 4'd0`<br>9. `lane_masks_ok == 1'b1` | - `ack_seq <= seq`, `ack_err <= 2'd0`<br>- `active_cu_mask <= eff_cu_mask`<br>- `pending_launch <= eff_cu_mask`<br>- `pending_launch_pcs <= {4{pc_lo}}`<br>- `pending_launch_masks <= eff_lane_masks`<br>- Sets `csr_Wait_tick <= 1'b1` (blocks `BVALID` until the launch tick commits). | - `ack_seq <= seq`<br>- `ack_err <= 2'd3`<br>- `irq_pending[2] <= 1'b1` (`IRQ_REJECTED`)<br>- Returns `AXI_SLVERR (2'b10)` immediately. |
| `8'd5` | `SOFTRESET` | 1. `!any_busy` (Accepted work in flight can never be cancelled by soft reset). | - Clears `enabled <= 0`, `pc_lo <= 0`, `pc_hi <= 0`, `work <= 0`, `irq_mask <= 0`, `irq_pending <= 0`, `snap_val <= 0`, `snap_seq <= 0`, `active_cu_mask <= 0`, `needs_reset <= 0`<br>- `ack_seq <= seq`, `ack_err <= 2'd0`<br>- Sets `pending_soft_reset <= 4'hF` and `csr_Wait_tick <= 1'b1` (resets all 4 CUs and flushes `ins_full`/`cu_fetch_owned` on next tick commit; preserves `modular_program_store` image). | - `ack_seq <= seq`<br>- `ack_err <= 2'd3`<br>- `irq_pending[2] <= 1'b1` (`IRQ_REJECTED`)<br>- Returns `AXI_SLVERR (2'b10)` immediately. |
| `8'd6` | `SNAPSHOT` | None (Always accepted regardless of `enabled`, `any_busy`, `all_halted`, or `needs_reset`). | - `ack_seq <= seq`, `ack_err <= 2'd0`<br>- `snap_val <= total_retired`<br>- `snap_seq <= seq`<br>- `irq_pending[3] <= 1'b1` (`IRQ_SNAPSHOT`)<br>- Completes immediately without waiting for an HLS tick (`csr_Wait_tick = 0`). | Never rejected once `seq` and `COMMAND[15:8] == 0` checks pass. |
| Other (`!= 1,5,6`) | Unsupported (`HALT=2`, `RESUME=3`, `STEP=4`, etc.) | Always false in `modular_multi_core_adapter.v`. | — | - `ack_seq <= seq`, `ack_err <= 2'd3`<br>- `irq_pending[2] <= 1'b1`<br>- Returns `AXI_SLVERR (2'b10)`. |

Note the role of `needs_reset`: whenever a launched kernel reaches completion (`IRQ_DONE`) or raises a fault (`IRQ_FAULT`), the adapter sets `needs_reset <= 1'b1` ([fpga/rtl/modular_multi_core_adapter.v](../../fpga/rtl/modular_multi_core_adapter.v#L529)). Any subsequent `START` command is rejected until software issues `SOFTRESET (5)` to acknowledge the prior run and clear `needs_reset`.

---

## 4.4 Staged Program Loader (`0x0100..0x011C`)

The instruction store loader is split across `modular_host_backend` (which hosts the staging registers at `0x0100 .. 0x011C`) and `modular_program_store` (which executes the `BEGIN`, `WRITE`, and `COMMIT` operations and owns the instruction RAM).

### 4.4.1 Program Loader Register Map (`0x0100 .. 0x011C`)

| Offset | Physical Addr | Register Name | Access | Reset Value | Bitfields & Hardware Semantics |
| --- | --- | --- | --- | --- | --- |
| `0x100` | `0xA000_0100` | `LOADER_ID` | RO | `0x4C445231` | ASCII magic `"LDR1"`. Writes return `AXI_SLVERR (2'b10)`. |
| `0x104` | `0xA000_0104` | `LOADER_STATUS` | RO | `0x00000000` | `[0] = image_valid` (`committed` flag from store), `[1] = engine_busy` (`\|cu_running`), `[31:2] = 30'd0`. Writes return `AXI_SLVERR`. |
| `0x108` | `0xA000_0108` | `LOADER_ENTRY` | RO | `0x00000000` | Committed `entry_pc[31:0]` latched by the last successful `COMMIT (2)` command. Writes return `AXI_SLVERR`. |
| `0x10C` | `0xA000_010C` | `LOADER_WORDS` | RO | `0x00000000` | Committed `image_words[31:0]` count latched by the last successful `COMMIT (2)` command. Writes return `AXI_SLVERR`. |
| `0x110` | `0xA000_0110` | `STAGE_ADDR` | RW | `0x00000000` | Staging byte address: target instruction byte offset (`index << 2`) for `WRITE (1)`, or `entry_pc` for `COMMIT (2)`. Non-zero-strobe writes while `engine_busy == 1` fail atomically with `AXI_SLVERR`. |
| `0x114` | `0xA000_0114` | `STAGE_DATA` | RW | `0x00000000` | Staging 32-bit `RV32I` instruction word written into `ram[(STAGE_ADDR - BASE_PC) >> 2]` on `WRITE (1)`. Non-zero-strobe writes while `engine_busy == 1` return `AXI_SLVERR`. |
| `0x118` | `0xA000_0118` | `STAGE_COUNT` | RW | `0x00000000` | Staging word count (`load_words`) specifying the contiguous prefix length `1 .. WORDS` to validate and seal on `COMMIT (2)`. Non-zero-strobe writes while `engine_busy == 1` return `AXI_SLVERR`. |
| `0x11C` | `0xA000_011C` | `LOADER_CMD` (`LOADER_DOORBELL`) | WO | — | Initiates a store operation using `{stage_address, stage_data, stage_count}`: `wdata = 0` (`BEGIN`), `1` (`WRITE`), or `2` (`COMMIT`). Requires `write_q == 1`, `strb_q == 4'hF`, and `wdata[31:2] == 0 && wdata[1:0] != 3` (otherwise returns `AXI_SLVERR` in `DECODE`). |

### 4.4.2 Loader State Machine (`BEGIN`, `WRITE`, `COMMIT`)

```
                       +---------------------------------------+
                       |             RESET / UNSEALED          |
                       |   image_open = 0, committed = 0       |
                       |   word_valid = 0, image_valid = 0     |
                       +-------------------+-------------------+
                                           |
                                           | LOADER_CMD = 0 (BEGIN)
                                           | [!engine_busy && !fetch_pending]
                                           v
              +--->    +---------------------------------------+
              |        |              IMAGE_OPEN               |
   LOADER_CMD = 1      |   image_open = 1, committed = 0       |
      (WRITE)          |   image_valid = 0 (Fetches Fault!)    |
  ram[idx] <= data     +-------------------+-------------------+
  word_valid[idx]<=1                       |
              |                            | LOADER_CMD = 2 (COMMIT)
              +----------------------------+ [0 < load_words <= WORDS &&
                                              entry_ok && prefix_valid]
                                           |
                                           v
                       +---------------------------------------+
                       |            SEALED (COMMITTED)         |
                       |   image_open = 0, committed = 1       |
                       |   entry_q = STAGE_ADDR                |
                       |   words_q = STAGE_COUNT               |
                       |   image_valid = 1 (Executable)        |
                       +-------------------+-------------------+
                                           |
                                           | LOADER_CMD = 0 (BEGIN)
                                           | (Re-opens store, clears word_valid)
                                           +---> Transitions to IMAGE_OPEN
```

When `LOADER_CMD (0x11C)` is written with a valid opcode (`0`, `1`, or `2`), `modular_host_backend` transitions `DECODE -> LOAD_SEND -> LOAD_WAIT -> RESPONSE` and forwards `load_opcode = wdata[1:0]`, `load_address = stage_address`, `load_data = stage_data`, and `load_words = stage_count` to `modular_program_store` ([fpga/rtl/modular_program_store.v](../../fpga/rtl/modular_program_store.v#L76)).

The store evaluates `command_error[1:0]` combinationally in the following strict priority order:

| Priority | Guard Condition in `modular_program_store.v` | Returned AXI Response | State Effect |
| --- | --- | --- | --- |
| `1` | `engine_busy \|\| fetch_pending` | `AXI_SLVERR (2'b10)` | Rejected; store state and RAM are untouched. |
| `2` | `load_opcode == 2'd3` | `AXI_SLVERR (2'b10)` | Rejected (defense-in-depth; also blocked by `modular_host_backend`). |
| `3` | `!CONFIG_OK` | `AXI_DECERR (2'b11)` | Rejected if static parameters are invalid. |
| `4` | `load_opcode != 2'd0 && !image_open` | `AXI_SLVERR (2'b10)` | Rejects any `WRITE (1)` or `COMMIT (2)` when no staging session is open (`BEGIN` was not issued or image was already committed). |
| `5` | `load_opcode == 2'd1 && !load_address_ok` | `AXI_DECERR (2'b11)` | Rejects `WRITE (1)` if `load_address[1:0] != 2'b00` or `load_address` is outside `[BASE_PC, BASE_PC + WORDS*4)`. |
| `6` | `load_opcode == 2'd2 && (load_words == 0 \|\| load_words > WORDS)` | `AXI_SLVERR (2'b10)` | Rejects `COMMIT (2)` if `STAGE_COUNT` is zero or exceeds physical store capacity (`WORDS`). |
| `7` | `load_opcode == 2'd2 && !entry_ok` | `AXI_DECERR (2'b11)` | Rejects `COMMIT (2)` if `STAGE_ADDR` (`entry_pc`) is unaligned (`[1:0] != 0`) or outside `[BASE_PC, BASE_PC + load_words*4)`. |
| `8` | `load_opcode == 2'd2 && !prefix_valid` | `AXI_SLVERR (2'b10)` | Rejects `COMMIT (2)` if any word slot `i` in `0 .. load_words - 1` has `word_valid[i] == 1'b0` (missing word in contiguous prefix). |
| `9` | All checks pass (`command_error == OKAY`) | `AXI_OKAY (2'b00)` | Executes `BEGIN (0)`, `WRITE (1)`, or `COMMIT (2)` transition on the rising `aclk` edge. |

### 4.4.3 Atomic Sealing Criteria (`COMMIT = 2`)

To transition `modular_program_store` from `image_open == 1` to the sealed executable state (`committed == 1`, `LOADER_STATUS[0] == 1`), `COMMIT (2)` enforces four atomic sealing criteria:

1. **Active Staging Session**: `image_open` must be `1` (preceded by `BEGIN = 0`, which unsealed any prior image and cleared `word_valid <= 0`).
2. **Valid Non-Empty Word Count**: `1 <= STAGE_COUNT <= WORDS`.
3. **In-Bounds Aligned Entry PC**: `STAGE_ADDR[1:0] == 2'b00` and `BASE_PC <= STAGE_ADDR < BASE_PC + 4 * STAGE_COUNT`.
4. **Complete Contiguous Prefix (`prefix_valid == 1'b1`)**: Every word index $i \in [0, \text{STAGE\_COUNT} - 1]$ must have been written at least once since `BEGIN`:
   $$\text{prefix\_valid} \iff \forall i \in \{0, \dots, \text{load\_words}-1\}:\; \text{word\_valid}[i] = 1$$
   When all four criteria hold, the store atomically sets `image_open <= 0`, `committed <= 1`, `entry_q <= STAGE_ADDR`, and `words_q <= STAGE_COUNT`, sealing the instruction RAM against further writes until a future `BEGIN (0)` command is issued while `!engine_busy`.


---


# Chapter 5: Host CUDA-to-RV32I/RV32IM Compiler, ABI & Runtime Software Stack

## 5.1 End-to-End Compilation Pipeline Architecture

The 4-Compute-Unit (16-thread) RISC-V GPGPU software stack provides a freestanding, deterministic host compilation pipeline (`scripts/compile_cuda_to_rv32.py`) that compiles standard CUDA C++17 device kernels (`.cu`) or 32-bit NVIDIA PTX modules (`.ptx`) directly into executable RV32I or RV32IM machine code images (`.elf`, `.hex`, and `.json` metadata manifests) without requiring the proprietary NVIDIA `nvcc` driver or runtime libraries.

```mermaid
flowchart LR
    CU["Freestanding CUDA C++17\n(.cu)"] -->|"Clang 21 CUDA Frontend\n--cuda-device-only -m32\n--cuda-gpu-arch=sm_70 -O2"| PTX["32-Bit PTX Module\n(.ptx, .address_size 32)"]
    PTX -->|"PTX Lexer & Parser\nextract_entries_from_ptx()\nparse_kernel_entry()"| IR["Structured PTX IR\n(ParsedKernel, KernelParam,\nPtxStmt Tuple)"]
    IR -->|"Liveness & Back-Edge Analysis\nallocate_registers()\nPool: x5..x30 (26 Regs)"| RA["Virtual-to-Physical\nRegister Map\n(%r*, %p* -> x5..x30)"]
    RA -->|"Target Code Generator\nlower_kernel_to_rv32_asm()\nRV32I / RV32IM Idioms"| ASM["RISC-V Assembly\n(.s, .option norvc/norelax)"]
    ASM -->|"Clang 21 RISC-V Assembler\n--target=riscv32-unknown-elf\n-march=rv32i|rv32im -mabi=ilp32"| OBJ["ELF32 Relocatable\nObject (kernel.o)"]
    OBJ -->|"LLD 21 Linker\nld.lld -m elf32lriscv\n-T kernel.ld (vaddr 0x0)"| ELF["Executable ELF32\n(.elf) + Word Hex (.hex)\n+ Manifest (.json)"]
```

### 5.1.1 Stage 1: Freestanding Clang 21 CUDA-to-PTX32 Frontend

When given a `.cu` translation unit, `compile_cuda_or_ptx_to_rv32()` resolves `clang-21` and invokes the native LLVM/Clang CUDA device frontend in freestanding 32-bit mode:

```bash
/usr/bin/clang-21 \
  --cuda-device-only \
  -x cuda \
  -nocudainc \
  -nocudalib \
  --cuda-gpu-arch=sm_70 \
  -m32 \
  -std=c++17 \
  -fdeclspec \
  -O2 \
  -Itests/compiler/modular_cuda \
  -S <input.cu> \
  -o <output_dir>/<stem>.ptx
```

| Compiler Flag | Architectural Purpose |
| :--- | :--- |
| `--cuda-device-only -x cuda` | Compiles only `__global__` and `__device__` functions, omitting host-side launch stubs. |
| `-nocudainc -nocudalib` | Eliminates dependencies on proprietary CUDA SDK headers and `libdevice` bitcode. |
| `--cuda-gpu-arch=sm_70` | Targets Volta PTX ISA semantics (`selp`, `mad.lo`, `setp`, uniform branches `bra.uni`). |
| `-m32` | Forces `.address_size 32` across all pointers, parameter descriptors, and global address calculations (`cvta.to.global.u32`), matching the 32-bit RV32 AXI4 memory bus (`0x6000_0000`). |
| `-O2` | Enables LLVM loop strength reduction, SSA promotion, common subexpression elimination, `#pragma unroll`, and ternary-to-`selp` if-conversion before PTX emission. |
| `-Itests/compiler/modular_cuda` | Provides `minimal_cuda.h` defining `__global__`, `__device__`, and inline PTX intrinsic readers (`threadIdx.x`, `blockIdx.x`, `blockDim.x`). |

### 5.1.2 Stage 2: PTX32 Lexing, Entry Extraction, and Structured AST/IR

The PTX parser enforces `.address_size 32` and decomposes multi-kernel `.ptx` files into strongly typed Python dataclasses:

1. **Comment Stripping & Entry Discovery (`extract_entries_from_ptx`)**: Strips nested/multi-line `/* ... */` block comments and `//` line comments while preserving 1-based source line numbers (`line_no`). Matches `(?:\.visible\s+)?\.entry\s+([A-Za-z_.$][\w.$]*)\s*\(` to isolate each kernel's parameter declaration block and brace-delimited `{ ... }` body.
2. **Parameter Table Construction (`KernelParam`)**: Each `.param .(u8|s8|b8|u16|s16|b16|u32|b32|s32) [.ptr] [.align N] <name>` declaration is assigned a sequential `index` ($k \in \{0, 1, \dots\}$) and a fixed 32-bit word slot offset `offset_bytes = 4 * k`.
3. **Statement IR (`ParsedKernel` & `PtxStmt`)**:
   - Virtual register bank declarations (`.reg .(pred|b8|u8|s8|b16|u16|s16|b32|u32|s32) %<prefix><count>;`) are recorded in `reg_decls`.
   - Labels (`$L__BB0_1:`) are emitted as standalone `PtxStmt(line_no, raw, label=...)` nodes, even when sharing a source line with an instruction.
   - Predicated guards (`@%p1` or `@!%p1`) are parsed into `pred: Optional[str]` and `pred_neg: bool`.
   - Directives `.loc` and `.pragma` are ignored; any malformed or unterminated statement raises a deterministic `LoweringError`.

```python
@dataclass(frozen=True)
class KernelParam:
    index: int          # 0-based parameter ordinal k
    name: str           # PTX symbol name (e.g., "vector_add_param_0")
    ptype: str          # PTX scalar/pointer base type ("u32", "s32", "b32", "u8", ...)
    is_ptr: bool        # True if declared with .ptr qualifier
    offset_bytes: int   # 4 * index relative to param_base (0x60000300)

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
```

### 5.1.3 Stage 3: RISC-V Assembly Generation, LLD Linking, and Image Extraction

The lowered assembly file (`.s`) explicitly disables compressed instructions (`.option norvc`) and linker relaxation (`.option norelax`) to guarantee that every emitted instruction is an exact 32-bit word aligned on a 4-byte boundary. `assemble_and_extract_words()` invokes `clang-21` as a cross-assembler and `ld.lld-21` with a custom freestanding linker script:

```bash
# 1. Assemble to ELF32 object
/usr/bin/clang-21 \
  --target=riscv32-unknown-elf \
  -march=rv32i \
  -mabi=ilp32 \
  -mno-relax \
  -x assembler \
  -c <kernel.s> \
  -o <kernel.o>

# 2. Link at virtual address 0x00000000 into a single PT_LOAD code segment
/usr/bin/ld.lld-21 \
  -m elf32lriscv \
  --no-relax \
  "--build-id=none" \
  -T <kernel.ld> \
  <kernel.o> \
  -o <kernel.elf>
```

Where `<kernel.ld>` is the deterministic freestanding linker script:

```ld
OUTPUT_ARCH(riscv)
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
```

After linking, `assemble_and_extract_words()` parses the ELF32 header (`e_phoff` at byte 28, `e_phnum` at byte 44), locates the executable `PT_LOAD` (`p_type == 1`) program header at `p_vaddr == 0`, unpacks the little-endian 32-bit instruction words (`<I`), and validates three hardware invariants before writing `<kernel>.hex` and `<kernel>.json`:
1. The image contains at least 1 word and `len(code_bytes) % 4 == 0`.
2. Total instruction count does not exceed `MAX_PROGRAM_WORDS = 1024` (the 4 KiB shared program store capacity).
3. The final instruction word is the architectural GPGPU `HALT` instruction (`0x0000302b`, custom-0 opcode `0x2b`, `funct3 = 0x3`).

---

## 5.2 Hardware ABI & Parameter Passing Convention

Because the 4-CU SIMT processor executes freestanding compute kernels without an operating system or stack frame, the compiler and hardware enforce a register-seeded, memory-mapped Application Binary Interface (ABI).

### 5.2.1 DDR4 Parameter Block Layout (`0x6000_0300`)

All kernel arguments—both 32-bit device pointers (`const int*`, `unsigned*`) and scalar values (`int`, `unsigned`, `uint16_t`, `uint8_t`)—are staged by the host runtime into a contiguous 32-bit word array in physical DDR4 starting at `DEFAULT_PARAM_BASE = 0x6000_0300`:

$$\text{Address}(\text{param}[k]) = \text{0x6000\_0300} + 4 \times k, \quad k \in \{0, 1, \dots, N_{\text{params}}-1\}$$

If a kernel contains at least one `ld.param.*` instruction (`uses_params == True`), the compiler emits a 2-instruction prologue at `_start:` to materialize `0x6000_0300` into `x4 (tp)`:

```riscv
_start:
<kernel_name>:
  lui  x4, 0x60000
  addi x4, x4, 768        # x4 = 0x60000300 (DEFAULT_PARAM_BASE)
```

Every subsequent `ld.param.<type> %dst, [param_k]` lowers to a single base+displacement load `lw <dst_rv>, <4*k>(x4)` (plus optional sub-word sign/zero extension).

### 5.2.2 Hardware Thread Identification (`x3` / `gp` and `CFG_AUTOSEED`)

Each of the 4 Compute Units (`cu` $\in \{0, 1, 2, 3\}$) contains 4 lockstep SIMD lanes (`lane` $\in \{0, 1, 2, 3\}$), yielding 16 concurrent hardware threads per block. Prior to asserting `CMD_START`, the host runtime writes the block's starting thread index (`base_tid`) to the hardware `CFG_AUTOSEED` register at MMIO offset `0x50` (`0xA000_0050`).

The RTL shell (`modular_multi_core_adapter`) executes a 16-cycle hardware seeding FSM that writes each lane's `x3 (gp)` register with its globally unique thread ID:

$$\text{x3}_{\text{cu}, \text{lane}} = \text{base\_tid} + 4 \times \text{cu} + \text{lane}$$

- **Single-Block Grid-Stride Launch (`THREAD_BASES = 0`)**: `base_tid = 0` seeds `x3` with `0..15` across the 16 hardware threads (`CU0: 0..3`, `CU1: 4..7`, `CU2: 8..11`, `CU3: 12..15`). Kernels iterate over arbitrary problem sizes $N$ using a `for (unsigned i = tid; i < n; i += 16)` grid-stride loop.
- **Multi-Block Grid Launch (`THREAD_BASES = 0, 16, 32, 48`)**: For kernels written in one-element-per-thread form (`unsigned i = blockIdx.x * blockDim.x + threadIdx.x;`), the host runtime dispatches multiple 16-thread blocks sequentially, seeding `CFG_AUTOSEED` with `0`, `16`, `32`, `48`, etc., so `x3` directly supplies the global thread index across the entire grid.

### 5.2.3 Complete RV32I/RV32IM Register Convention Table

Each SIMD lane in each Compute Unit maintains an independent 32-entry $\times$ 32-bit register file (`x0..x31`). The compiler partitions the 32 architectural registers as follows:

| RV32 Register | ABI Alias | Compiler Role | Mutability | Lifecycle & Hardware / Software Contract |
| :--- | :--- | :--- | :--- | :--- |
| `x0` | `zero` | Hardwired Zero Constant | Read-Only (`0`) | Hardware-enforced `0x0000_0000`; used as zero source for moves, negations, comparisons, and unconditional `jal x0, label`. |
| `x1` | `ra` | Reserved (Unused by PTX) | Reserved | Available for manual assembly tests (`JAL`/`JALR` link verification); excluded from PTX allocator pool. |
| `x2` | `sp` | Reserved (Unused by PTX) | Reserved | Freestanding SIMT kernels are stackless; excluded from PTX allocator pool. |
| `x3` | `gp` | Hardware Thread ID (`%tid.x`) | Read-Only by convention | Pre-seeded by hardware `CFG_AUTOSEED (0x50)` to `base_tid + cu*4 + lane` before kernel launch. Read by `mov.u32 %r, %tid.x`. |
| `x4` | `tp` | Parameter Block Base Pointer | Prologue-Initialized | Initialized to `0x6000_0300` at kernel entry if `uses_params` is true; base register for all `lw %dst, 4*k(x4)` parameter loads. |
| `x5` .. `x30` | `t0..t5`, `s0..s11`, `a0..a7` | General Allocatable Pool (26 Registers) | Read / Write | Unified linear-scan allocation pool for both 32-bit PTX virtual registers (`%r*`, `%rd*`, `%rs*`) and 1-bit PTX predicate registers (`%p*` stored as `0` or `1`). |
| `x31` | `t6` | Compiler Scratch Register | Ephemeral (Per-Stmt) | Reserved exclusively by the code generator to materialize 32-bit constants (`emit_li`), shift-add intermediate products (`emit_const_mul`), branchless `selp`/`min`/`max`/`abs` masks (`0xFFFF_FFFF` / `0x0000_0000`), and large memory offsets. Never live across PTX statement boundaries. |

---

## 5.3 Liveness Analysis & Loop-Aware Linear-Scan Register Allocator

LLVM's PTX backend emits Static Single Assignment (SSA)-like virtual registers where loop unrolling (such as the 4-round unrolled `xorshift32_grid_stride` kernel or the 2-parent bottom-up BFS kernel `rodinia_bfs_pull_2parent`) declares 49 or more virtual registers (`.reg .b32 %r<50>; .reg .pred %p<8>;`). Because each hardware lane has 26 allocatable registers (`x5..x30`) and no stack spilling is permitted, `allocate_registers()` implements a loop-aware linear-scan register allocator that reclaims dead virtual registers immediately after their last use.

### 5.3.1 Statement Def/Use Extraction (`stmt_defs_uses`)

For each statement $S_i$ at index $i \in \{0, \dots, N_{\text{stmts}}-1\}$:
- **Labels and `ret`**: Define $\emptyset$, use $\emptyset$.
- **Branches (`bra`, `bra.uni`)**: Define $\emptyset$; if predicated (`@%p` or `@!%p`), `uses = {stmt.pred}`.
- **Global Stores (`st.global.*`)**: Define $\emptyset$; all `%`-prefixed tokens extracted via regex `VREG_TOKEN_RE = r"%[A-Za-z_]\w*"` from both the `[%base+offset]` address operand and the value operand are added to `uses`.
- **All Other Instructions**: If `operands[0]` starts with `%`, `defs = {operands[0]}`. All `%`-prefixed tokens in `operands[1:]` (excluding special registers `%tid`, `%ctaid`, `%ntid`) plus `stmt.pred` (if any) are added to `uses`.

From these sets, an initial forward pass computes the raw definition and use bounds for every virtual register $v$:

$$\text{first\_def}[v] = \min \{ i \mid v \in \text{defs}(S_i) \cup \text{uses}(S_i) \}$$

$$\text{last\_use}[v] = \max \{ i \mid v \in \text{defs}(S_i) \cup \text{uses}(S_i) \}$$

### 5.3.2 Backward-Branch Live-Range Extension Across Loop Back-Edges

In a straight-line basic block, a virtual register $v$ is live over the closed interval $[\text{first\_def}[v], \text{last\_use}[v]]$. However, in a loop formed by a backward branch at statement index $\text{idx}$ targeting a label at index $t_{\text{idx}} \le \text{idx}$, a naïve interval would prematurely expire loop-invariant pointers, stride constants, or loop-carried induction variables after their last lexical appearance inside the loop body, allowing a subsequent instruction in the loop body to overwrite their physical register before the next iteration!

Crucially, registers defined *inside* the loop body ($\text{first\_def}[v] \ge t_{\text{idx}}$) are freshly recomputed on every iteration and do **not** carry state across the back-edge unless used after the branch. Only virtual registers defined **strictly before** the loop header ($\text{first\_def}[v] < t_{\text{idx}}$) and referenced inside the loop ($\text{last\_use}[v] \ge t_{\text{idx}}$) are live across the backward branch at $\text{idx}$.

`allocate_registers()` runs a fixed-point propagation loop until convergence:

```python
changed = True
while changed:
    changed = False
    for idx, st in enumerate(kernel.stmts):
        if st.op in ("bra", "bra.uni") and st.operands:
            target_lbl = st.operands[0]
            t_idx = label_idx[target_lbl]
            if t_idx <= idx:
                for v in list(first_def.keys()):
                    if first_def[v] < t_idx and last_use[v] >= t_idx and last_use[v] < idx:
                        last_use[v] = idx
                        changed = True
```

### 5.3.3 Linear-Scan Interval Expiration Algorithm

Once fixed-point live intervals $[\text{first\_def}[v], \text{last\_use}[v]]$ are finalized:

1. **Interval Sorting**: All virtual registers $v$ are sorted in ascending lexicographical order of $(\text{first\_def}[v], \text{last\_use}[v], v)$.
2. **Free Pool Initialization**: `free_regs` is initialized as a LIFO stack containing `reversed(ALLOCATABLE_RV_REGS)` so `free_regs.pop()` allocates `x5`, `x6`, `x7`, $\dots$ in ascending architectural order.
3. **Active Set Expiration & Assignment**: For each virtual register $v$ with interval $[\text{start}, \text{end}]$:
   - Every active tuple `(a_end, a_v, a_rv)` in `active` with `a_end < start` is expired, returning `a_rv` to `free_regs`.
   - Note the strict inequality `a_end < start`: if a statement at index `start` uses `a_v` for the last time (`a_end == start`) and defines `v`, `a_rv` remains in `active` during step `start` so `v` receives a distinct register (preventing read-after-write hazards within multi-instruction macro expansions), and `a_rv` is freed at `start + 1`.
   - If `free_regs` is empty, a `LoweringError` reports that register pressure exceeded 26 registers.

**Case Study — Unrolled 4-Round `xorshift32_grid_stride`**:
When Clang 21 compiles `xorshift32_grid_stride` with `#pragma unroll`, the PTX body declares **49 virtual registers** (`%r<45>` and `%p<4>`). Only 6 registers (the base pointers `In`, `Out`, scalar `key`, bound `n`, loop counter `i`, and stride constant) have $\text{first\_def}[v] < t_{\text{idx}}$ and are extended across the backward loop branch `bra.uni $L__BB0_2`. The remaining 43 SSA temporaries representing intermediate shifts (`x << 13`, `x >> 17`, `x << 5`) and XORs within the loop body have short non-overlapping lifetimes of 1–2 PTX statements. The linear-scan allocator recycles `x11..x14` across all 4 unrolled rounds, fitting all 49 virtual registers into **10 physical RV32I registers (`x5..x14`)** with zero register spills.

---

## 5.4 Complete PTX32-to-RV32I/RV32IM Instruction Lowering Rules

### 5.4.1 Constant Materialization Helper (`emit_li`)

Any 32-bit integer literal `val` is normalized to unsigned 32-bit `val32 = val & 0xFFFFFFFF` and signed 32-bit `sval32`:
- **Small Immediate ($-2048 \le \text{sval32} \le 2047$)**: Emits a single instruction:
  ```riscv
  addi <reg>, x0, <sval32>
  ```
- **Large Immediate ($|\text{sval32}| > 2047$)**: Computes sign-compensated upper 20 bits `upper = ((val32 + 0x800) >> 12) & 0xFFFFF` and signed 12-bit remainder `lower = val32 - (upper << 12)`:
  ```riscv
  lui  <reg>, 0x<upper:x>
  addi <reg>, <reg>, <lower>   # Omitted if lower == 0
  ```

### 5.4.2 Parameter Loads, Special Registers & Type Conversions (`cvt.*`, `mov.*`, `cvta.*`)

| PTX32 Instruction Pattern | Emitted RV32I Instruction Sequence | Notes & Origin Tracking |
| :--- | :--- | :--- |
| `ld.param.{b32,u32,s32} %d, [param_k]` | `lw rd, (4*k)(x4)` | Loads 32-bit parameter $k$ from `0x60000300 + 4*k`. |
| `ld.param.{u8,b8} %d, [param_k]` | `lw rd, (4*k)(x4)`<br>`andi rd, rd, 255` | Zero-extends 8-bit parameter to 32 bits. |
| `ld.param.s8 %d, [param_k]` | `lw rd, (4*k)(x4)`<br>`slli rd, rd, 24`<br>`srai rd, rd, 24` | Sign-extends 8-bit parameter to 32 bits. |
| `ld.param.{u16,b16} %d, [param_k]` | `lw rd, (4*k)(x4)`<br>`slli rd, rd, 16`<br>`srli rd, rd, 16` | Zero-extends 16-bit parameter to 32 bits. |
| `ld.param.s16 %d, [param_k]` | `lw rd, (4*k)(x4)`<br>`slli rd, rd, 16`<br>`srai rd, rd, 16` | Sign-extends 16-bit parameter to 32 bits. |
| `cvta.to.global.u32 %d, %s`<br>`mov.{u32,b32,s32,u16,b16,s16} %d, %s` | `addi rd, rs, 0` *(elided if `rd == rs`)* | Flat 32-bit global address space requires no segment translation. |
| `mov.u32 %d, %tid.x` | `addi rd, x3, 0` | Records `special_const_origin[%d] = "tid.x"`. |
| `mov.u32 %d, %ctaid.x` | `emit_li(rd, grid_block_id)` | Records `special_const_origin[%d] = "ctaid.x"` (default `0`). |
| `mov.u32 %d, %ntid.x` | `emit_li(rd, block_dim_x)` | Records `special_const_origin[%d] = "ntid.x"` (default `16`). |
| `mov.u32 %d, {%tid.y, %tid.z, %ctaid.y, %ctaid.z}` | `addi rd, x0, 0` | 2D/3D thread/block offsets default to `0` in 1D grid mode. |
| `mov.u32 %d, {%ntid.y, %ntid.z, %nctaid.*}` | `addi rd, x0, 1` | 2D/3D dimensions default to `1`. |
| `cvt.{u32,s32}.{u8,b8} %d, %s` | `andi rd, rs, 255` | 8-bit unsigned truncation/zero-extension. |
| `cvt.{u32,s32}.s8 %d, %s` | `slli rd, rs, 24`<br>`srai rd, rd, 24` | 8-bit signed truncation/sign-extension. |
| `cvt.{u32,s32}.{u16,b16} %d, %s` | `slli rd, rs, 16`<br>`srli rd, rd, 16` | 16-bit unsigned truncation/zero-extension. |
| `cvt.{u32,s32}.s16 %d, %s` | `slli rd, rs, 16`<br>`srai rd, rd, 16` | 16-bit signed truncation/sign-extension. |

### 5.4.3 Constant Shift-Add Synthesis (`emit_const_mul`) & `mad.lo` Idioms

To execute integer scaling and address calculations on pure `RV32I` hardware (`0` DSP slices) as well as `RV32IM`, `emit_const_mul(dst_rv, src_rv, imm)` synthesizes multiplication by any constant $C = \pm 2^k$ or $C = \pm (2^a \pm 2^b)$ in at most 4 instructions:

| Multiplier Constant $C$ (`s_imm`) | Synthesized RV32I Sequence (`emit_const_mul`) | Example Constants |
| :--- | :--- | :--- |
| $C = 0$ | `addi rd, x0, 0` | `0` |
| $C = +1$ | `addi rd, rs, 0` *(elided if `rd == rs`)* | `1` |
| $C = -1$ | `sub rd, x0, rs` | `-1` |
| $C = \pm 2^k$ | `slli rd, rs, k`<br>`[sub rd, x0, rd]` *(if $C < 0$)* | `2, 4, 8, 16, -4, -16, ...` |
| $C = \pm(2^a + 1)$ | `slli x31, rs, a`<br>`add rd, x31, rs`<br>`[sub rd, x0, rd]` *(if $C < 0$)* | `3, 5, 9, 17, 33, -3, -5, ...` |
| $C = \pm(2^a + 2^b),\; b > 0$ | `slli x31, rs, a`<br>`slli rd, rs, b`<br>`add rd, x31, rd`<br>`[sub rd, x0, rd]` *(if $C < 0$)* | `6, 10, 12, 18, 20, 24, ...` |
| $C = \pm(2^{a+1} - 1)$ | `slli x31, rs, a+1`<br>`sub rd, x31, rs`<br>`[sub rd, x0, rd]` *(if $C < 0$)* | `7, 15, 31, 63, -7, -15, ...` |
| $C = \pm(2^{a+1} - 2^b),\; b > 0$ | `slli x31, rs, a+1`<br>`slli rd, rs, b`<br>`sub rd, x31, rd`<br>`[sub rd, x0, rd]` *(if $C < 0$)* | `14, 28, 30, 56, 60, 62, ...` |

For `mad.lo.{s32,u32} %d, %a, %b, %c`, the compiler matches three ordered idioms:
1. **Idiom A — CUDA Global Thread ID (`{%a, %b}` originated from `{"ctaid.x", "ntid.x"}`)**: Since `CFG_AUTOSEED` already seeds `x3` (`%c`) with `block_base + tid` when `grid_block_id == 0`, this folds to `addi rd, rc, 0` (or adds `grid_block_id * block_dim_x` if statically non-zero).
2. **Idiom B — Constant Scale Multiply-Accumulate (`%a * imm + %c`)**: Calls `emit_const_mul("x31", ra, imm)` followed by `add rd, rc, x31` (used heavily by pointer indexing `&arr[i]` where `imm = 4`, and by Gaussian/LUD/LavaMD kernels where `imm = 3` or `5`). If `emit_const_mul` returns `None` and `--march rv32im` is active, emits `emit_li("x31", imm); mul x31, ra, x31; add rd, rc, x31`.
3. **Idiom C — General Register Multiply-Accumulate (`%a * %b + %c` on `RV32IM`)**: Emits `mul x31, ra, rb; add rd, x31, rc`.

### 5.4.4 Native `RV32M` Multiply, Divide, and Remainder Lowering (`--march rv32im`)

When `--march rv32im` is enabled, arbitrary non-power-of-two multiplies, high-half 64-bit products, divisions, and remainders lower directly to hardware `RV32M` instructions (`opcode = 0x33, funct7 = 0x01`):

| PTX32 Instruction | RV32M Lowering (`%b` is register `rb`) | RV32M Lowering (`b` is immediate `imm`) |
| :--- | :--- | :--- |
| `mul.lo.{s32,u32} %d, %a, %b`<br>`mul.wide.{s32,u32} %d, %a, %b` | `mul rd, ra, rb` | `emit_const_mul` if matches; else `emit_li("x31", imm); mul rd, ra, x31` |
| `mul.hi.s32 %d, %a, %b` | `mulh rd, ra, rb` | `emit_li("x31", imm); mulh rd, ra, x31` |
| `mul.hi.u32 %d, %a, %b` | `mulhu rd, ra, rb` | `emit_li("x31", imm); mulhu rd, ra, x31` |
| `div.s32 %d, %a, %b` | `div rd, ra, rb` | `emit_li("x31", imm); div rd, ra, x31` |
| `div.u32 %d, %a, %b` | `divu rd, ra, rb` | `emit_li("x31", imm); divu rd, ra, x31` |
| `rem.s32 %d, %a, %b` | `rem rd, ra, rb` | `emit_li("x31", imm); rem rd, ra, x31` |
| `rem.u32 %d, %a, %b` | `remu rd, ra, rb` | `emit_li("x31", imm); remu rd, ra, x31` |

### 5.4.5 ALU, Bitwise, Shifts, Unary Ops, Branchless `abs`/`min`/`max`, and `selp`

Because the 4-lane SIMD pipeline faults on intra-warp branch divergence (`CORE_DIVERGENCE`), all per-thread conditional assignments in CUDA kernels are lowered to branchless dataflow instructions using full-word bitmasks (`0xFFFF_FFFF` or `0x0000_0000`) synthesized in `x31`:

| PTX32 Instruction | Emitted RV32I Instruction Sequence | Mathematical Identity |
| :--- | :--- | :--- |
| `add.{s32,u32,b32} %d, %a, %b` | `add rd, ra, rb` (or `addi rd, ra, imm` if $\text{imm} \in [-2048, 2047]$) | $\text{rd} = (\text{ra} + \text{rb}) \bmod 2^{32}$ |
| `sub.{s32,u32,b32} %d, %a, %b` | `sub rd, ra, rb` (or `addi rd, ra, -imm` if $-\text{imm} \in [-2048, 2047]$) | $\text{rd} = (\text{ra} - \text{rb}) \bmod 2^{32}$ |
| `shl.b32 %d, %a, %b` | `sll rd, ra, rb` (or `slli rd, ra, imm` for $\text{imm} \in [0, 31]$) | Logical left shift |
| `shr.{u32,b32} %d, %a, %b` | `srl rd, ra, rb` (or `srli rd, ra, imm` for $\text{imm} \in [0, 31]$) | Logical right shift |
| `shr.s32 %d, %a, %b` | `sra rd, ra, rb` (or `srai rd, ra, imm` for $\text{imm} \in [0, 31]$) | Arithmetic right shift |
| `and.{b32,pred} %d, %a, %b`<br>`or.{b32,pred} %d, %a, %b`<br>`xor.{b32,pred} %d, %a, %b` | `and` / `or` / `xor rd, ra, rb`<br>(or `andi` / `ori` / `xori` if signed 32-bit $\text{imm} \in [-2048, 2047]$) | Predicate registers `%p*` are stored as `0` or `1` in standard GPRs. |
| `not.b32 %d, %s` | `xori rd, rs, -1` | Bitwise one's complement `~rs` |
| `not.pred %d, %p` | `xori rd, rp, 1` | Boolean negation `!rp` (`0 <-> 1`) |
| `neg.s32 %d, %s` | `sub rd, x0, rs` | Two's complement negation `-rs` |
| `abs.s32 %d, %s` | `srai x31, rs, 31`<br>`xor rd, rs, x31`<br>`sub rd, rd, x31` | Branchless absolute value: $\text{mask} = \text{rs} \gg_s 31 \in \{0, -1\}$; $(\text{rs} \oplus \text{mask}) - \text{mask}$ |
| `min.{s32,u32} %d, %a, %b` | `slt[u] x31, ra, rb`<br>`sub x31, x0, x31`<br>`xor rd, ra, rb`<br>`and rd, rd, x31`<br>`xor rd, rd, rb` | $\text{x31} = (\text{ra} < \text{rb}) \text{ ? } \text{-1} : 0$;<br>$\text{rd} = \text{rb} \oplus ((\text{ra} \oplus \text{rb}) \ \& \ \text{x31})$ |
| `max.{s32,u32} %d, %a, %b` | `slt[u] x31, rb, ra`<br>`sub x31, x0, x31`<br>`xor rd, ra, rb`<br>`and rd, rd, x31`<br>`xor rd, rd, rb` | $\text{x31} = (\text{rb} < \text{ra}) \text{ ? } \text{-1} : 0$;<br>$\text{rd} = \text{rb} \oplus ((\text{ra} \oplus \text{rb}) \ \& \ \text{x31})$ |
| `selp.{b32,u32,s32} %d, 1, 0, %p` | `addi rd, rp, 0` *(elided if `rd == rp`)* | Boolean-to-integer promotion |
| `selp.{b32,u32,s32} %d, 0, 1, %p` | `xori rd, rp, 1` | Inverted boolean-to-integer promotion |
| `selp.{b32,u32,s32} %d, %a, %b, %p` | `sub x31, x0, rp`<br>`xor rd, ra, rb`<br>`and rd, rd, x31`<br>`xor rd, rd, rb` | $\text{x31} = -\text{rp} \in \{\text{0xFFFFFFFF}, 0\}$;<br>$\text{rd} = \text{rb} \oplus ((\text{ra} \oplus \text{rb}) \ \& \ \text{x31})$ |
| `selp.{b32,u32,s32} %d, %a, 0, %p` | `sub x31, x0, rp`<br>`and rd, ra, x31` | 2-instruction fast path when false operand is `0` |
| `selp.{b32,u32,s32} %d, 0, %b, %p` | `sub x31, x0, rp`<br>`xori x31, x31, -1`<br>`and rd, rb, x31` | 3-instruction fast path when true operand is `0` |

### 5.4.6 All 6 `setp` Predicate Comparisons (`setp.{lt,ge,gt,le,eq,ne}.{s32,u32,b32}`)

Every `setp.<cmp>.<type> %p, %a, %b` instruction produces an exact `0` or `1` integer value in the physical register `rp` mapped to `%p`. For `s32`, `slt`/`slti` are used; for `u32` and `b32`, `sltu`/`sltiu` are used:

| PTX32 Comparison | Register Operand `%b` (`rb`) | Immediate Operand `imm` ($\in [-2048, 2047]$ Fast Path) |
| :--- | :--- | :--- |
| `setp.lt.{s32,u32,b32}` | `slt[u] rp, ra, rb` | `slti[u] rp, ra, imm` |
| `setp.ge.{s32,u32,b32}` | `slt[u] rp, ra, rb`<br>`xori rp, rp, 1` | `slti[u] rp, ra, imm`<br>`xori rp, rp, 1` |
| `setp.gt.{s32,u32,b32}` | `slt[u] rp, rb, ra` | `emit_li("x31", imm)`<br>`slt[u] rp, x31, ra` |
| `setp.le.{s32,u32,b32}` | `slt[u] rp, rb, ra`<br>`xori rp, rp, 1` | `emit_li("x31", imm)`<br>`slt[u] rp, x31, ra`<br>`xori rp, rp, 1` |
| `setp.eq.{s32,u32,b32}` | `xor rp, ra, rb`<br>`sltiu rp, rp, 1` | `emit_li("x31", imm)`<br>`xor rp, ra, x31`<br>`sltiu rp, rp, 1` |
| `setp.ne.{s32,u32,b32}` | `xor rp, ra, rb`<br>`sltu rp, x0, rp` | `emit_li("x31", imm)`<br>`xor rp, ra, x31`<br>`sltu rp, x0, rp` |

### 5.4.7 Global Memory Addressing (`ld.global` / `st.global`) & Control Flow

`parse_mem_operand()` parses PTX address expressions of the form `[%base]`, `[%base+offset]`, and Clang's negative displacement syntax `[%base+-offset]` (such as `[%r24+-8]` in `stencil_3tap_grid_stride`):

| PTX32 Memory / Branch Instruction | Condition / Offset Range | Emitted RV32I Instruction Sequence |
| :--- | :--- | :--- |
| `ld.global[.nc].{b32,u32,s32} %d, [%b+off]` | $-2048 \le \text{off} \le 2047$ | `lw rd, off(rb)` |
| `ld.global[.nc].{b32,u32,s32} %d, [%b+off]` | $|\text{off}| > 2047$ | `emit_li("x31", off)`<br>`add x31, rb, x31`<br>`lw rd, 0(x31)` |
| `st.global.{b32,u32,s32} [%b+off], %v` | $-2048 \le \text{off} \le 2047$ | `sw rv, off(rb)` *(if operand is `0`, `rv = x0`)* |
| `st.global.{b32,u32,s32} [%b+off], %v` | $|\text{off}| > 2047$ | `emit_li("x31", off)`<br>`add x31, rb, x31`<br>`sw rv, 0(x31)` |
| `@%p bra[.uni] $L_target` | Predicate true (`rp != 0`) | `bne rp, x0, .L_<kernel>_<target>` |
| `@!%p bra[.uni] $L_target` | Predicate negated (`rp == 0`) | `beq rp, x0, .L_<kernel>_<target>` |
| `bra[.uni] $L_target` | Unconditional branch | `jal x0, .L_<kernel>_<target>` |
| `ret` | Kernel termination | `.word 0x0000302b` (GPGPU `HALT`) |

---

## 5.5 Host Runtime Driver & Fail-Closed MMIO Sandbox (`modular_cuda_launch`)

On the physical Kria KV260 (`aarch64-linux-gnu`), direct user-space MMIO over `/dev/uio4` (`0xA000_0000`) or `/dev/mem` (`0x6000_0000`) carries a critical system-level risk: an unclocked PL domain, a width-mismatched AXI bridge, or an unclaimed AXI transaction can stall the Cortex-A53 CPU core indefinitely in an uninterruptible kernel state (`D` state). To prevent board lockups, the host runtime (`driver/src/modular_cuda_launch.h`, `driver/src/modular_cuda_launch_flow.cpp`, and `driver/src/modular_linux_transport.h`) implements a **fail-closed, process-isolated MMIO sandbox**.

### 5.5.1 Declarative Launch Specification Format (`.spec`)

`parseSpecFile()` parses a line-oriented, `#`-commented declarative launch specification file before touching any device file descriptors:

| Directive | Syntax | Validation Contract in `parseSpecFile()` |
| :--- | :--- | :--- |
| `KERNEL` | `KERNEL <name>` | Non-empty string identifying the compiled kernel in telemetry output. |
| `ACTIVE_MASK` | `ACTIVE_MASK <1..15>` | 4-bit per-CU lane mask (`15` = all 4 lanes active across all 4 CUs = 16 threads). |
| `PARAM_BASE` | `PARAM_BASE <addr>` | 32-bit aligned DDR address $\ge \text{0x6000\_0000}$ (default `0x6000_0300`). |
| `PARAMS` | `PARAMS <w0> <w1> ...` | 32-bit parameter words staged starting at `PARAM_BASE`. |
| `THREAD_BASES` | `THREAD_BASES <b0> <b1> ...` | One or more block thread-base offsets written to `CFG_AUTOSEED (0x50)` (default `0`). |
| `PROGRAM` | `PROGRAM <w0> ... <wN>` | 1 to 256 32-bit instruction words; **must** terminate with `0x0000302b` (`HALT`). |
| `WRITE` | `WRITE <addr> <w0> <w1> ...` | Input array words staged to DDR; range validated within `[0x6000_0000, 0x6010_0000)`. |
| `READ` | `READ <label> <addr> <count>` | Output region (`1..16384` words) zero-initialized before launch and read back after completion. |
| `EXPECT` | `EXPECT <label> <w0> ...` | Optional golden reference words matched 1-for-1 against `<label>` during `ddr_readback`. |

### 5.5.2 Forked Worker Process MMIO Isolation (`SupervisedTransport`)

The launcher binary (`modular_cuda_launch`) never calls `open()` on `/dev/uio*` or `/dev/mem`. Instead, an external supervisor opens `/dev/uio4` (`control_fd`) and `/dev/mem` (`ddr_fd`, requiring `O_RDWR | O_SYNC` verified via `fcntl(fd, F_GETFL)` and `fstat()`) and passes the borrowed file descriptors via command-line arguments:

```bash
modular_cuda_launch_aarch64 \
  --control-fd 3 \
  --ddr-fd 4 \
  --timeout-ms 500 \
  --poll-budget 100000 \
  --spec <path.spec>
```

Each execution phase (`discovery`, `ddr_stage`, `load_and_launch`, `ddr_readback`) constructs a scoped `PhysicalSession` backed by `modular_linux::SupervisedTransport`:
1. `SupervisedTransport` creates a `socketpair()` and `fork()`s a dedicated child worker process (`worker_pid`) that `mmap()`s either the 64 KiB control aperture (`0xA000_0000`) or the 1 MiB DDR aperture (`0x6000_0000 .. 0x600F_FFFF`).
2. Every 32-bit `read32()` or `write32()` request is serialized over the socket with a monotonically increasing `sequence_` number, while the parent process waits with a strict `poll()` deadline of `timeout_ms` (`1..1000 ms`).
3. If the worker fails to respond within `timeout_ms`, the parent immediately calls `poison()`, marks `uncertain_ = true` and `outstanding_ = true`, kills/retires the worker session, and aborts the flow with `Stop{"transport_failure"}` without ever issuing an unsafe retry or soft reset on a potentially wedged bus.

### 5.5.3 Sequence-Checked 4-Phase Execution Protocol & Double-Read Polling

`modular_cuda_launch::run()` executes four strictly ordered MMIO sessions:

```mermaid
sequenceDiagram
    participant Host as Host Launcher (Guard)
    participant CSR as AXI-Lite Control (0xA000_0000)
    participant DDR as AXI4 DDR4 Window (0x6000_0000)

    Note over Host,CSR: Phase 1: discovery (Space::Control)
    Host->>CSR: Read ID(0x00), VERSION(0x04), CAPS(0x08), LOADER_ID(0x100)
    CSR-->>Host: Verify 0x4D435301, 0x00010004, 0x0004000F, 0x4C445231
    Host->>CSR: Read STATUS(0x0C), IRQ_PENDING(0x20), CMD_ACK(0x18)
    Host->>CSR: If dirty, write CMD_SOFTRESET (seq<<16 | 1) to 0x14 & verify ACK

    Note over Host,DDR: Phase 2: ddr_stage (Space::Ddr)
    Host->>DDR: Zero-fill all READ output regions (checkedWrite32)
    Host->>DDR: Stage all WRITE input blocks (checkedWrite32)
    Host->>DDR: Stage PARAMS array at PARAM_BASE 0x6000_0300 (checkedWrite32)

    Note over Host,CSR: Phase 3: load_and_launch (Space::Control)
    loop For each base_tid in THREAD_BASES
        Host->>CSR: Program Loader BEGIN(0x11C=0), WRITE words(0x110/0x114/0x11C=1), COMMIT(0x11C=2)
        Host->>CSR: Write base_tid to CFG_AUTOSEED(0x50), verify readback == 0
        Host->>CSR: Write PC=0(0x24/0x28), WORK_CFG(0x2C), IRQ_ENABLE=1(0x10)
        Host->>CSR: Issue CMD_START (seq<<16 | 2) to 0x14, verify CMD_ACK(0x18)
        Host->>CSR: waitCompletion() double-read STATUS(0x0C)==0xF06 & PENDING(0x20)&1
        Host->>CSR: Issue CMD_SNAPSHOT (seq<<16 | 4), read RETIRED(0x30/0x34) & CU_RETIRED(0x70..0x7C)
    end

    Note over Host,DDR: Phase 4: ddr_readback (Space::Ddr)
    Host->>DDR: Read all READ regions & compare against EXPECT golden vectors
```

Key hardware-software verification invariants enforced during Phase 3 (`load_and_launch`):
- **Checked Writes (`checkedWrite32`)**: Every configuration write to DDR or writable CSRs (`0x24`, `0x28`, `0x2c`, `0x10`, `0x110`, `0x114`, `0x118`) immediately reads back the target address and aborts with `Stop{"readback_mismatch"}` on any discrepancy.
- **Sequence-Checked Commands (`issueCommand`)**: Every command written to `0x14` packs a 16-bit sequence number `(seq << 16) | opcode` and verifies that `CMD_ACK (0x18)` echoes `(seq << 16)` with zero rejection bits.
- **Double-Read Status Stability Polling (`waitCompletion`)**: Within `poll_budget`, each poll iteration reads `s1 = read32(0x0c)`, `pending = read32(0x20)`, and `s2 = read32(0x0c)`. If `s1 != s2` (status was mid-transition), the sample is discarded. If `pending` asserts `MODULAR_CSR_IRQ_FAULT` or `MODULAR_CSR_IRQ_REJECTED`, or if any CU fault bit `(s2 & 0xF000u)` is non-zero, execution halts immediately with `Stop{"engine_fault_or_rejection"}`. Completion succeeds only when `(pending & MODULAR_CSR_IRQ_DONE) != 0` and `s2 == 0x00000f06u` (all 4 CUs halted cleanly).
- **Per-CU Retirement Cross-Check**: After issuing `CMD_SNAPSHOT`, the driver verifies that `SNAP_SEQ (0x38)` matches `snap_seq`, reads each Compute Unit's individual retirement counter `cu_retired[0..3]` at `0x70..0x7c`, verifies `cu_retired[cu] > 0`, and checks that $\sum_{c=0}^{3} \text{cu\_retired}[c] == \text{total\_retired}$.

### 5.5.4 Structured JSON Telemetry Output

Upon completion or preflight/runtime abort, `modular_cuda_launch::json()` serializes a complete diagnostic report to `stdout`:

```json
{
  "flow": "modular_cuda_launch_4cu",
  "kernel_name": "vector_add",
  "result": "PASS",
  "phase": "complete",
  "error": "none",
  "gpu_may_be_running": false,
  "program_word_count": 25,
  "total_retired_all_blocks": 400,
  "total_polls_all_blocks": 106,
  "observed_id": "0x4d435301",
  "observed_version": "0x10004",
  "observed_caps": "0x4000f",
  "observed_loader_id": "0x4c445231",
  "block_launches": [
    {
      "block_index": 0,
      "thread_base": 0,
      "status": "0xf06",
      "pending": "0x1",
      "polls": 27,
      "total_retired": 100,
      "cu_retired": [25, 25, 25, 25],
      "cu_status": ["0x2", "0x2", "0x2", "0x2"]
    }
  ],
  "readbacks": [
    {
      "label": "C",
      "address": "0x60000800",
      "word_count": 64,
      "verified": true,
      "match": true,
      "mismatch_count": 0,
      "actual_u32": [3000, 3010, 3020, 3030],
      "actual_hex": ["0x00000bb8", "0x00000bc2", "0x00000bcc", "0x00000bd6"]
    }
  ]
}
```


---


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
