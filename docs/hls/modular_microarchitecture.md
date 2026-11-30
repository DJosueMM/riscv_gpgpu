# Modular HLS microarchitecture

Status: **proposed implementation target**, not implemented hardware.
This document records the modularity requirements requested on 2026-10-17.
The existing executor and bitstream remain the baseline during migration.

Implementation progress: explicit-state elastic-register, round-robin-arbiter
and single-lane nonblocking LSU units now have native smoke tests and independent
Vivado XSim C/RTL co-simulation. The LSU has tagged internal memory messages
and per-transition snapshot/reset service. See the
[unit smoke suite](../../tests/hls/modular/README.md) for measured coverage,
commands and limitations. This does not yet implement the core, CSR schema,
or full memory arbiter/response router described below.
The complete dependency/test backlog is tracked in [tasks.md](tasks.md).

## 1. Objective and evidence boundary

Build an explicitly staged, in-order RV32 SIMT core per compute unit (CU),
with independently verifiable scheduler, memory arbitration, memory subsystem
and host control. HLS schedules operations *inside* the specified modules;
it must not invent the architectural stage boundaries or interface contracts.

Current implementation:

- [compute_pipeline.cpp](../../hls/src/compute_unit/compute_pipeline.cpp)
  executes complete instructions in a nested loop. It is not a five-stage CPU.
- [gpgpu_top.cpp](../../hls/src/scheduler/gpgpu_top.cpp) already separates
  several DATAFLOW processes, but packages loading, scheduling and execution
  together in the scheduler IP. C++ function separation alone is not proof of
  independently controlled or observable hardware.
- [axi_interface.md](../architecture/axi_interface.md) describes a provisional
  logical CSR map, not the verified generated physical interface.
- [Round 13 hardware report](../verification/kria_results_round13.md): the
  sentinel still times out. Removing lane-loop auto-pipelining did not fix it.

Successful no-memory kernels localize the failure to execution involving the
store path, but do not establish the exact blocking handshake. Debug flags
published after a blocking call returns cannot locate a hang within that call.
Likewise, an arbiter marker published after a potentially blocking forward
cannot prove the arbiter never accepted a request. Inspect generated RTL and
accepted-transfer events before drawing either conclusion.

## 2. Module boundaries

```mermaid
flowchart TB
    Host[Host AXI bridge] --> CSR[CSR and debug endpoint]
    CSR <--> Control[Command and snapshot router]
    Control <--> Scheduler[Global scheduler and barrier controller]
    Loader[Program and context loader] --> Core[RV32 SIMT core x N]
    Scheduler <--> Core
    Control <--> Core
    Core <--> Arb[Memory request arbiter and response router]
    Control <--> Arb
    Arb <--> Memory[Memory subsystem]
    Control <--> Memory
    Loader --> AXI[AXI4 memory adapter]
    Memory --> AXI
    AXI --> DDR[Host-accessible memory]
```

| Module | Owns | Must not own |
|---|---|---|
| Host CSR endpoint | Versioned register decode, command admission, snapshots, IRQ | Core execution or waiting for memory completion |
| Loader | Program/context transfers, validated launch configuration | Scheduler policy or live core register writes |
| Scheduler | Warp allocation, ready/stalled/done states, barrier generations | Architectural registers or instruction execution |
| RV32 SIMT core | Pipeline, per-warp PC/mask/registers, scoreboard, LSU | Host physical addresses or global scheduling policy |
| Memory arbiter | Fair accepted-request selection and response routing | Instruction decode, host CSR state |
| Memory subsystem | Scratchpad, cache policy and memory completion | Warp lifecycle |
| AXI adapter | Address translation, bursts, bus errors, outstanding AXI IDs | ISA semantics |

Each module needs a bounded `tick(inputs, state) -> (outputs, next_state)`
transition model and a synthesizable wrapper. Persistent wrappers may poll
streams, but may not call an unbounded instruction executor or block their
command/debug service loop waiting for data-plane completion.

The core wrapper contains IF, ID, EX, MEM and WB logic and explicit pipeline
registers. Initially these are architectural stages within one core IP, not
five independently packaged AXI IPs. Keep core/scheduler/arbiter/memory
wrappers independently synthesizable; a thin integration top connects them.
Use explicit hierarchy directives and audit generated modules/ports: directory
names, helper functions and `PIPELINE II=1` alone are not structural evidence.

## 3. Core pipeline contract

Every interstage register has `valid` and payload. Payload includes byte PC,
instruction, warp/slot ID, active mask, sequence ID and exception metadata.
Later stages add operands, decoded control, result and memory transaction ID.

| Stage | Responsibility | Explicit state |
|---|---|---|
| IF | Fetch at the selected warp's byte PC | Outstanding fetch and IF/ID |
| ID | Decode, validate ISA, read operands, check hazards | ID/EX and scoreboard |
| EX | ALU, branch target/condition, effective address | EX/MEM and redirect |
| MEM | Issue/collect lane memory transactions without blocking control | MEM/WB, lane cursor, pending request/response |
| WB | Commit once, write registers, retire or report precise fault | Retirement state and completion event |

