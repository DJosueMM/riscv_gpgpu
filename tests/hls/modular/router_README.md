# Four-CU opaque response router smoke test

## Signature and contract

The verification entry point `modular_router_tick` is declared in
[router_smoke_top.h](router_smoke_top.h); the bounded transition and state are in
[response_router.h](../../../hls/src/modular/response_router.h).

Inputs, in declaration order:

- `bool soft_reset, force_reset, enable, input_valid`
- `ResponseBits input_data` (128 bits, experimental internal memory protocol v1)
- `ap_uint<4> ready_bus`
- `bool snapshot_request`, `ap_uint<16> snapshot_sequence`

Outputs, by reference, in declaration order:

- `bool input_ready`, `ap_uint<4> valid_bus`, `ap_uint<512> data_bus`
- `bool reset_ack, reset_rejected, reset_discarded, snapshot_ack`
- `ap_uint<16> snapshot_sequence_out`, `ap_uint<768> snapshot`, `ap_uint<64> status`

The top uses `ap_ctrl_hs`. One completed call advances one **logical tick**;
this is not a claim of one physical clock per tick or a live CSR interface.
Arguments/results are transaction-level HLS ports, with normal generated output
valid strobes. An integrating wrapper must latch all results together at
`ap_done`, not confuse those strobes with the payload's ready/valid bits, and
hold inputs stable for each transaction. Concurrent overlapping top calls are
not part of this adapter's contract.

There is **one retained response register total**, no hidden queues. Outputs
describe old state; new input is never bypassed directly to an output. CU `i`
uses bit `i` of `valid_bus`/`ready_bus` and bits `[128*i+127:128*i]` of
`data_bus`. Only the selected CU has valid/data; other data slices are zero.
Valid/data stay stable under a destination stall, independently of its ready
bit and other CUs' ready bits. Input ready is
`enable && (!retained_valid || selected_output_ready)` outside accepted reset.
Drain and replacement may happen on the same logical tick. `enable=false`
blocks admission only, not output drain. A blocked head causes head-of-line
blocking for all new packets; no fairness or independent output buffering is
promised. Eventual delivery requires that the selected sink eventually readies.

Only full wire bits `[71:64]` (CU) are interpreted. IDs 0..3 route by checked
equality; IDs 4..255 are **consumed/rejected and counted**, never modulo-routed.
Rejection requires an input handshake, hence available capacity even for an
invalid ID. No downstream error response is synthesized. Every other bit,
including transaction/epoch/warp/lane tags, data, fault, and reserved fields,
is retained exactly. The router intentionally performs no LSU/tag validation.

## Control, reset and observability

Snapshots are serviced independently on every logical tick that requests one,
including while blocked, disabled, receiving invalid input, or rejecting a busy
soft reset. A snapshot captures **pre-transition** counters/status, acknowledges
on that same call, and retains its complete shadow and sequence until replaced
or reset. Thus same-tick transfers and reset-rejection counts appear in the
next snapshot. Live `status` also describes pre-transition state. On accepted
reset both describe cleared state instead.

`status` wire layout (all other bits zero):

| Bits | Meaning |
|---|---|
| 0 | Retained response busy/valid |
| 1 | Sticky invalid-CU fault |
| 15:8 | Retained CU ID if busy, otherwise zero |
| 23:16 | Last invalid CU ID (zero until first invalid input) |

Snapshot is twelve 64-bit words, low word first:

| Word | Meaning |
|---|---|
| 0 | Non-reset logical ticks |
| 1 | Accepted input handshakes, including invalid IDs |
| 2 | Delivered output handshakes |
| 3 | Ticks with retained response blocked |
| 4 | Consumed invalid CU IDs |
| 5 | Busy soft-reset rejections |
| 6..9 | Delivered CU0..CU3 handshakes |
| 10 | Coherent status |
| 11 | Reserved, zero |

Counters are unsigned 64-bit, wrap modulo 2^64, and are local to this router.
Between resets, `accepted = delivered + invalid_ids + retained_valid` modulo
2^64, and `delivered = sum(delivered_cu)` modulo 2^64.

