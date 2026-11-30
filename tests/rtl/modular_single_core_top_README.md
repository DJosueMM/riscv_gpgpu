# Experimental host-neutral single-core physical top

[modular_single_core_top.v](../../fpga/rtl/modular_single_core_top.v) composes the
actual wiring in [modular_host_sentinel_tb.sv](modular_host_sentinel_tb.sv), without
its ROM initialization, testbench responder, clocks, tasks or hierarchical probes:

- AXI-Lite -> `modular_axil_bridge` -> `modular_host_backend`.
- Router system port -> `modular_system_adapter` -> actual generated
  `modular_system_tick` (instantiated inside the adapter, not a model).
- Router loader port -> `modular_program_store`; store fetch/instruction ports
  connect directly to the system adapter.
- System memory packets -> `modular_axi_memory` -> external AXI4 master ports.

All five children use the same `aclk` and internally conditioned active-low
reset. There are no external instruction/model ports, hex initialization,
hierarchical state references, clock gating, or board/vendor host dependencies.
Only this README and the new top are owned by this increment; no shared build,
manifest, constraints, runners or existing RTL are changed.

## Parameters

| Parameter | Type/default | Meaning |
|---|---|---|
| `PROGRAM_WORDS` | integer, `256` | Store capacity in 32-bit instruction words |
| `BASE_PC` | 32 bits, `0` | Absolute instruction-store base byte address |
| `MEMORY_BASE_ADDR` | 64 bits, `0` | Inclusive absolute data-memory lower bound |
| `MEMORY_LIMIT_ADDR` | 64 bits, `0x00000000ffffffff` | Inclusive upper bound |

Instruction capacity/alignment/overflow checks and memory-window checks are
inherited unchanged. Invalid memory bounds (reversed or above 32 bits) fail
closed, not by truncation. Addresses are not rebased. Program COMMIT publishes
a contiguous valid prefix starting at `BASE_PC`, with an entry within it.

## Complete physical port list

Directions are relative to the top. All unqualified signals are one bit.
Names and widths match the bridge and memory adapter exactly; AXI-Lite uses
full **32-bit byte addresses**, without aperture masking/truncation.

| Group | Inputs | Outputs |
|---|---|---|
| Clock/reset | `aclk`, `aresetn` | none |
| Host AW | `s_axi_awaddr[31:0]`, `s_axi_awprot[2:0]`, `s_axi_awvalid` | `s_axi_awready` |
| Host W | `s_axi_wdata[31:0]`, `s_axi_wstrb[3:0]`, `s_axi_wvalid` | `s_axi_wready` |
| Host B | `s_axi_bready` | `s_axi_bresp[1:0]`, `s_axi_bvalid` |
| Host AR | `s_axi_araddr[31:0]`, `s_axi_arprot[2:0]`, `s_axi_arvalid` | `s_axi_arready` |
| Host R | `s_axi_rready` | `s_axi_rdata[31:0]`, `s_axi_rresp[1:0]`, `s_axi_rvalid` |
| Memory AW | `m_axi_awready` | `m_axi_awid[0:0]`, `m_axi_awaddr[31:0]`, `m_axi_awlen[7:0]`, `m_axi_awsize[2:0]`, `m_axi_awburst[1:0]`, `m_axi_awlock`, `m_axi_awcache[3:0]`, `m_axi_awprot[2:0]`, `m_axi_awqos[3:0]`, `m_axi_awvalid` |
| Memory W | `m_axi_wready` | `m_axi_wdata[31:0]`, `m_axi_wstrb[3:0]`, `m_axi_wlast`, `m_axi_wvalid` |
| Memory B | `m_axi_bid[0:0]`, `m_axi_bresp[1:0]`, `m_axi_bvalid` | `m_axi_bready` |
| Memory AR | `m_axi_arready` | `m_axi_arid[0:0]`, `m_axi_araddr[31:0]`, `m_axi_arlen[7:0]`, `m_axi_arsize[2:0]`, `m_axi_arburst[1:0]`, `m_axi_arlock`, `m_axi_arcache[3:0]`, `m_axi_arprot[2:0]`, `m_axi_arqos[3:0]`, `m_axi_arvalid` |
| Memory R | `m_axi_rid[0:0]`, `m_axi_rdata[31:0]`, `m_axi_rresp[1:0]`, `m_axi_rlast`, `m_axi_rvalid` | `m_axi_rready` |
| Observation | none | `irq`, `irq_pending[3:0]`, `status[127:0]`, `protocol_fault`, `ticks[63:0]` |

`protocol_fault` is the OR of the system-adapter and memory-adapter protocol
faults. It is not an aggregate architectural/loader/bus error bit: ordinary
AXI errors become tagged core responses, and loader errors become host B errors.
`irq` is the masked level interrupt; `irq_pending` is the unmasked four-bit CSR
pending state. `status` is the adapter's committed post-transition core status,
not a combinational peek into HLS: running bit 0, halted bit 1, core fault bits
5:2, stage-valid bits 10:6, waiting-response bit 11, memory fault bits 19:16,
lane bits 31:24, PC bits 63:32, retired count bits 127:64; other bits reserved.
`ticks` counts successfully committed logical HLS invocations, including startup
and idle invocations, **not physical clocks or retired instructions**.

