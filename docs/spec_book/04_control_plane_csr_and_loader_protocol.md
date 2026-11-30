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