Soft reset is accepted only when **old** occupancy is empty; it suppresses all
transfers that tick and clears all local state/counters/snapshot. A busy soft
reset asserts `reset_rejected` and otherwise continues ordinary operation,
even if the response drains on that tick. `force_reset` takes priority over
soft reset; it unconditionally clears local state and suppresses all transfers.
`reset_discarded` explicitly reports if an accepted retained response was lost.
Forced-reset drops are NOT normal datapath loss and are not retained in reset
counters: the controller must record the discard pulse externally if needed.
Neither form of reset cancels memory-side traffic or flushes external queues.
Use force reset only with coordinated quiesce/flush/epoch change outside this
module. An empty router alone does not prove the wider memory system is idle.

## Test and isolated build

[router_smoke_tb.cpp](router_smoke_tb.cpp) checks the exported top against an
independent queue/counter scoreboard (never calls the transition as an oracle).
Coverage includes all four CUs, all 252 invalid 8-bit CU IDs, 12-tick per-CU
stalls with other sinks ready, simultaneous drain/refill, drain/invalid reject,
disabled admission with drain, blocked input pressure, sticky faults, stable
snapshot shadows/sequences, snapshots on blocked ticks, busy reset rejection,
and forced-reset loss accounting. A fixed-seed 1,200-packet randomized workload
uses four finite-capacity sink queues of depths 1/3/2/4 and independent finite
consumer stalls. Every tick checks exact 128-bit identity and conservation.
The randomized phase has a 6,000-tick hard bound; there are no unbounded waits.

Compile directly with a C++14 compiler, the Vitis include directory containing
`ap_int.h`, and the repository `hls/src` include directory. Compile/link only
the router top and testbench; run the resulting native executable. No shared
build files or runners are changed by this addition.

For optional isolated HLS verification: use a Tcl project outside the source
tree, set top `modular_router_tick`, add the router top as design source and
the testbench with `-tb`, set both include paths and `-std=c++14`, then run
`csim_design`, `csynth_design`, and
`cosim_design -rtl verilog -tool xsim -trace_level all`. The existing smoke
runner does not discover this top automatically.

### Verified results (2026-10-17)

- Native C++14 test: **PASS**, 1,741 logical ticks.
- Vitis HLS 2026.1: **PASS** C simulation, synthesis, and traced Verilog/XSim
  co-simulation of the same 1,741-tick scoreboard.
- Accounting across reset epochs: **1,460 accepted = 1,135 delivered + 324
  invalid-ID rejections + 1 explicitly forced-reset discard**. No pending
  responses at test end; no ordinary datapath drops or duplicates.
- Synthesis target: `xck26-sfvc784-2LV-c`, 10 ns clock. HLS estimates: 5,753
  LUTs, 1,563 FFs, no DSP/BRAM/URAM, estimated critical path 3.273 ns. These
  are HLS estimates, not post-route timing/resource measurements.
- This build reports transaction interval 1 and combinational transaction
  latency 0; co-simulation confirms these for this adapter/configuration.
  Integration must still respect its generated start/done/output strobes.
- Isolated artifacts are under `/tmp/modular_router_verify_05eeea8a/`, including
  `router/solution1/syn/report/`, `router/solution1/sim/report/`, and traced
  `router/solution1/sim/verilog/`. The sibling Tcl and log use the same base
  name. These are temporary, non-versioned artifacts.

## Integration still needed

- Add explicit build/CI/runner targets in a separately owned change.
- Connect a memory response producer and four CU sinks through an RTL wrapper
  that preserves this logical handshake contract; account for `ap_ctrl_hs`
  transaction latency, or embed the transition in a clocked integrated design.
- Provision external per-CU buffering if head-of-line blocking is unacceptable.
- Connect snapshot sequence/ack/shadow to the independent CSR service; this
  adapter is not an AXI4-Lite implementation or a verified physical CSR map.
- Coordinate reset/epoch handling with outstanding memory work and record
  `reset_discarded` in the controlling domain if forced flush is used.
- Full request arbiter/LSU/CU integration, timing closure, and board validation
  remain outside this standalone test.