# Bounded modular AXI4-Lite bridge qualification

## Scope and port contract

Standalone synthesizable Verilog-2001 in
[fpga/rtl/modular_axil_bridge.v](../../fpga/rtl/modular_axil_bridge.v),
with no HLS, legacy CSR bank, or board integration. Single `aclk` domain;
`aresetn` asynchronously asserts active-low reset and must deassert synchronously
in integration. AXI4-Lite address/data widths are 32 bits, `WSTRB` is four bits.
`AWPROT`/`ARPROT` are accepted but not interpreted; this is not a security filter.

* AXI ports are `s_axi_{awaddr,awprot,awvalid,awready,wdata,wstrb,wvalid,wready,
  bresp,bvalid,bready,araddr,arprot,arvalid,arready,rdata,rresp,rvalid,rready}`.
* `backend_req_{valid,ready,write,address,data,strb}`: rising-edge ready/valid
  handshake; direction is bridge-to-backend except `ready`. Entire request stays
  stable until accepted. All 32 address bits, including bits 1:0, are preserved.
  No implicit base subtraction, alignment, word indexing, or mod-16 decode.
  Reads carry zero `data`/`strb`; writes carry the captured `WDATA`/`WSTRB` verbatim,
  including zero strobes (backend must acknowledge without a write side effect).
* `backend_rsp_{valid,ready,data,error}`: one response for **every** accepted
  request, including writes. Backend holds valid and payload until ready; no
  unsolicited, duplicate, reordered, or post-reset stale responses. `error[1:0]`
  is AXI encoded: `00` OKAY, `10` SLVERR, `11` DECERR; reserved `01` is mapped
  to SLVERR, never EXOKAY. Read data is forwarded even on errors; write response
  data is ignored. No local address/error policy is imposed by the bridge.
* Backend has at most one outstanding transaction, with registered SEND and
  WAIT states. A combinational/zero-latency response must persist until ready
  in WAIT; a pulse only on the request acceptance edge is **not** supported.
* Capacity is one write (one independent AW slot plus one independent W slot)
  and one read (one AR slot), **including their unconsumed B/R responses**.
  AW-before-W, W-before-AW, and simultaneous capture are legal. No same-edge
  retire/refill optimization. AXI master must hold valid/payload until handshake.
* Round-robin preference among complete write/read requests; incomplete writes
  cannot block reads. The selected source and request payload are registered
  before SEND and retained through WAIT, independent of subsequent arrivals.
  B/R response registers independently hold payload/valid under backpressure.
  A stalled B does not block reads; a stalled R does not block writes.
* Reset cancels all fragments, pending requests, outstanding backend ownership,
  and B/R responses. **System-level contract:** reset/flush master and backend
  together. An already executed write cannot be undone by the bridge. Resetting
  this bridge alone against a live backend is unsupported (no epoch/tag scheme).
  Channel READY and backend VALID/READY are low during reset; B/R VALID clear.
* No timeout: a permanently stalled backend/master can prevent completion.
  Bounded means finite storage, not a guaranteed service-time bound. Forward
  progress/fairness requires eventual backend response and master consumption.

## Test and invocation

[modular_axil_bridge_tb.sv](modular_axil_bridge_tb.sv) uses a full-address sparse
memory backend, separate AXI-handshake scoreboard/reference memory, fixed-seed
random request stalls and response delays, randomized B/R ready, and directed
long stalls. A 150000-clock watchdog calls `$fatal`. It compares captured
addresses/data/strobes against backend requests, checks request and response
stall stability, duplicate/loss/capacity accounting, and response routing/data.

Coverage includes all 16 strobe masks; AW/W orderings; offsets 0/4/8/12;
address bits 2..31 as distinct mapped words and bits 0..1 as misaligned errors;
strict invalid/high-address decode; all backend error encodings; simultaneous
read/write; arbitration source lock when the other source arrives during a
backend request stall; B/R stalls and independent opposite-channel progress;
both directions of stalled request-owner lock; reads during AW-only/W-only
incomplete writes; master VALID/payload stability through queue-capacity probes;
coordinated reset with AW-only, W-only, stalled SEND, write/read WAIT, and
simultaneously stalled B/R; recovery with minimum backend delay. Concurrent
same-address read/write ordering follows actual backend acceptance order, not
an assumed cross-channel ordering.

