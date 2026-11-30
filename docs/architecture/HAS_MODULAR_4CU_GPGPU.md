# Hardware Architecture Specification (HAS) — Modular 4-CU RISC-V GPGPU (`MCS1` v1.4)

- **Document ID**: `HAS-MODULAR-4CU-MCS1-V1.4`
- **Status**: **Physical Silicon Verified (Kria KV260 revB, `xck26-sfvc784-2LV-c`)**
- **Date**: 2026-11-30
- **Top-Level Wrapper**: [fpga/rtl/modular_multi_kv260_wrapper.v](../../fpga/rtl/modular_multi_kv260_wrapper.v) (`modular_multi_system_wrapper` BD)
- **Core Shell RTL**: [fpga/rtl/modular_multi_core_top.v](../../fpga/rtl/modular_multi_core_top.v), [fpga/rtl/modular_multi_core_adapter.v](../../fpga/rtl/modular_multi_core_adapter.v), [fpga/rtl/modular_host_backend.v](../../fpga/rtl/modular_host_backend.v), [fpga/rtl/modular_program_store.v](../../fpga/rtl/modular_program_store.v), [fpga/rtl/modular_axi_memory.v](../../fpga/rtl/modular_axi_memory.v)
- **HLS Compute Subsystem**: [hls/src/modular/multi_core_system.h](../../hls/src/modular/multi_core_system.h), [hls/src/modular/rv_core.h](../../hls/src/modular/rv_core.h), [hls/src/modular/response_router.h](../../hls/src/modular/response_router.h), [hls/src/modular/memory_protocol.h](../../hls/src/modular/memory_protocol.h)
- **Host Compiler & Runtime**: [scripts/compile_cuda_to_rv32.py](../../scripts/compile_cuda_to_rv32.py), [driver/src/modular_cuda_launch.h](../../driver/src/modular_cuda_launch.h), [scripts/run_cuda_on_fpga.py](../../scripts/run_cuda_on_fpga.py)
- **Physical Verification Report**: [docs/verification/kria_results.md](../verification/kria_results.md)

---

## 1. Executive Summary & Architectural Parameters

The **Modular 4-CU RISC-V GPGPU (`MCS1` v1.4)** is a physically verified, deterministic SIMT accelerator implemented on the AMD/Xilinx Zynq UltraScale+ MPSoC (**Kria KV260**). It executes compiled **CUDA C++ (`.cu`)** kernels lowered through 32-bit PTX to **RISC-V `RV32I`** machine code across **4 parallel Compute Units (CUs) $\times$ 4 SIMD lanes = 16 concurrent hardware threads**.