Rules:

1. Compute all `next_state` from the same previous-cycle state; never advance
   a token through several stages through sequential C++ assignments in one tick.
2. Transfer only on `valid && ready`. Under backpressure, retain payload and
   validity unchanged. Explicitly document FIFO/skid capacity and latency.
3. The first implementation uses conservative scoreboard stalls, no forwarding,
   and at most one in-flight instruction per warp. Different ready warps may
   occupy different stages. This is a real staged baseline, not a promise of
   one retired instruction per clock. Forwarding and additional same-warp
   overlap require separate verification gates.
4. MEM may stall for arbitrary time without stopping CSR/debug service. Use
   explicit `ISSUE`, `WAIT_RESPONSE`, `NEXT_LANE`, `COMPLETE`, `FAULT` states;
   nonblocking stream operations retain pending payload on unsuccessful transfer.
5. Start with one outstanding memory request per CU, enforced by state and
   assertions, not assumed from loop scheduling. Do not issue the next until
   completion of the previous request. Increasing this limit is a later change.
6. WB retires an instruction once, only after its active lanes complete. Store
   retirement requires the specified completion acknowledgement, not just enqueue.
7. Initially resolve control flow with the issuing warp blocked until retirement;
   no speculative stores. Any later speculative fetch requires explicit flush
   and epoch handling. Barrier arrival and HALT occur at retirement after older
   memory operations complete. Store side effects already acknowledged cannot
   be rolled back when a later lane faults; document this partial-effect case.
8. `x0` reads zero and discards writes. Byte PCs and byte branch offsets must not
   be confused with the legacy executor's program-array index/resume convention.

### ISA is a separate, explicit contract

Do not silently equate the current Virtual-ISA executor with RV32I compliance.
Maintain an instruction support table, including branch/jump, load/store widths,
alignment faults, illegal instructions, SIMT custom operations and precise
retirement semantics. Unsupported instructions fault, never silently succeed.
The initial ISA subset must be advertised; no RV32I/M/F compliance claim until
the corresponding tests pass. Keep the SystemC functional model for supported
operation semantics, but use architectural instruction traces/reference tests
for real RISC-V behavior missing from that model. The compiler target must
match the implemented subset; custom SIMT launch conventions must not silently
initialize standard ABI registers as though they were arbitrary lane IDs.

## 4. Connections and transport contracts

Use typed internal messages and one producer/one consumer per channel. Keep
explicit ready/valid semantics in the transition model. `hls::stream` is a
wrapper transport, not permission to suspend the complete core on `read()`.
Document each FIFO's depth, reset contents, permitted outstanding count and
independent consumer. No unbounded queues in the verification model.

Required channels:

- `launch/config`, `dispatch`, `completion`, `barrier_arrival/release`;
- `program/context_load`, accepted only when the destination context is idle;
- `mem_request`, `mem_response`;
- independent `control_command`, `control_ack`, `snapshot_request/response`.

Memory payloads carry `{epoch, transaction_id, cu_id, warp_id, lane_id,
operation, address, size, byte_enable, data}` as applicable. Responses echo
routing/transaction identity and carry completion/error status. Specify widths
and packed bit positions explicitly at IP boundaries; do not expose a compiler-
dependent C++ struct layout as the external wire ABI. Every accepted request,
including a store, receives exactly one success/error response. Route responses
by checked identity; modulo arithmetic must not turn an invalid CU into another
CU. An arbiter must retain a selected request when its output is stalled and
must service response routing even when request forwarding is backpressured.
Test round-robin fairness conditional on downstream progress; never promise a
finite memory latency without an explicit timeout policy.

## 5. Host-neutral AXI shell

The accelerator boundary exposes:

- `s_axi_csr`: AXI4-Lite slave, 32-bit little-endian data, explicit `WSTRB`,
  independently accepted AW/W channels and correct response backpressure;
- `m_axi_memory`: AXI4 master for bulk data, configurable widths/outstanding
  limits, with checked conversion from the core's byte addresses;
- `irq`: level interrupt, asserted while an enabled sticky cause is pending;
- explicit clock/reset ports and a documented single-clock initial contract.

Kria PS, PCIe-to-AXI and other hosts attach through platform adapters. This does
not imply native PCIe, automatic coherency, or arbitrary host virtual-address
support. The adapter owns address windows/IOMMU mapping, cache maintenance,
buffer lifetime and any CDC/reset bridges. Expose address-width capabilities;
reject unrepresentable addresses rather than truncating them. Define an explicit
device-relative-to-AXI translation window; remove Kria physical constants from
the core. AXI errors must become attributable architectural/system faults.

Use a stable shell to isolate the software ABI from HLS autogenerated argument
register layouts. A small verified RTL CSR bridge is acceptable where necessary;
do not claim raw C++ reference outputs are continuously observable registers.
Prove update timing from generated RTL and simulation. The existing Kria
mod-16 register workaround is evidence requiring bridge-level regression,
not an architectural AXI requirement for future hosts.

## 6. CSR discovery and debug/control

