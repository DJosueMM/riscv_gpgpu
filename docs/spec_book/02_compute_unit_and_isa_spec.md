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
