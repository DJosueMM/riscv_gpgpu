# Modular unit smoke tests

## Scope

First executable foundation for the
[modular microarchitecture](../../../docs/hls/modular_microarchitecture.md).
The implementation starts in
[ready_valid.h](../../../hls/src/modular/ready_valid.h) and
[lsu.h](../../../hls/src/modular/lsu.h). Work and acceptance gates are tracked in
[the HLS backlog](../../../docs/hls/tasks.md).

Seven independently synthesized units (first three foundational primitives):

- `modular_stage_tick`: a one-entry elastic pipeline register, 64-bit payload.
- `modular_arbiter_tick`: four-source round-robin arbiter, one registered
  output, opaque 64-bit packets. Source 0 occupies the lowest 64 payload bits.
- `modular_lsu_tick`: a single-lane aligned 32-bit LW/SW request engine with
  retained command, one outstanding request, retained completion, tag checking,
  independent logical snapshot/reset service and 64-bit local counters.

Additional prototypes: `modular_core_tick` (serialized single-warp staged core),
`modular_csr_tick` (experimental generated CSR bank), `modular_router_tick`
(checked response router), and `modular_system_tick` (core/CSR composition).
See the core/router/system READMEs in this directory for exact limitations.

These are **not** a completed multiwarp pipelined core or new deployed IP.
The legacy datapath and CSR ABI are unchanged. `enable` stops admission but
allows accepted work to drain. Channel/arbiter reset discards their local queued
packet and clears state; it cannot cancel external memory transactions safely.
The LSU instead rejects a busy soft-reset, retaining accepted work until drained.
The channel/arbiter counters wrap at 32 bits; the LSU counters wrap at 64 bits.
Neither constitutes the proposed memory-mapped CSR bank.

## Run

From the repository root, use `bash scripts/run_modular_smoke.sh --native` for
fast C++ tests, `--rtl` for C simulation + HLS synthesis + Vivado XSim
co-simulation, or `--all` for both. The script sources the existing tool setup
in its own shell; `XILINX_HLS_INCLUDE` can override the native header location.
Requires CMake, a C++ compiler, GTest for legacy helper regressions, and the
Vitis/Vivado 2026.1 tools for RTL simulation. Coreutils `timeout` bounds the RTL
HLS run to 1800 seconds (override using `MODULAR_SMOKE_TIMEOUT`, in seconds).
Each standalone RTL suite has a separate 180-second watchdog controlled by
`MODULAR_RTL_TIMEOUT`. The shared RTL mode also runs twelve clock-level suites:
AXI-Lite bridge, opaque tick adapter, buffered system wrapper, AXI memory
adapter, [connected HLS/AXI system](../../rtl/modular_system_axi_README.md),
compiled sentinel, program store and
[loaded compiled sentinel](../../rtl/modular_loaded_sentinel_README.md),
host backend, host-loaded sentinel, reusable-shell sentinel and
[KV260-addressed sentinel](../../rtl/modular_kv260_sentinel_README.md).
The runner builds checked RV32I ELF/hex from C and records the generated HLS
source/RTL/port manifest only after successful HLS qualification. Standalone
connected runners reject stale artifacts. Compiler-artifact and manifest Python
tests also run in native mode. Native mode now additionally rebuilds the two
sentinel variants for the runtime/HLS integration, so it requires Clang/LLD
with RV32I support. The runtime mocks, both real-HLS runtime cases and their
read-only artifact fixtures bring native CTest to 15 entries. Offline board-
contract checker tests use captured fixtures only; no device access occurs.
Native CSR exhausts all IRQ mask/strobe combinations; `CSR_SMOKE_COSIM`
reduces combined IRQ masks/strobes only for RTL runtime, with explicit logging.

The standalone HLS entry point is [run_smoke.tcl](run_smoke.tcl). Each top has
its own reset project below the build output directory; no board build, place
and route, IP export, deployment or FPGA connection is involved.

## Testbench contract

[smoke_tb.cpp](smoke_tb.cpp) runs 420 bounded logical ticks with an independent
queue/priority scoreboard, deterministic pseudo-random stalls and a fixed seed:

- Registered latency: input cannot bypass into output within one logical tick.
- Payload/valid retained under output backpressure; no loss, duplication or
  reordering of accepted packets within a reset epoch.
- Source payload/valid held until acceptance; at most one source accepted/tick.
- Simultaneous output delivery and new input acceptance.
- Round-robin grant order and fairness with all four sources continuously ready.
- Empty inputs, admission disable, bounded final drain.
- Mid-run reset while output is blocked; local pending packet is discarded.
- Post-tick accepted/delivered/blocked counters checked every invocation,
  including the long downstream stall.

Wrappers use `ap_ctrl_hs`: **one C call is one logical transition, not a
guarantee of one physical RTL clock**. C/RTL cosimulation checks the actual
generated implementation against those calls. It does not validate an AXI
Stream boundary, a continuously clocked five-stage core, independent live CSR
access, async reset behavior or whole-system deadlock freedom. Those require
dedicated integration/clock-level testbenches as the modules are added.

The native runner also executes existing dispatch-slot and barrier-state helper
tests and legacy stream-arbiter tests. Those helpers are **not** synthesized by
this RTL smoke flow. The old full-executor/integration tests are outside this
suite; this is not a claim that the entire HLS regression compiles or passes.