| Parameter | Value / Specification | Hardware Source |
| --- | --- | --- |
| **Device ID (`CSR_ID`)** | `0x4D435301` (`"MCS1"`) | [fpga/rtl/modular_multi_core_adapter.v](../../fpga/rtl/modular_multi_core_adapter.v#L341) |
| **Architecture Version (`CSR_VERSION`)** | `0x00010004` (Major `1`, `4` CUs) | [fpga/rtl/modular_multi_core_adapter.v](../../fpga/rtl/modular_multi_core_adapter.v#L342) |
| **Capabilities (`CSR_CAPS`)** | `0x0004000F` (`4` Lanes/CU, `4` CUs active mask `0xF`) | [fpga/rtl/modular_multi_core_adapter.v](../../fpga/rtl/modular_multi_core_adapter.v#L343) |
| **Program Loader ID (`LOADER_ID`)** | `0x4C445231` (`"LDR1"`) | [fpga/rtl/modular_host_backend.v](../../fpga/rtl/modular_host_backend.v#L103) |
| **Compute Units (`MULTI_CORE_CUS`)** | `4` independent Compute Units (`CU0..CU3`) | [hls/src/modular/multi_core_system.h](../../hls/src/modular/multi_core_system.h#L9) |
| **SIMD Lanes per CU (`MULTI_CORE_LANES`)** | `4` lockstep lanes per CU (`Lane 0..3`) | [hls/src/modular/multi_core_system.h](../../hls/src/modular/multi_core_system.h#L10) |
| **Total Hardware Threads per Launch** | `16` concurrent hardware threads (`4 CUs × 4 Lanes`) | `WORK = 0x000FFFFF` |
| **Register File per CU** | `4 lanes × 32 registers × 32-bit` (`512 B` / CU, `2 KiB` total) | [hls/src/modular/rv_core.h](../../hls/src/modular/rv_core.h#L27) |
| **Instruction Store (`PROGRAM_WORDS`)** | `256 × 32-bit` words (`1 KiB`), shared read-only during run | [fpga/rtl/modular_program_store.v](../../fpga/rtl/modular_program_store.v#L7) |
| **Control Bus (`S_AXI`)** | `AXI4-Lite` 32-bit slave at `0xA000_0000` (`4 KiB` aperture) | [fpga/rtl/modular_multi_kv260_wrapper.v](../../fpga/rtl/modular_multi_kv260_wrapper.v#L15) |
| **Data Bus (`M_AXI`)** | `AXI4` 32-bit master (`LEN=0`, single-beat) to `S_AXI_HPC0_FPD` | [fpga/rtl/modular_axi_memory.v](../../fpga/rtl/modular_axi_memory.v#L7) |
| **Global Memory Aperture** | `0x6000_0000 .. 0x63FF_FFFF` (`64 MiB` physical DDR) | [fpga/rtl/modular_multi_kv260_wrapper.v](../../fpga/rtl/modular_multi_kv260_wrapper.v#L121) |
| **Clock Frequency (`aclk`)** | `100 MHz` (`99.999 MHz` PL0 reference clock, single clock domain) | `WNS = +2.413 ns`, `WHS = +0.010 ns` |

---

## 2. Top-Level Block Diagram & Module Hierarchy

```mermaid
graph TB
    subgraph PS["Zynq UltraScale+ MPSoC Processing System (ARM Cortex-A53)"]
        HOST["Supervised Linux Runner / Driver\n(modular_cuda_launch / run_cuda_on_fpga.py)"]
        HPM0["M_AXI_HPM0_FPD\n(0xA000_0000 Control Aperture)"]
        HPC0["S_AXI_HPC0_FPD\n(0x6000_0000..0x63FF_FFFF 64 MiB DDR)"]
        GIC["PL_PS_IRQ0 (/dev/uio4)"]
    end

    subgraph PL["Programmable Logic — modular_multi_kv260_wrapper (100 MHz Single Clock Domain)"]
        AXIL["modular_axil_bridge\n(AXI4-Lite Slave → Single-Transaction Req/Rsp)"]
        BACKEND["modular_host_backend\n(Address Router: 0x000..0x0FC CSR | 0x100..0x11C Loader)"]
        PSTORE["modular_program_store\n(256 × 32-bit Instruction RAM + Valid Bitmask)"]
        ADAPTER["modular_multi_core_adapter\n(CSR Bank + 4-Tick Autoseed + Fetch Mux + HLS Tick Sequencer)"]

        subgraph HLS_IP["modular_multi_core_tick (HLS Generated IP)"]
            CU0["CoreState CU0\n(4 SIMD Lanes, 5-Stage Non-Overlapped RV32I)"]
            CU1["CoreState CU1\n(4 SIMD Lanes, 5-Stage Non-Overlapped RV32I)"]
            CU2["CoreState CU2\n(4 SIMD Lanes, 5-Stage Non-Overlapped RV32I)"]
            CU3["CoreState CU3\n(4 SIMD Lanes, 5-Stage Non-Overlapped RV32I)"]
            RR["Stateful Round-Robin Request Arbiter (rr_ptr)"]
            ROUTER["Exact-Tag Response Router\n(160b Req / 128b Rsp, CU/Lane/Epoch/Tx Match)"]
        end

        AXIMEM["modular_axi_memory\n(Aperture Guard 0x6000_0000..0x63FF_FFFF → AXI4 Master)"]
    end

    HOST --> HPM0
    HPM0 --> AXIL
    AXIL --> BACKEND
    BACKEND -- "0x000..0x0FC" --> ADAPTER
    BACKEND -- "0x100..0x11C" --> PSTORE
    ADAPTER -- "Fetch Arbiter (CU0..CU3)" --> PSTORE
    PSTORE -- "32-bit RV32I Word + Fault" --> ADAPTER
    ADAPTER <--> HLS_IP
    CU0 & CU1 & CU2 & CU3 --> RR
    RR -- "160-bit MemoryRequest" --> ADAPTER
    ADAPTER -- "memory_valid/ready" --> AXIMEM
    AXIMEM -- "m_axi_aw/w/b, m_axi_ar/r" --> HPC0
    AXIMEM -- "128-bit MemoryResponse" --> ADAPTER
    ADAPTER --> ROUTER
    ROUTER --> CU0 & CU1 & CU2 & CU3
    ADAPTER -- "irq" --> GIC
```

### RTL & HLS Module Inventory

| Module | File | Role |
| --- | --- | --- |
| `modular_multi_kv260_wrapper` | [fpga/rtl/modular_multi_kv260_wrapper.v](../../fpga/rtl/modular_multi_kv260_wrapper.v) | Board-level pin/bus wrapper; maps `0xA000_xxxx` to local `0x0000_xxxx` and enforces `0x6000_0000..0x63FF_FFFF` DDR aperture. |
| `modular_multi_core_top` | [fpga/rtl/modular_multi_core_top.v](../../fpga/rtl/modular_multi_core_top.v) | Synchronized 2-FF reset release (`reset_release[1:0]`) and structural interconnect of bridge, backend, adapter, program store, and AXI4 memory. |
| `modular_axil_bridge` | [fpga/rtl/modular_axil_bridge.v](../../fpga/rtl/modular_axil_bridge.v) | Converts `S_AXI` AXI4-Lite slave transactions into a serialized internal request/response handshake. |
| `modular_host_backend` | [fpga/rtl/modular_host_backend.v](../../fpga/rtl/modular_host_backend.v) | Decodes host offsets: routes `0x000..0x0FC` to `modular_multi_core_adapter` and `0x100..0x11C` to `modular_program_store`. |
| `modular_program_store` | [fpga/rtl/modular_program_store.v](../../fpga/rtl/modular_program_store.v) | 256-word synchronous instruction RAM with per-word `word_valid` bitmap, `CLEAR`/`WRITE`/`COMMIT` state machine, and bounds-checked instruction fetch. |
| `modular_multi_core_adapter` | [fpga/rtl/modular_multi_core_adapter.v](../../fpga/rtl/modular_multi_core_adapter.v) | Sequences the `ap_ctrl_hs` HLS core (`IDLE → START → RUN → COMMIT`), implements the CSR bank (`0x00..0x84`), 4-tick 16-thread `CFG_AUTOSEED` (`0x50`), round-robin instruction fetch mux across 4 CUs, and memory request/response latches. |
| `multiCoreSystemTick` | [hls/src/modular/multi_core_system.h](../../hls/src/modular/multi_core_system.h) | Instantiates 4 `CoreState<4>` instances, stateful round-robin memory request arbiter (`rr_ptr`), exact-ID `ResponseRouterState`, and inter-CU barrier tracker. |
| `coreTick` | [hls/src/modular/rv_core.h](../../hls/src/modular/rv_core.h) | 4-lane SIMD `RV32I` processor core with non-overlapped 5-stage execution (`IF → ID → EX → MEM → WB`) and strict fault detection. |
| `modular_axi_memory` | [fpga/rtl/modular_axi_memory.v](../../fpga/rtl/modular_axi_memory.v) | Uncached 1-outstanding-request AXI4 master (`AWSIZE=2`, `ARSIZE=2`, `LEN=0`) with hardware aperture and alignment protection. |

---

## 3. Compute Unit (CU) Microarchitecture & ISA Specification

### 3.1 Execution Pipeline (`CoreState<4>`)

Each of the 4 Compute Units executes a 1-warp (4-SIMD-lane) non-overlapped 5-stage state machine ([hls/src/modular/rv_core.h](../../hls/src/modular/rv_core.h#L156)):

1. **`IF` (Instruction Fetch)**: Asserts `fetch_valid` with `fetch_address = if_stage.pc`. The adapter's round-robin fetch multiplexer services each requesting CU from the shared 256-word `modular_program_store`.
2. **`ID` (Instruction Decode & Register Read)**: Extracts `rs1` (`bits[19:15]`) and `rs2` (`bits[24:20]`) and reads `ex_stage.a[0..3]` and `ex_stage.b[0..3]` across all 4 SIMD lanes (`x0` hardwired to `0`).
3. **`EX` (SIMD Execute & Divergence Check)**: Evaluates the instruction across all active lanes (`state.mask[l] == 1`). Verifies opcode legality, address alignment, and uniform branch targets across active lanes.
4. **`MEM` (Serialized Multi-Lane Load/Store Unit)**:
   - For non-memory instructions, advances directly to `WB`.
   - For `LW`/`SW`, iterates sequentially across each active lane `l` (`coreNextLane`), issuing a 160-bit tagged `MemoryRequest` and waiting for a matching 128-bit `MemoryResponse` (`transaction`, `epoch`, `cu`, `warp`, `lane` equality) before advancing to the next active lane.
5. **`WB` (Writeback & Instruction Retire)**: Writes `wb.value[l]` to `registers[l][rd]` for all active lanes (when `rd != 0`), increments the 64-bit `retired` counter, and either halts (`running = false, halted = true` on `RET`) or activates `if_stage` at `wb.next_pc`.

### 3.2 Supported Hardware ISA (`RV32I` + Custom Halt)

| Category | Opcode (`[6:0]`) | Supported Instructions | Semantics & Hardware Notes |
| --- | --- | --- | --- |
| **Upper Immediate** | `0x37`, `0x17` | `LUI`, `AUIPC` | `LUI`: `rd = imm20 << 12`; `AUIPC`: `rd = pc + (imm20 << 12)`. |
| **Integer ALU (Imm)** | `0x13` | `ADDI`, `SLTI`, `SLTIU`, `XORI`, `ORI`, `ANDI`, `SLLI`, `SRLI`, `SRAI` | Full 32-bit two's complement and logical operations per lane. |
| **Integer ALU (Reg)** | `0x33` | `ADD`, `SUB`, `SLL`, `SLT`, `SLTU`, `XOR`, `SRL`, `SRA`, `OR`, `AND` | `funct7 == 0x00` or `0x20` (`SUB`, `SRA`). Any other `funct7` (e.g., `RV32M` `0x01`) raises `CORE_ILLEGAL`. |
| **Memory Access** | `0x03`, `0x23` | `LW`, `SW` (`funct3 == 3'b010` only) | 32-bit word-aligned global DDR access (`addr[1:0] == 2'b00`). Byte/halfword (`LB`/`LH`/`SB`/`SH`) raise `CORE_ILLEGAL`; unaligned addresses raise `CORE_ALIGNMENT`. |
| **Conditional Branch** | `0x63` | `BEQ`, `BNE`, `BLT`, `BGE`, `BLTU`, `BGEU` | All active lanes in a CU must resolve to the **same** `target` PC; otherwise hardware halts with `CORE_DIVERGENCE` (`fault = 5`). |
| **Unconditional Jump** | `0x6F`, `0x67` | `JAL`, `JALR` (`funct3 == 3'b000`) | Writes `pc + 4` to `rd` and jumps to target (`target[1:0] == 0`). |
| **Kernel Halt (`RET`)** | `0x2B` | Custom `0x0000302B` (`RET`) | Sets `wb.halt = true`, transitioning CU to `halted = 1, running = 0`. |

### 3.3 Hardware Fault Codes (`CoreFault` & `MemoryFault`)

| Fault Domain | Code | Name | Trigger Condition |
| --- | --- | --- | --- |
| **Core Fault (`status[5:2]`)** | `0` | `CORE_OK` | Normal operation. |
| | `1` | `CORE_ILLEGAL` | Unsupported opcode, `funct3`, or `funct7` (e.g., `LB`, `MUL`, `FADD`). |
| | `2` | `CORE_ALIGNMENT` | Unaligned `start_pc`, branch target, or `LW`/`SW` effective address (`addr[1:0] != 0`). |
| | `3` | `CORE_MEMORY` | Downstream AXI4 bus error (`SLVERR`/`DECERR`) or out-of-aperture address (`outside 0x6000_0000..0x63FF_FFFF`). |
| | `4` | `CORE_PROTOCOL` | Tag mismatch, corrupted reserved response bits, or invalid AXI `RID`/`BID`/`RLAST`. |
| | `5` | `CORE_DIVERGENCE` | Active lanes within the same CU computed different next-PC targets on a branch/jump. |
| | `6` | `CORE_FETCH` | Instruction fetch address outside committed `image_words` or uncommitted `modular_program_store`. |
| **Memory Fault (`status[19:16]`)** | `0..4` | `MEMORY_OK` (0), `BUS_ERROR` (1), `PROTOCOL_ERROR` (2), `ALIGNMENT_ERROR` (3), `UNSUPPORTED` (4) | Generated by `modular_axi_memory` and latched into the core on response reception. |

---

## 4. Memory Subsystem & Internal Packet Protocol

### 4.1 Physical Memory Map

| Address Range | Size | Domain | Description & Conventions |
| --- | --- | --- | --- |
| `0xA000_0000 .. 0xA000_00FC` | `256 B` | AXI4-Lite (`S_AXI`) | **System CSR Bank** (`modular_multi_core_adapter`). |
| `0xA000_0100 .. 0xA000_011C` | `32 B` | AXI4-Lite (`S_AXI`) | **Program Store Loader Bank** (`modular_host_backend` $\rightarrow$ `modular_program_store`). |
| `0x6000_0000 .. 0x63FF_FFFF` | `64 MiB` | AXI4 (`M_AXI` $\rightarrow$ `HPC0`) | **Global Memory Aperture** in PS DDR4 (hardware-enforced by `modular_axi_memory`). |
| `0x6000_0300 .. 0x6000_03FF` | `256 B` | Convention (DDR) | **Kernel Parameter Block** (base address seeded in register `x4` of all 16 threads). |
| `0x6000_0400 .. 0x63FF_FFFF` | `~64 MiB` | Convention (DDR) | **Device Data Buffers** (input/output arrays at `0x100`-aligned offsets). |

### 4.2 160-Bit Memory Request & 128-Bit Response Wire Format

Defined in [hls/src/modular/memory_protocol.h](../../hls/src/modular/memory_protocol.h):

- **`RequestBits` (`160 bits`, Core $\rightarrow$ Arbiter $\rightarrow$ `modular_axi_memory`)**:
  - `bits[31:0]`: `address` (32-bit absolute physical byte address)
  - `bits[63:32]`: `data` (32-bit write payload for `SW`, `0` for `LW`)
  - `bits[79:64]`: `transaction` (16-bit per-CU monotonically increasing sequence ID)
  - `bits[95:80]`: `epoch` (16-bit per-CU kernel launch epoch counter)
  - `bits[103:96]`: `cu` (8-bit Compute Unit ID `0..3`)
  - `bits[119:104]`: `warp` (16-bit warp ID, `0` in single-warp CU)
  - `bits[127:120]`: `lane` (8-bit SIMD lane ID `0..3`)
  - `bit[128]`: `write` (`1` = `SW`, `0` = `LW`)
  - `bits[132:129]`: `byte_enable` (`4'b1111`)
  - `bits[134:133]`: `size_log2` (`2'd2` = 4-byte word)
  - `bits[159:135]`: Reserved (`0`; non-zero triggers `MEMORY_UNSUPPORTED`)

- **`ResponseBits` (`128 bits`, `modular_axi_memory` $\rightarrow$ `ResponseRouter` $\rightarrow$ Core)**:
  - `bits[31:0]`: `data` (32-bit read data for `LW`, `0` for `SW`)
  - `bits[47:32]`: `transaction`
  - `bits[63:48]`: `epoch`
  - `bits[71:64]`: `cu` (used by `ResponseRouter` for exact 1-of-4 CU delivery)
  - `bits[87:72]`: `warp`
  - `bits[95:88]`: `lane`
  - `bits[99:96]`: `fault` (`MemoryFault` code `0..4`)
  - `bits[127:100]`: Reserved (`0`)

---

## 5. Complete Control & Status Register (CSR) Map (`0xA000_0000`)

All registers are 32-bit word-aligned. Unaligned accesses return `AXI_DECERR` (`2'b11`). Illegal writes or writes while busy return `AXI_SLVERR` (`2'b10`).

### 5.1 System Control, Launch & Telemetry Bank (`0x000 .. 0x084`)

| Offset | Register Name | Access | Reset / Value | Bitfields & Description |
| --- | --- | --- | --- | --- |
| `0x00` | `CSR_ID` | RO | `0x4D435301` | Device magic `"MCS1"`. |
| `0x04` | `CSR_VERSION` | RO | `0x00010004` | `[31:16]=1` (v1), `[15:0]=4` (4 Compute Units). |
| `0x08` | `CSR_CAPS` | RO | `0x0004000F` | `[19:16]=4` (4 SIMD lanes/CU), `[3:0]=0xF` (4 CUs present). |
| `0x0C` | `CSR_STATUS` | RO | `0x00000000` | `[0]=any_busy`, `[1]=all_halted`, `[2]=enabled`, `[11:8]=s_done[3:0]`, `[15:12]=s_fault[3:0]`. |
| `0x10` | `CSR_ENABLE` | RW | `0x00000000` | `[0]=enabled`. Rejects writes (`SLVERR`) while `any_busy == 1`. |
| `0x14` | `CSR_COMMAND` | WO | — | `[31:16]=seq` (must be non-zero and `!= ack_seq`), `[7:0]=opcode`: `1`=`START`, `5`=`SOFTRESET`, `6`=`SNAPSHOT`. |
| `0x18` | `CSR_ACK` | RO | `0x00000000` | `[31:16]=ack_seq`, `[1:0]=ack_err` (`0`=OK, `3`=Rejected). |
| `0x1C` | `CSR_IRQ_MASK` | RW | `0x00000000` | `[3:0]` interrupt enable mask (`[0]=DONE`, `[1]=FAULT`, `[2]=REJECTED`, `[3]=SNAPSHOT`). |
| `0x20` | `CSR_IRQ_PENDING` | RW1C | `0x00000000` | `[3:0]` latched interrupt pending bits (write `1` to clear). |
| `0x24` | `CSR_PC_LO` | RW | `0x00000000` | Entry program counter (`pc_lo[1:0]` must be `00`). |
| `0x28` | `CSR_PC_HI` | RW | `0x00000000` | Must be `0x00000000` on 32-bit RV32I cores. |
| `0x2C` | `CSR_WORK` | RW | `0x00000000` | `[19:16]=cu_mask` (`0` or `0xF` for all 4 CUs), `[15:0]=lane_masks` (`4 bits × 4 CUs`, `0x000FFFFF` = all 16 threads). |
| `0x30` | `CSR_SNAP_LO` | RO | `0x00000000` | Lower 32 bits of total retired instructions across all 4 CUs captured by `CMD_SNAPSHOT`. |
| `0x34` | `CSR_SNAP_HI` | RO | `0x00000000` | Upper 32 bits of total retired instructions captured by `CMD_SNAPSHOT`. |
| `0x38` | `CSR_SNAP_SEQ` | RO | `0x00000000` | `[15:0]` sequence number of last `CMD_SNAPSHOT`. |
| `0x40` | `CSR_CFG_CU` | RW | `0x00000000` | `[1:0]` target CU (`0..3`) for manual register staging. |
| `0x44` | `CSR_CFG_LANE` | RW | `0x00000000` | `[7:0]` target SIMD lane (`0..3`) for manual register staging. |
| `0x48` | `CSR_CFG_REG` | RW | `0x00000000` | `[4:0]` target RISC-V register (`x0..x31`) for manual register staging. |
| `0x4C` | `CSR_CFG_DATA` | RW | `0x00000000` | Writes `csr_req_data` into `registers[cfg_cu][cfg_lane][cfg_reg]` in 1 HLS tick. |
| `0x50` | `CSR_CFG_AUTOSEED` | RW | `0x00000000` | **Hardware 16-Thread Autoseeder**: writing `base_tid` (`bits[31:4] << 4`) automatically seeds `x3 = base_tid + cu*4 + lane` across all 4 CUs $\times$ 4 lanes in 4 hardware ticks. Reading `[0]` returns `autoseed_active`. |
| `0x60..0x6C` | `CSR_CU{0..3}_STATUS` | RO | `0x00000000` | Per-CU live status word (`[0]=running`, `[1]=halted`, `[5:2]=fault`, `[10:6]=stage_valid`, `[11]=waiting_rsp`, `[19:16]=mem_fault`, `[31:24]=lane`). |
| `0x70..0x7C` | `CSR_CU{0..3}_RETIRED` | RO | `0x00000000` | Per-CU retired instruction count (`bits[31:0]`). |
| `0x80` | `CSR_BARRIER_GEN` | RO | `0x00000000` | Current inter-CU barrier generation counter. |
| `0x84` | `CSR_BARRIER_STATE` | RO | `0x00000000` | `[6:3]=s_barrier_arrivals[3:0]`, `[2:0]=s_rr_ptr[2:0]`. |

### 5.2 Program Store Loader Bank (`0x100 .. 0x11C`)

| Offset | Register Name | Access | Reset / Value | Description |
| --- | --- | --- | --- | --- |
| `0x100` | `LOADER_ID` | RO | `0x4C445231` | Loader magic `"LDR1"`. |
| `0x104` | `LOADER_STATUS` | RO | `0x00000000` | `[0]=image_valid` (`committed`), `[1]=engine_busy`. |
| `0x108` | `LOADER_ENTRY_PC` | RO | `0x00000000` | Committed `entry_pc`. |
| `0x10C` | `LOADER_WORDS` | RO | `0x00000000` | Committed instruction count (`image_words`). |
| `0x110` | `LOADER_STAGE_ADDR` | RW | `0x00000000` | Byte address in instruction store (`0x0000_0000 .. 0x0000_03FC`) or `entry_pc` on commit. |
| `0x114` | `LOADER_STAGE_DATA` | RW | `0x00000000` | 32-bit `RV32I` instruction word to write. |
| `0x118` | `LOADER_STAGE_COUNT` | RW | `0x00000000` | Total instruction word count (`1..256`) on commit. |
| `0x11C` | `LOADER_DOORBELL` | WO | — | Opcode: `0` = `CLEAR` (open image), `1` = `WRITE_WORD` (`ram[addr>>2] = data`), `2` = `COMMIT` (verify contiguous `0..count-1` words valid and lock image). |

---

## 6. Software-Hardware ABI & End-to-End Execution Sequence

### 6.1 Register ABI Convention (`scripts/compile_cuda_to_rv32.py`)

| RISC-V Register | ABI Role | Initialization Mechanism |
| --- | --- | --- |
| `x0` (`zero`) | Constant `0` | Hardwired in `rv_core.h`. |
| `x3` (`gp`) | Global Hardware Thread ID (`0..15` or `base_tid + 0..15`) | Seeded in 4 hardware ticks via `CSR_CFG_AUTOSEED` (`0x50`). |
| `x4` (`tp`) | Parameter Block Base Pointer (`0x6000_0300`) | Seeded across all 4 CUs $\times$ 4 lanes via `CSR_CFG_CU/LANE/REG/DATA` (`0x40..0x4C`). |
| `x5 .. x30` | General-Purpose Allocatable Registers (26 regs) | Linear-scan register allocator with loop-liveness extension in `compile_cuda_to_rv32.py`. |
| `x31` (`t6`) | Compiler Scratch Register | Used for 32-bit immediate materialization, shift amounts, branchless `selp`/`min`/`max`/`abs.s32` masks, and `BGE`/`BGEU` inversion. |

### 6.2 Deterministic Launch & Relaunch Protocol (`modular_cuda_launch`)

1. **Quiescent Check & Soft Reset**: Read `CSR_ID` (`0x4D435301`) and `CSR_STATUS`. Issue `CMD_SOFTRESET` (`opcode = 5`) to return all 4 CUs to clean idle (`status = 0`).
2. **Stage DDR Buffers & Parameter Block**: Write input arrays to `0x6000_0400+` and kernel arguments (`uint32_t` pointers/scalars) to `0x6000_0300+` over `/dev/mem` (`O_RDWR | O_SYNC`).
3. **Program Upload (`0x110..0x11C`)**: Issue `LOADER_DOORBELL = 0` (`CLEAR`), write $N \le 256$ `RV32I` words via `STAGE_ADDR`/`STAGE_DATA`/`DOORBELL = 1`, and seal with `STAGE_ADDR = 0`, `STAGE_COUNT = N`, `DOORBELL = 2` (`COMMIT`). Verify `LOADER_STATUS == 0x1`.
4. **Thread & Parameter Seeding**: Write `base_tid` to `CSR_CFG_AUTOSEED` (`0x50`) to seed `x3 = base_tid + 0..15`, then write `0x6000_0300` into `x4` for all 16 threads (`0x40..0x4C`).
5. **Kernel Launch**: Write `CSR_PC_LO = 0`, `CSR_WORK = 0x000FFFFF` (4 CUs, 4 lanes each), `CSR_ENABLE = 1`, and `CSR_COMMAND = (seq << 16) | 1` (`START`).
6. **Completion Polling & Telemetry Snapshot**: Poll `CSR_STATUS` until `CSR_STATUS == 0x00000F06` (`any_busy=0`, `all_halted=1`, `enabled=1`, `s_done=0xF`, `s_fault=0x0`). Issue `CMD_SNAPSHOT` (`opcode = 6`) and read `CSR_CU{0..3}_RETIRED` (`0x70..0x7C`).
7. **Multi-Block / Multi-Hop Relaunch**: For multi-block grids or iterative multi-hop graph algorithms (such as BFS), issue `CMD_SOFTRESET` (`opcode = 5`), update `CFG_AUTOSEED` or swap DDR frontier pointers at `0x6000_0300`, and relaunch without reloading the FPGA bitstream.

---

## 7. Synthesis, Timing & Physical Qualification Summary (Kria KV260)

### 7.1 Vivado Implementation & Resource Utilization (`xck26-sfvc784-2LV-c`)

| Metric / Resource | Used | Available (`xck26`) | Utilization / Margin |
| --- | --- | --- | --- |
| **CLB LUTs** | `15,942` | `117,120` | **`13.61%`** |
| **CLB Flip-Flops (Registers)** | `20,344` | `234,240` | **`8.69%`** |
| **Block RAM (`RAMB36`)** | `28` | `144` | **`19.44%`** |
| **DSP Slices (`DSP48E2`)** | `0` | `1,248` | **`0.00%`** (`1,248` DSPs free for `RV32M`/`RV32F` expansion) |
| **Clock Constraint (`aclk`)** | `10.000 ns` (`100 MHz`) | — | **`WNS = +2.413 ns`**, **`WHS = +0.010 ns`** (`0` failing endpoints) |
| **Routed Nets / DRC** | `33,857 / 33,857` | — | **`0` routing errors, `0` DRC errors** |

### 7.2 Physical Workload Qualification Summary (`ubuntu@kria-84`)

- **4 Core Showcase CUDA Kernels** (`vector_add`, `saxpy_grid_stride`, `stencil_3tap_grid_stride`, `xorshift32_grid_stride`): **PASS** (`256 / 256` DDR words verified, `0` mismatches).
- **16 Rodinia CUDA Benchmark Kernels** (6 BFS Graph Variants + HotSpot, Needleman-Wunsch, Gaussian Elimination, PathFinder, SRAD, Backpropagation, K-Means, k-NN, LUD, LavaMD): **PASS** (`1,984 / 1,984` DDR words verified across `31` output buffers, `9,576` retired warp instructions, `0` mismatches).
- **Multi-Hop Iterative BFS Convergence Campaign** (`4` graph topologies, `13` BFS hops, `26` physical kernel launches alternating Kernel 1 & Kernel 2 until frontier `mask == 0`): **PASS** (`4,992 / 4,992` DDR words verified, `18,564` retired warp instructions, `0` mismatches).

---

## 8. Prioritized Hardware & Compiler Enablement Roadmap

Ordered from **simplest to most complex**, prioritizing **hardware enablement first** (leveraging the `86%` free LUTs, `80%` free BRAMs, and `100%` (`1,248`) free DSP48E2 slices on the Kria KV260), and then ranked by **highest architectural impact**:

| Priority | Feature to Enable | Layer (HW Preferable) | Complexity | Hardware Cost (`xck26`) | Architectural & Workload Impact | Exact Implementation Target |
| --- | --- | --- | --- | --- | --- | --- |
| **P1** | **Expand Instruction Store (`256` $\rightarrow$ `1024`/`2048` words)** | **Hardware (RTL parameter)** + Compiler check | **Trivial** (1-line parameter in `modular_multi_kv260_wrapper.v`) | `+1` to `+2` `RAMB36` (`< 1.5%` BRAM) | **High**: Immediately allows deep loop unrolling, complex multi-phase Rodinia kernels, and inlined helper functions without hitting the 256-instruction limit. | `PROGRAM_WORDS` in [fpga/rtl/modular_multi_kv260_wrapper.v](../../fpga/rtl/modular_multi_kv260_wrapper.v#L120) and [fpga/rtl/modular_program_store.v](../../fpga/rtl/modular_program_store.v#L7). |
| **P2** | **Native `RV32M` Integer Multiply/Divide (`MUL`, `MULH`, `DIV`, `REM`)** | **Hardware (HLS `rv_core.h`)** + Compiler `mul.lo`/`div`/`rem` | **Low** (~20 lines in `rv_core.h` `op == 0x33 && f7 == 1`) | `16` to `48` `DSP48E2` (`< 4%` of `1,248` free DSPs) | **Very High**: Enables 1-cycle dynamic `reg * reg` multiplication (`a[i] * b[i]`) and 2D/3D matrix indexing (`row * stride + col`) in hardware instead of shift-add constants. | `op == 0x33` in [hls/src/modular/rv_core.h](../../hls/src/modular/rv_core.h#L204) + remove constant restriction on `mul.lo` in [scripts/compile_cuda_to_rv32.py](../../scripts/compile_cuda_to_rv32.py). |
| **P3** | **Per-Lane Predicated Store / Conditional Write (`WSEL` or Store Mask)** | **Hardware (HLS `rv_core.h`)** + Compiler predicated `st.global` | **Low–Medium** (skip inactive/masked lane in `MEM` stage or add `byte_enable = 0` no-op store) | `< 200` LUTs (`0` DSPs, `0` BRAMs) | **Very High**: Eliminates the branchless read-modify-write hazard across CUs (`cost[e] = act ? new : old`), allowing arbitrary unstructured graphs in BFS without modulo-16 edge partitioning. | `MEM` stage in [hls/src/modular/rv_core.h](../../hls/src/modular/rv_core.h#L244) (`@p st.global` in PTX). |
| **P4** | **Sub-Word Memory Access (`LB`, `LBU`, `LH`, `LHU`, `SB`, `SH`)** | **Hardware (HLS `rv_core.h` + `modular_axi_memory.v`)** | **Low–Medium** (enable `funct3` `0,1,4,5` and drive `m_axi_wstrb` / byte-lane shift) | `< 300` LUTs | **Medium–High**: Enables `uint8_t`/`int16_t` image pixels, DNA bases (`char` in Needleman-Wunsch), and compact boolean frontier arrays (`uint8_t mask[]` in BFS). | `funct3` check in [hls/src/modular/rv_core.h](../../hls/src/modular/rv_core.h#L219) and `m_axi_wstrb` in [fpga/rtl/modular_axi_memory.v](../../fpga/rtl/modular_axi_memory.v#L79). |
| **P5** | **Global Memory Atomics at AXI Memory Adapter (`AMOADD.W`, `AMOMIN.W`, `AMOMAX.W`, `AMoor.W`)** | **Hardware (`modular_axi_memory.v` + `memory_protocol.h`)** | **Medium** (atomic read-ALU-write state in `modular_axi_memory` serialization point) | `< 500` LUTs | **Very High**: Because all 4 CUs serialize through `modular_axi_memory`, adding an RMW state there gives true lock-free cross-CU `atomicAdd` / `atomicMin` in DDR for BFS, histograms, and reductions. | Add `atomic_op` in `RequestBits[138:135]` ([hls/src/modular/memory_protocol.h](../../hls/src/modular/memory_protocol.h#L27)) and RMW state in [fpga/rtl/modular_axi_memory.v](../../fpga/rtl/modular_axi_memory.v#L96). |
| **P6** | **Wire Inter-CU Hardware Barrier Instruction (`BARRIER` opcode)** | **Hardware (`rv_core.h` $\leftrightarrow$ `multi_core_system.h`)** | **Medium** (the barrier tracker `barrier_arrivals`/`barrier_generation` already exists in `multi_core_system.h`!) | `< 150` LUTs | **High**: Allows all 4 CUs to synchronize mid-kernel (`__syncthreads()` across 16 threads) without returning to the ARM host between BFS hops or stencil steps. | Connect custom opcode `0x0B`/`FENCE` in [hls/src/modular/rv_core.h](../../hls/src/modular/rv_core.h) to `barrier_valid` in [hls/src/modular/multi_core_system.h](../../hls/src/modular/multi_core_system.h#L166). |
| **P7** | **2D/3D Grid & Block Indexing + Stack Spilling in Compiler** | **Software (`compile_cuda_to_rv32.py` + `modular_cuda_launch`)** | **Medium** (pure software / ABI extension) | `0` HW resources | **Medium–High**: Supports `threadIdx.y/z`, `blockIdx.y/z`, and kernels with $>26$ live variables via per-thread DDR stack frames. | [scripts/compile_cuda_to_rv32.py](../../scripts/compile_cuda_to_rv32.py) and parameter block at `0x6000_0300`. |
| **P8** | **Hardware SIMT Branch Divergence & Reconvergence Stack** | **Hardware (`rv_core.h` + `divergence_stack.h`)** | **Medium–High** (replace `if (divergent) coreStop(CORE_DIVERGENCE)` with mask stack push/pop) | `~1,200` LUTs | **High**: Allows arbitrary thread-divergent `if/else` and variable-trip-count per-thread loops (`while (edge < deg[i])`) within a 4-lane warp. | Integrate [hls/src/simt_controller/divergence_stack.h](../../hls/src/simt_controller/divergence_stack.h) into [hls/src/modular/rv_core.h](../../hls/src/modular/rv_core.h#L242). |
| **P9** | **Shared Scratchpad Memory (`__shared__`) & 4-Lane Burst Coalescing** | **Hardware (`modular_multi_core_top.v` + `modular_axi_memory.v`)** | **High** (on-chip BRAM bank + 128-bit/4-beat AXI4 burst coalescer) | `8` to `16` `RAMB36` + `~2,000` LUTs | **High**: Multiplies memory bandwidth by $4\times$ when all 4 lanes access contiguous words (`A[tid]`) and enables fast on-chip tiled algorithms (LUD, HotSpot, NW). | [fpga/rtl/modular_multi_core_top.v](../../fpga/rtl/modular_multi_core_top.v) and [fpga/rtl/modular_axi_memory.v](../../fpga/rtl/modular_axi_memory.v). |
| **P10** | **Hardware Single-Precision Floating-Point (`RV32F` `fadd.s`, `fmul.s`, `fma.s`)** | **Hardware (HLS FP32 units in `rv_core.h`)** | **High** (FP32 pipeline + `f0..f31` register file or unified `x0..x31` Zfinx) | `~64` `DSP48E2` + `~6,000` LUTs (still `< 20%` of Kria KV260) | **High**: Runs unmodified IEEE-754 `float` CUDA kernels natively without `Q16` fixed-point scaling (using `Zfinx` avoids adding a second register file). | [hls/src/modular/rv_core.h](../../hls/src/modular/rv_core.h) + PTX `.f32` lowering in [scripts/compile_cuda_to_rv32.py](../../scripts/compile_cuda_to_rv32.py). |
