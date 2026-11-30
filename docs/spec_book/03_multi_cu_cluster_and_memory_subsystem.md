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