## Reset contract

`aresetn` asynchronously clears a two-register `ASYNC_REG` release synchronizer.
It shifts in ones on `aclk`; the shared child reset releases after two rising
edges. Children begin clocked operation on the following edge. Assertion
propagates asynchronously to handwritten child state; generated HLS `ap_rst`
is driven through the adapter and must be sampled on its clock. Keep the clock
running and hold reset long enough for generated HLS reset requirements.
The adapter then performs its explicit startup hard-reset invocation before
accepting system CSR requests. The host bridge can buffer a transaction earlier;
software must obey READY/VALID, not assume a fixed startup clock count.

This is **startup/drained reset only**, not cancellation or live recovery.
Drain host AW/W/B/AR/R, loader/fetch/instruction ownership, engine activity,
internal responses and external AXI AW/W/B/AR/R before assertion. Coordinate
with the external host/interconnect/slave reset policy so no old response can
return after release. In particular `status[0] == 0` is not by itself proof
that all endpoints have drained. No public all-drained/reset-ready pin exists.
Hard reset invalidates program metadata/valid bits but does not erase program
RAM contents; reload and COMMIT are required. Accepted drained CSR soft reset
retains the committed program image. No signal CDC is supplied: host, memory,
observation consumers and reset release must belong to this single domain or
be adapted externally.

## Why running-only busy is safe here

The top deliberately uses `engine_busy = status[0]` for both router and store,
not the bench's `status[0] || dut.fetch_owned`. Private adapter state is not a
physical interface and is never referenced.

1. An accepted START is applied in the **same logical invocation** as its CSR
   result; [single_core_system.h](../../hls/src/modular/single_core_system.h)
   exports **post-transition** status. The adapter captures each generated
   `ap_vld` separately, then commits status and CSR-response-valid on the same
   physical edge. Thus running is already set before START can be host-ACKed.
2. Before that commit, running can still be zero, and a speculative busy formula
   based only on running plus a fetch token would also be zero: START need not
   have emitted any fetch yet. Safety instead follows from the actual serialized
   router: it owns START through the system response, then through its host
   backend response. A later BEGIN/WRITE/COMMIT cannot bypass that transaction.
   Buffered AXI channels do not create a second router transaction. No separate
   shell START decoder or pending-START latch is required in this composition.
3. The store already implements the registered outstanding-fetch token: set on
   `fetch_req_valid && fetch_req_ready`, clear on
   `instruction_valid && instruction_ready`. Its public `instruction_valid`
   reflects that pending slot. All programming commands reject with SLVERR
   while the token is set, **including its consumption edge**; loader priority
   prevents accepting a new fetch on an accepted loader-command edge. Duplicating
   this token in the shell would not extend ownership through HLS consumption.
4. After the adapter accepts the instruction, it retains it until a later HLS
   invocation consumes it. Running remains asserted through that interval.
   The serialized core cannot halt or fault independently while waiting on IF:
   a fetch fault occurs only when the owned response is consumed; other faults
   and HALT occur in subsequent, nonoverlapped stages. A busy soft reset is
   rejected. Once a terminal post-transition status commits, the instruction
   ownership has already been consumed; a later idle soft reset does not cancel
   a pending fetch. Data-memory faults likewise follow response consumption.

This reasoning depends on the current serialized core, router ordering and
adapter commit semantics, not a general property of `status[0]`. Future fetch
prefetch/overlap, asynchronous faults, abort/debug controls, concurrent host
paths, or early START ACK require revisiting it and likely an explicit public
ownership/drain interface. An adapter protocol failure can freeze progress;
this wrapper does not invent cancellation or certify drain on that failure.

## Host use and limitations

The existing [host backend contract](modular_host_backend_README.md) is unchanged:
system CSR addresses below `0x100`; loader ID/status/entry/count at `0x100` through
`0x10c`; staged address/data/count at `0x110`, `0x114`, `0x118`; full-strobe
BEGIN/WRITE/COMMIT command at `0x11c`. Load through this aperture only. Program
entry metadata is **not** wired to START automatically: software must configure
system PC, enable/work mask and sequence-tagged START via the existing CSR ABI.
Starting without a committed image or outside it produces an instruction fault,
not an implicit image-valid START gate. Terminal launches require the existing
drained soft-reset/configuration procedure before reuse.

The AXI4 interface has 32-bit addresses/data and one-bit IDs (outgoing ID zero).
It issues only aligned single-beat 32-bit LW/SW, with independent AW/W and ACK
after B/R; no bursts, cache, atomics, coherence, address translation or timeout.
Missing RLAST drains until LAST; a nonresponding slave can stall indefinitely.
The core is the existing serialized four-lane single-warp experimental RV32I
subset, not full ISA/GPU functionality or the legacy production ABI.

Integration must include all five handwritten children and the **actual generated
system RTL dependency set**, with any generated HLS RAM assets handled by the
orchestrator as required. The shell supplies no ROM or replacement HLS model.
No synthesis, timing/utilization, new connected-top simulation, board deployment,
AXI-compliance qualification, constraints or build integration is claimed here.
The sentinel's earlier connected PASS qualifies its bench wiring, not this new
top's reset conditioning or a synthesized implementation. Main orchestration
owns subsequent simulation/elaboration/synthesis and deployment gates.