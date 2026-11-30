# Bounded experimental single-core SYSTEM

Composition: [single_core_system.h](../../../hls/src/modular/single_core_system.h)
calls the actual `CoreState<4>` / `coreTick` from
[rv_core.h](../../../hls/src/modular/rv_core.h) and `CsrBank` / `csrTick` from
[csr_bank.h](../../../hls/src/modular/csr_bank.h). No legacy source, shared
runner, CSR generator, build configuration or deployed design is changed.

## Top and invocation contract

Declaration: [system_smoke_top.h](system_smoke_top.h); implementation:
[system_smoke_top.cpp](system_smoke_top.cpp); test:
[system_smoke_tb.cpp](system_smoke_tb.cpp).

`modular_system_tick` inputs, in order:

* `bool hard_reset, csr_valid, csr_write`
* `ap_uint<32> csr_address, csr_data`; `ap_uint<4> csr_strobes`
* `bool instruction_valid`; `ap_uint<32> instruction`; `bool instruction_fault`
* `bool memory_ready, response_valid`; `ResponseBits response`

Outputs (references), in order:

* `ap_uint<35> csr_response`
* `bool fetch_valid`; `ap_uint<32> fetch_address`
* `bool memory_valid`; `RequestBits memory_request`; `bool response_ready`
* `bool irq`; `ap_uint<4> irq_pending`; `ap_uint<128> status`

One call is one logical tick, using `ap_ctrl_hs`. Hold input arguments for the
invocation; qualify outputs with completion. This is **not** a live-clocked
production interface, an AXI-Lite slave, a one-physical-cycle processor, or an
autonomous system. Calls must continue to advance execution and service CSR
requests. No internal memory, streams, unbounded loops or blocking waits.

Precise ordering per call:

1. Explicit `hard_reset` dominates everything, clears state/outputs and epoch,
   and suppresses CSR response. It may abort work: use only at a system-wide
   drained/reset boundary, including instruction/memory responders. Do not
   assume the generated IP's physical reset implements this transaction.
2. CSR reads, command validation and counter snapshot sample **old** core state.
   Bank changes commit, and accepted START/SOFTRESET reach `coreTick` in the
   **same call** (no delayed/lost START pulse).
3. Instruction/request/response handshakes describe **old** core state and the
   current call's inputs. Fetch is byte addressed. Supply a word only for the
   currently advertised address; no tagged/outstanding instruction responses.
   Memory uses the existing explicit 160-bit `RequestBits` / 128-bit
   `ResponseBits` encoding, not C++ struct layout. CU/warp are fixed zero.
4. Commit the next core. Export **next** `coreStatus` and post-update IRQ.
   Thus a CSR STATUS read on a HALT retirement tick returns old busy, while
   exported status already says halted. This difference is intentional.
5. Running-to-halted raises DONE; running-to-fault raises FAULT, once per
   transition. Pending events are sticky, W1C, masked into `irq`; newly raised
   events dominate simultaneous clears. CSR pending reads return old pending.

Status is exactly `coreStatus`: busy[0], halted[1], core fault[5:2], occupied
stages[10:6], waiting response[11], memory fault[19:16], lane[31:24], PC[63:32],
retired instructions[127:64]. HALT retires; instruction count is per warp,
not per lane. Fault is not halted. There is no separate completion pulse:
DONE pending is the completion notification.

## CSR integration and deliberately restricted controls

Uses existing [csr_offsets.h](../../../hls/src/modular/csr_offsets.h) offsets,
response valid[34], error[33:32], data[31:0], exact 32-bit address decoding,
strobes, sequence ACK and IRQ rules. See the
[bank contract](../../../docs/hls/modular_csr_map.md).

* Write ENABLE=1, PC_LO=aligned 32-bit byte PC, PC_HI=0, WORK=nonzero mask
  confined to bits 3:0. START needs enabled, idle, not halted, and no terminal
  state since last softreset. Invalid high pointer, alignment or mask rejects
  START, never truncates it. Idle configuration writes remain bank-compatible;
  invalid configurations may be stored but cannot launch.
* START uses a fresh nonzero command sequence in [31:16], opcode 1 in [7:0],
  reserved [15:8]=0 and all strobes. A successful command ACK means launched,
  **not** execution complete. Busy is committed immediately.
* HALT (2), RESUME (3), STEP (4) are unsupported by this core and **always
  rejected** by the backend before pulse emission, never ACKed as no-ops.
  CAPS reads 0x0f: sequence ACK, snapshot64, WSTRB, IRQ W1C; standalone debug
  pulse capability bit 4 is cleared. No generated ABI header is changed.