Run from repository root (keep environment setup in the **same shell**):

```bash
set +o pipefail
source scripts/setup-env.sh
set -o pipefail
mkdir -p build/modular_axil
timeout --signal=TERM --kill-after=5s 115s vivado -mode batch -notrace \
  -source tests/rtl/run_modular_axil.tcl \
  -log build/modular_axil/vivado.log -journal build/modular_axil/vivado.jou
```

The 115-second limit plus 5-second forced termination caps the Vivado command
at 120 seconds. A timeout/nonzero exit is a failure, not qualification.
[run_modular_axil.tcl](run_modular_axil.tcl) creates only the isolated generated
project under `build/modular_axil`, adds the two sources, launches XSim, logs all
signals, and executes `run all`. It deletes the old marker before launch and
requires both `test_pass == 1` in the simulator and the exact freshly generated
`MODULAR_AXIL_PASS` file; caught Tcl errors exit 1. This avoids mistaking a
normal Tcl return after `$fatal` or an old transcript for success. Waveforms
remain available after `close_sim`.

## Results and limits

Verified 2026-10-17 with Vivado/XSim **2026.1**, process exit **0** and both
`MODULAR_AXIL_PASS` and `MODULAR_AXIL_TCL_PASS`. The final run completed at
**69940 ns** (6994 clocks), within the 120-second command cap (approximately
8 seconds of Vivado wall time). Counters: **195 B retirements, 252 R retirements,
451 backend requests, 7 reset epochs; 469 backend-request stall cycles,
246 B stall cycles, 296 R stall cycles**. Four accepted backend transactions
were intentionally canceled by coordinated reset; they are not lost responses.
Per-epoch request/retirement accounting is asserted whenever the test drains.
No compile/elaboration errors or test assertions occurred. XSim emitted an
environment warning concerning `LIBRARY_PATH`; compilation and simulation
completed successfully despite that warning.

No independent native RTL simulation was run: Icarus (`iverilog`/`vvp`),
Verilator, and Yosys were not present on PATH. This is behavioral qualification,
not synthesis, timing closure, formal proof, HLS integration, hardware operation,
or proof of the legacy mod-16 defect's root cause. In particular it does not
qualify a future HLS adapter or a deployed AXI interconnect.

Generated artifacts are under `build/modular_axil`: Vivado log/journal and
`project/modular_axil.sim/sim_1/behav/xsim/` containing the XSim transcript,
compilation/elaboration logs, WDB, and fresh PASS marker on success.

Final-run artifacts:

* [Vivado log](../../build/modular_axil/vivado.log)
* [Vivado journal](../../build/modular_axil/vivado.jou)
* [XSim transcript](../../build/modular_axil/project/modular_axil.sim/sim_1/behav/xsim/simulate.log)
* [Elaboration log](../../build/modular_axil/project/modular_axil.sim/sim_1/behav/xsim/elaborate.log)
* [Waveform database](../../build/modular_axil/project/modular_axil.sim/sim_1/behav/xsim/modular_axil_bridge_tb_behav.wdb)
* [Fresh PASS marker](../../build/modular_axil/project/modular_axil.sim/sim_1/behav/xsim/modular_axil.PASS)

## Source integration still required

Add the Verilog source to the eventual design fileset; bind the AXI slave to a
32-bit AXI4-Lite interconnect with the intended address aperture/base translation;
provide clock/reset constraints and synchronized reset release. Implement a
CSR req/rsp backend that decodes the **full address** and supplies error/byte
strobe semantics and one held response per request. An HLS block requires an
explicit adapter matching its generated port/handshake contract, not a direct
connection assumed from C++ source. Verify reset flushing and backend liveness,
run synthesis/STA and integrated protocol/CSR tests, then board qualification
before deployment. Shared runners, tasks, CMake, and legacy sources are untouched.