Create one machine-readable register schema generating software constants,
hardware decode definitions and documentation. Assign a new discovered ABI
version; do not repurpose V1/V2 offsets in place. The following describes
required banks, **not new implemented offsets**:

| Bank | Required contents |
|---|---|
| Discovery | ID, ABI version, build ID, capabilities, CU count, address width, bank directory |
| Global | Launch configuration, command admission/result, live state, IRQ mask and W1C causes |
| Scheduler | Ready/running/barrier masks and counts, last dispatch/completion, barrier generation |
| Each core | Per-stage valid/PC/warp/sequence, stall reason, pending transaction/lane, first fault |
| Arbiter | Last grant, pending mask, accepted request/response counts, blocked direction |
| Memory/AXI | Cache/memory state, pending address/ID, AXI response errors and latency |

Configuration is latched by an acknowledged launch command. Writes while busy
either affect explicitly live controls or return a documented rejection; they
must not be silently ignored. Commands use sequence IDs and return acknowledgements
so retries cannot cause duplicate launches. Reset/stop/snapshot remain serviceable
when execution has stopped making progress.

Control semantics:

- `QUIESCE`: stop new dispatch/issue, finish accepted work, then acknowledge.
- `HALT`: drain the selected core to a retirement boundary; it may remain
  `HALTING` if external memory does not respond. Snapshot remains available.
- `STEP`: admit one selected-warp instruction with an empty/drained pipeline,
  run it to retirement/fault, then halt. A memory wait is visible, not bypassed.
- `RESUME`: leave halted state without replaying a retired instruction.
- `SOFT_RESET`: quiesce/drain and reset local execution state only when safe.
  A wedged AXI slave may require platform-level recovery; do not discard active
  bus transactions or imply that epoch tags alone cancel outstanding AXI writes.
- `SNAPSHOT`: each module copies live debug/counters to a shadow bank in its
  service loop, independently of execution completion, and returns sequence and
  local cycle. Global completion requires all replies; expose a pending mask if
  a module fails to reply. Cross-module snapshots are not same-cycle snapshots
  unless a dedicated synchronized capture signal is implemented and verified.

Use latched 64-bit counters with stable LO/HI snapshot reads, explicit overflow
(initially modulo 2^64), enable and clear semantics. Clearing a snapshot must
not clear live state; live counter clear is an acknowledged control command.
Count warp instructions and active-lane instructions separately to avoid
misleading IPC comparisons. Define accepted transfer as `valid && ready` (or
successful nonblocking stream transfer), never an attempted call.

Minimum counters: core active cycles, retired warp/lane instructions, dependency
and per-stage stall cycles, memory requests/responses, memory-wait cycles;
scheduler dispatches/completions/barrier waits; arbiter per-CU grants, blocked
request/response cycles; memory cache hits/misses and AXI accepted/completed/error
transactions. Stall categories may overlap; document priority if reporting a
single exclusive reason. Counter mismatches should expose pending transactions.

First-fault capture records module, epoch, PC/warp/lane, instruction, address,
transaction ID, error and cycle until explicit acknowledgement. Optional bounded
trace must drop/count overflow, not stall the datapath. Snapshot servicing must
also not depend on a full trace/debug output queue being drained.

## 7. Implementation order and acceptance gates

Keep the legacy design selectable and its existing ABI unchanged. No claim of
completion follows from synthesis alone. Do not start a full board build until
the corresponding module and integration gates pass.

| Step | Deliverable | Required evidence before advancing |
|---|---|---|
| 0 | This contract; reconciled current test/API inventory | Separate proposed features from measured hardware behavior |
| 1 | Message types, CSR schema, bounded tick harness | Layout/ABI tests, backpressure/reset tests, current tests compile |
| 2 | One core with explicit stages, scoreboard and nonblocking LSU | ALU dependency, x0, branch/barrier/HALT, load/store, faults and long stalls |
| 3 | Scheduler and arbiter transition modules | Dispatch/retire accounting, fairness, routing errors, independent response progress |
| 4 | CSR shell, control and snapshot wiring | Live debug during a never-returning memory transaction; reset safety; MMIO strobes and all address bits |
| 5 | One-core integrated HLS export and RTL simulation | Verify actual hierarchy/ports, finite FIFOs, randomized AXI backpressure and accepted-transfer traces |
| 6 | One-core Kria run, then N-core integration | Sentinel writes correct value and completes; repeated launches, faults, snapshot and recovery |

The tick harness must stop after a bounded cycle budget and dump pipeline,
queue occupancy and outstanding IDs. Tests should include independent request
and response stalls and snapshot/control during those stalls. Use RTL simulation
or cosimulation for HLS handshake/startup behavior; an untimed C simulation is
not proof against hardware deadlock. Existing tests with stale function
signatures must be repaired, not counted as passing coverage.

For each hardware result record source/build hashes, ABI/schema version,
configuration, generated interface metadata, timing and test output. A hierarchy
check must confirm one intended core instance per CU plus separate scheduler,
arbiter and memory modules; synthesis may share arithmetic only inside boundaries
explicitly permitted by the architecture. Performance optimization comes after
functional and observability gates, with measured stall/latency counters.