### LSU request/response and debug contract

[memory_protocol.h](../../../hls/src/modular/memory_protocol.h) defines
experimental internal message version 1, not the deployed legacy ABI. Explicit
packed slices avoid dependence on C++ structure layout:

| Request bits (160 total) | Field |
|---|---|
| 31:0 / 63:32 | Byte address / store data |
| 79:64 / 95:80 | Transaction ID / epoch |
| 103:96 / 119:104 / 127:120 | CU / warp / lane identity |
| 128 / 132:129 / 134:133 | Write / byte enables / log2(size in bytes) |
| 159:135 | Reserved zero |

| Response/completion bits (128 total) | Field |
|---|---|
| 31:0 / 47:32 / 63:48 | Load data / transaction ID / epoch |
| 71:64 / 87:72 / 95:88 | CU / warp / lane identity |
| 99:96 / 127:100 | Fault / reserved zero |

The initial unit only accepts aligned words (`size_log2=2`, byte enables 15).
Other sizes, partial byte enables or nonzero request reserved bits complete
locally with `MEMORY_UNSUPPORTED`; misalignment completes with
`MEMORY_ALIGNMENT_ERROR`, without issuing external traffic. The memory backend
may return success or bus error. Invalid response status/reserved bits become
protocol faults. All five response identity fields must match.

`IDLE -> ISSUE -> WAIT -> COMPLETE -> IDLE` advances via accepted handshakes,
not blocking reads. Mismatched responses are consumed and counted, but the real
request remains pending. After its matching response arrives, the command
completes with protocol error; it must not retire a different request or start a
new one prematurely. Stores wait for acknowledgement and return no data. This
unit does not implement memory timeouts, warp lane sequencing, caches or AXI.

`enable=false` stops new commands only; accepted work continues. Soft-reset
acknowledges only in IDLE, clearing local state/counters/first-fault code.
While busy, it reports rejection and leaves the transaction running. A platform
recovery mechanism is still needed for permanently wedged external memory.

Snapshot requests are acknowledged independently of memory progress. The
512-bit shadow holds eight 64-bit words, lowest first: logical cycles,
accepted commands, accepted memory requests, matching responses, delivered
completions, WAIT ticks, mismatched responses and status. It captures state
**before** the current transition, remains stable until replaced, and echoes a
16-bit sequence. Simultaneous idle reset/snapshot captures cleared state.
These are invocation/tick counters, not yet physical-clock performance CSRs.

Status bits: 7:0 phase (0 idle, 1 issue, 2 wait, 3 complete); bit 8 outstanding;
15:12 sticky first-fault code; 31:16 transaction; 47:32 epoch; 55:48 lane;
63:56 CU. Bits 11:9 are reserved. Fault codes: 0 success, 1 bus, 2 protocol,
3 alignment, 4 unsupported. Full PC/address first-fault records remain a future
core/CSR integration task.

[lsu_smoke_tb.cpp](lsu_smoke_tb.cpp) performs 563 logical ticks using a separate
transaction/counter scoreboard. It checks request stalls, 48-tick intervals
without responses, completion stalls, load data, store ACK, all five identity
mismatches, local/bus/malformed-response faults, ignored unsolicited responses,
sticky first fault, idle-only reset and snapshots while busy. It checks every
shadow counter against accepted events. It does not assume eventual memory
progress outside this bounded test, or prove live software CSR access.

## Artifacts and waveforms

For each unit (`stage`, `arbiter` or `lsu`), generated output below
`build/modular_smoke/<unit>/solution1/` includes:

- `syn/verilog/`: generated DUT RTL.
- `syn/report/`: synthesis latency/area estimates, not routed timing results.
- `sim/report/`: C/RTL co-simulation PASS/FAIL and latency reports.
- `sim/verilog/modular_<unit>_tick.wdb`: XSim waveform database.
- `sim/verilog/`: generated RTL simulation testbench and simulator scripts.

Open the WDB with Vivado's waveform viewer. Examine `ap_start/ap_done` along
with inputs and output-valid strobes: C++ output references are transaction
outputs here, not a continuously readable debug bus. Wrapper `reset` or
`soft_reset` is an explicit test input, distinct from the tool-generated reset.
Runner logs are saved below `build/modular_smoke/logs/`.

## Validated result (2026-10-17)

- Native: 6/6 CTest suites PASS (three modular units and three legacy helpers).
- Vitis HLS/Vivado XSim 2026.1: all three unit csim/csynth/cosim PASS, 420
  invocations each for stage/arbiter and 563 for LSU, 10 ns requested clock.
  The initial two-unit run took approximately 64 seconds on this workstation.
- Known tool warnings: legacy project/solution Tcl API deprecation, power-on
  initialization of static state, variable-index payload selection QoR, and
  XSim compiler-environment warning. No RTL simulation error in the validated
  run. Explicit local reset is exercised; no timing closure claim is made.

Next gates: dispatch/control messages, reusable connected-tick harness, lane
sequencer and checked response router; generated CSR schema and the staged
core follow the dependencies in the backlog. Keep these focused smoke tests
as regressions while adding those modules.