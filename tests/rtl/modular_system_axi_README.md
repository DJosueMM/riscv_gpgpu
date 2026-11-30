# Generated HLS system through the AXI memory adapter

Experimental integration qualification, included in the shared smoke runner.
The original system-adapter test, production board design and HLS sources
are unchanged by this integration test.

## Connected path

Host AXI4-Lite stimulus -> `modular_axil_bridge` -> `modular_system_adapter`
-> actual generated `modular_system_tick` HLS RTL. The system adapter's
160-bit request / 128-bit response ports connect to `modular_axi_memory`
-> a behavioral 32-bit, single-beat AXI4 slave with retained word storage.
Instruction fetch still uses a separate finite behavioral instruction ROM.
All endpoints share one physical clock and startup reset; there is no CDC.

Sources:

- [modular_system_axi_tb.sv](modular_system_axi_tb.sv)
- [run_modular_system_axi.tcl](run_modular_system_axi.tcl)
- [modular_system_adapter.v](../../fpga/rtl/modular_system_adapter.v)
- [modular_axil_bridge.v](../../fpga/rtl/modular_axil_bridge.v)
- [modular_axi_memory.v](../../fpga/rtl/modular_axi_memory.v)
- [original sibling test](modular_system_adapter_tb.sv)

The runner reads **all generated Verilog** from
`build/modular_smoke/system/solution1/syn/verilog/`, checks for the actual
`modular_system_tick` top, and stages generated RAM initialization `.dat`
assets in the simulator directory before launching. No behavioral HLS stub,
regenerated HLS sources, board design, or shared runner modifications are used.

## Directed checks

Two launches run the same six instructions, with four active lanes:

1. LUI x1,1.
2. ADDI x2,x1,0x123.
3. SW x2,0(x1): four writes of 0x1123 to absolute address 0x1000.
4. LW x3,0(x1): four reads from retained memory.
5. SW x3,4(x1): four writes of loaded data to absolute address 0x1004.
6. Custom HALT.

The finite slave contains only words 0x1000 and 0x1004, initially 0xdeadbeef.
The adapter aperture is exactly 0x1000..0x1007 inclusive. AW and W have
independent acceptance delays, alternating which arrives first. They are
captured into separate slots; memory is updated on a subsequent edge only
after **both** captures. The B response is delayed 37 clocks after that
commit and suppressed by `hold_memory` until the control checks finish.
The hold never suppresses internal request acceptance, AW, W, or the write
itself. AR acceptance stalls seven clocks and R is delayed 19 clocks, with
read data taken from retained storage, not a constant success responder.

After the first pending store of **each launch**, the test waits for the
actual write commit and LSU waiting status, then verifies:

- AW and W accepted, word0 updated, but no B or internal store ACK.
- Busy status remains readable through the AXI4-Lite control path.
- SNAPSHOT completes with the requested sequence (2 then 6), exactly two
  retired instructions, and zero high counter word: the store has not retired.
- Busy SOFTRESET returns SLVERR without losing or resetting the pending write.
- Releasing only the B hold allows all remaining memory traffic and HALT.

The independent internal160 handshake monitor checks every accepted request:
address, write/data, size=2, byte enables=15, reserved=0, CU=warp=0,
lane=0..3, transaction=0..11, and epoch=1 then 2. Every consumed response
must match the original complete tag, zero fault/reserved bits, and the
expected load/store data. External B/R handshakes must precede any internal
response. There can be only one outstanding internal transaction.

Other checks include high AXI4-Lite read **and write** address rejection
(DECERR, no low-address ENABLE alias), capabilities, terminal status with
six retired instructions, DONE interrupt, IRQ W1C, drained soft reset,
transaction restart with a new epoch, and fully drained endpoints at finish.

Physical-clock VALID/payload stability assertions cover internal memory
request/response, fetch/instruction, backend CSR response, AXI memory
AW/W/AR/B/R, and AXI4-Lite B/R. The memory slave holds response VALID/data
until handshake; its BID/BRESP/RID/RRESP/RLAST are fixed successful constants.
A global 500,000-clock watchdog bounds all waits (10 ns clock).

## Results

Vivado 2026.1 behavioral XSim, 2026-10-17, actual existing generated HLS RTL:

| Evidence | Launch 1 | Launch 2 | Total |
| --- | ---: | ---: | ---: |
| Instructions fetched | 6 | 6 | 12 |
| Internal requests accepted | 12 | 12 | 24 |
| Internal responses consumed | 12 | 12 | 24 |
| AXI AR / R each | 4 | 4 | 8 |
| AXI AW / W / B each | 8 | 8 | 16 |
| Committed memory writes | 8 | 8 | 16 |
| First-store held-ACK snapshot / busy-reset checks | 1 | 1 | 2 |
| Epoch observed on all request/response tags | 1 | 2 | distinct |

Final word1 = **0x00001123**. AW-before-W: 8; W-before-AW: 8.
Observed stall clocks: AW=80, W=80, AR=56.
Completion: 58,437 physical clock cycles, 219 completed logical HLS ticks.
Each launch also verifies its own cumulative conservation counts before reset.

## Reproduce and evidence

From the repository root, with generated HLS RTL already available:

```bash
mkdir -p build/modular_system_axi
set +o pipefail
source scripts/setup-env.sh > build/modular_system_axi/environment.log 2>&1
set -o pipefail
vivado -mode batch -nojournal -nolog \
  -source tests/rtl/run_modular_system_axi.tcl \
  > build/modular_system_axi/vivado.log 2>&1
```

Source the environment in the **same shell** as Vivado; its optional tool
discovery pipelines require the temporary pipefail workaround above.

Generated evidence lives only under the ignored `build/modular_system_axi/`:

- `vivado.log` and `environment.log`.
- `project/modular_system_axi.sim/sim_1/behav/xsim/`: compile/elaboration
  logs, `simulate.log`, `modular_system_axi_tb_behav.wdb`, staged RAM data,
  and `modular_system_axi.PASS`.

The Tcl removes the previous PASS marker before simulation, starts at 0 ns,
logs the testbench and all three shell instances, then runs to completion.
Success requires both `test_pass == 1` and a **fresh exact-content**
`MODULAR_SYSTEM_AXI_PASS` marker; Tcl exceptions exit nonzero. Expected log
markers: two `MODULAR_SYSTEM_AXI_LAUNCH_PASS` summaries, the final counted
`MODULAR_SYSTEM_AXI_PASS`, and `MODULAR_SYSTEM_AXI_TCL_PASS`.

## Limits

This verifies this two-launch, four-lane, six-instruction integration and
retained two-word behavioral memory, not arbitrary software or full ISA/AXI
compliance. The instruction ROM is separate, not fetched over memory AXI.
There is no interconnect, DDR controller, cache/coherency, shared-memory
routing, coalescing, burst traffic, multi-outstanding traffic, randomized
traffic, error injection, synthesis/P&R/timing, or board validation here.
HLS RTL is reused from the existing generated directory, not resynthesized
or checked for source freshness by this runner. Delayed B/R is exercised;
prolonged B/R or internal-response consumer backpressure is not deliberately
forced by this integration. Those stability assertions are defensive, not
a claim of dedicated stall coverage (see standalone adapter qualification).
Reset is startup/drained-only; busy CSR soft reset is rejected, never used
to cancel AXI. The XSIM 43-3431 `LIBRARY_PATH` environment warning is
informational; missing generated RAM initialization is not intentionally
ignored.