* SOFTRESET (5) is accepted only when idle. It reaches the core's soft reset
  input and clears core registers/counters/halt/fault plus bank enable/config/
  snapshots/IRQ, retaining the bank's successful reset ACK. After HALT or fault,
  reset then re-enable/reconfigure before START. Busy reset rejects and does
  not cancel accepted memory traffic.
* SNAPSHOT (6) samples the old 64-bit retired count via the existing bank,
  including during fetch/request/response stalls. Read SNAP_LO/HI/SEQ; reads
  never relatch and the value stays stable until snapshot/reset.
* Each accepted launch increments a 16-bit epoch outside core/CSR soft reset.
  Epoch begins at 1; softreset preserves it while clearing core transaction
  counters. START rejects at epoch 65535 rather than wrap and alias old work.
  Hard reset restarts epochs only at a drained external reset boundary.
* An old-epoch memory response cannot complete a new request: existing core
  consumes/counts the mismatch, waits for the correct response, then faults
  conservatively with CORE_PROTOCOL. This is detection/draining, not retry.

## Building and coverage

Native compile: g++ C++14, `-O2 -Wno-unknown-pragmas`, include the vendor
directory containing ap_int.h, hls/src and tests/hls/modular; compile the two
system smoke translation units. No additional link libraries were needed with
the installed Vitis 2026.1 headers. **No feature-selection macros
are required** (do not define `__SYNTHESIS__` for native tests). Run with a
20-second process timeout. No changes to shared CMake/runner are needed.

For optional isolated HLS, create a temporary project under /tmp, top
`modular_system_tick`, add the wrapper and TB with the same include paths and
`-std=c++14`, part `xck26-sfvc784-2LV-c`, 10 ns clock, then run `csim_design`,
`csynth_design`, `cosim_design -rtl verilog -tool xsim -trace_level all` with an
overall 180-second timeout. Reports/waves belong in that temporary project,
not shared build directories. Synthesis/cosim success must be reported
separately from native success; a timeout is not an RTL pass.

The independently bounded test memory is one word and one outstanding request,
with a fixed four-word raw ROM: LUI x1,1; ADDI x2,x1,0x123; SW x2,0(x1); HALT
(0x302b). All four lanes write **0x00001123 to byte address 0x00001000**.
Checks include exactly four stores/ACKs and four retired instructions, twenty
request-backpressure ticks plus at least twenty response-delay ticks per lane,
snapshot readback and IRQ during WAIT, sticky snapshot across progress, DONE
once, reset/reconfigure/relaunch with distinct epochs, backend rejection,
busy reset/config rejection, bad high PC/alignment/masks/sequences/strobes,
bus/illegal/fetch faults and previous-epoch response draining. Direct state
boundary tests cover epoch exhaustion, 64-bit counter carry, old/next reads,
and terminal-event-over-W1C priority; these supplement, not replace, top tests.

### Qualification observed 2026-10-17

* Native g++ C++14, `-O2 -Wno-unknown-pragmas`, vendor include directory
  /mnt/vivado/2026.1/Vitis/include plus the two project include directories:
  **PASS, 2,280 checks / 608 logical ticks**, run under a 20-second timeout.
* Vitis HLS 2026.1 isolated project at /tmp/riscv_system_smoke_05eeea8a:
  **C simulation PASS, synthesis PASS, Verilog/XSim co-simulation PASS**;
  about 52 seconds total under the 180-second overall limit. Top-level RTL
  co-simulation replayed 608 calls. Direct boundary tests remain C++ checks.
* HLS estimates for the stated part/10 ns target: 7.083 ns estimated clock,
  6,734 FF, 12,059 LUT, four BRAM18, no DSP/URAM; synthesis latency range
  64–349 clocks. Measured co-simulation call latency 64–325 clocks, interval
  65–326 clocks. These are **not** place-and-route or timing-closure results.
* Reports are under hls_project/solution1/{syn,sim}/report in the temporary
  project; trace is sim/verilog/modular_system_tick.wdb (28,466,995 bytes).
  The invocation log and Tcl recipe are in the temporary project parent.
* Warnings include power-on-initialized state (use explicit reset calls),
  inherited variable-index core/CSR QoR warnings, deprecated batch-project
  commands, and XSim compiler-environment warnings. None were errors.

Limitations: inherits the existing experimental serialized RV32I subset;
no overlapping instructions, traps, divergence/reconvergence support, memory
cache/arbiter/router, instruction tags, timeout recovery, host bus or CDC.
An absent correct memory response can stall indefinitely **across bounded
calls**; an invocation itself does not wait. All lanes in this sentinel have
identical values/addresses; distinct-lane data/ISA correctness is not claimed.
Native/HLS tests are not implementation timing closure, FPGA verification,
deployment readiness, legacy equivalence or a production integration claim.