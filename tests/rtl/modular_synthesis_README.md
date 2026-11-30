# Reusable single-core shell: bounded OOC synthesis and implementation

## Scope and reproduction

[../../fpga/scripts/synth_modular_single_core.tcl](../../fpga/scripts/synth_modular_single_core.tcl)
qualifies the actual
[../../fpga/rtl/modular_single_core_top.v](../../fpga/rtl/modular_single_core_top.v)
using Vivado non-project **out-of-context** synthesis. No Tcl arguments means
synthesis only; `-tclargs -implement` additionally runs `opt_design`,
`place_design`, `phys_opt_design`, and `route_design`. Unknown arguments exit 2.
No substitute DUT, board project, board XDC, or bitstream is used.

From the repository root, create the dedicated output directory, then source
[../../scripts/setup-env.sh](../../scripts/setup-env.sh) and run Vivado in the
**same shell**. Disable `pipefail` while sourcing that environment (optional
tool discovery can return nonzero); enable it afterward. Apply an external
GNU `timeout --signal=TERM --kill-after=30s 900s` to each run. Use batch
arguments `-mode batch -nojournal -notrace -source` followed by the script
linked above, `-log` directed to the output directory, and optionally
`-tclargs -implement`. The two validated invocations are recorded below.
The tool environment is not assumed to persist between terminal calls.

The script resolves the root from its own location and changes to
[../../build/modular_single_core_synth](../../build/modular_single_core_synth).
Prerequisite: successful HLS system generation with a current RTL manifest.
The manifest is checked twice using host Python with
`env -u LD_LIBRARY_PATH -u LD_PRELOAD /usr/bin/python3 -I`; it is never rewritten
or blessed. Stop concurrent source/HLS writers: the manifest is a byte snapshot,
not signed tool attestation or a concurrency lock.

Inputs are all generated system Verilog files, the five physical modules
(AXI-Lite bridge, host backend, system adapter, program store, AXI memory), and
the actual top. The script snapshots and verifies staged bytes, records SHA-256
hashes, and stages initialization data for relative `$readmemh`. No sentinel
ROM or narrowed test aperture is substituted.

## Parameters and illustrative platform contract

- Part `xck26-sfvc784-2LV-c`; maximum four Vivado threads.
- `PROGRAM_WORDS=256` explicitly; RTL defaults `BASE_PC=0`,
  `MEMORY_BASE_ADDR=0`, `MEMORY_LIMIT_ADDR=4294967295` inclusive. This is a
  host-neutral 32-bit window, not a board DDR map or sentinel aperture.
- `synth_design -mode out_of_context -flatten_hierarchy none` preserves real
  module/core boundaries. AXI, debug and host interfaces are **internal platform
  boundaries, not package pins**. No LOC, PACKAGE_PIN, IOSTANDARD, fake clock
  source location, or package-DRC severity overrides are added.
- After synthesis, `create_clock -name aclk -period 10.000` constrains `aclk`.
  It drives post-synthesis analysis and implementation, not RTL synthesis
  optimization. There is one clock domain and no generated clocks.
- Every input except `aclk` and `aresetn` has `set_input_delay -clock aclk`
  **max 2.000 ns, min 0.500 ns**. Every output has `set_output_delay -clock aclk`
  **max 2.000 ns, min 0.500 ns**. These apply to 155 input and 397 output bits,
  including unused/constant interface bits. They are **illustrative synchronous
  platform budgets, not measured board timing**. Missing-delay report counts
  reflect active timing paths, not the total port-bit inventory.
- `aresetn` is intentionally asynchronous and has **no input delay**. No false
  paths, multicycle paths, disabled timing arcs, or blanket reset exceptions
  hide paths. Recovery/removal analysis remains visible, but external reset
  arrival/release is unqualified. The top's asynchronous assertion and
  two-stage synchronized release do not certify the complete reset network.

Integration must supply the actual clock distribution/source and interface
latencies, re-run full-design STA, and satisfy reset recovery/removal and safe
release obligations. AXI/handshake traffic is assumed synchronous to `aclk`;
other host/data clock domains require proper CDC bridges/synchronizers and
verification. No CDC or reset safety certification is claimed here.

## Evidence and qualification gates

Each invocation invalidates stale reports, checkpoints, effective constraints,
summary snapshots, staged inputs/data, hashes, and PASS markers. Caller-owned
logs remain. Do not run this shared output flow concurrently. A timeout may
leave `result=IN_PROGRESS`; timeout exit 124/137 or any nonzero exit is not PASS.
Success requires exit zero, a fresh matching marker, and the final summary.

Synthesis emits an OOC DCP, effective XDC, flat/hierarchical utilization,
min/max timing summary (including unconstrained paths), verbose timing checks,
methodology, DRC, clocks, clock interaction, exceptions, and the ten worst
internal max/min paths with expanded clocks. Device utilization is distinct
from raw LUT primitive counts; BRAM18/36 counts are explicit.

Structural/coverage gates require zero black boxes, 63 logical ports / 554
scalar bits, a nonempty actual `system_adapter/core`, clocked registers,
numeric internal setup/hold paths, one `aclk` clock, no unclocked/multiclocked
pins, no unconstrained internal endpoints or loops, complete min/max interface
delays, and exactly one missing input delay identifying `aresetn`. All
Error-severity DRC findings are fatal, without an I/O exception whitelist.

**Synthesis-only timing is diagnostic**, including any negative pre-placement
hold estimate. It does not fail synthesis qualification or establish physical
timing closure. The synthesis snapshot records `PASS_SYNTH_ONLY` and
`NOT_ESTABLISHED_SYNTH_ONLY`; estimates never substitute for routed STA.

Implementation additionally retains checkpoints after optimization, placement,
physical optimization, and routing. Routed reports use a separate prefix.
Qualification requires all routable nets fully routed, zero routing errors,
zero DRC Error violations, and **nonnegative final routed internal setup/hold
slack**. Overall routed WNS/WHS and pulse-width slack must also be nonnegative,
so constrained interface paths are not ignored. Overall WNS/TNS/WHS/THS and
failing endpoint counts are recorded. Internal queries use `all_registers` on
`aclk`, including synchronous RAM endpoints, not just FF-to-FF paths.

Reports and the last completed checkpoints survive failure. Synthesis and
routed summary snapshots are separate; a failed implementation does not turn
the synthesis snapshot into a routed PASS. No final PASS marker is written
until the requested flow completes. Warnings retain their original severity.

## Recorded runs: 2026-10-17

Vivado **2026.1**, build **6511674**, Ubuntu 26.04. Both modes executed
synchronously with the actual source and project environment; each had an
independent 900-second external timeout.

- Default mode: 17:07:52–17:08:38 local, about **46 s**, exit **0**;
  `PASS_SYNTH_ONLY`. Arguments: `-mode batch -nojournal -notrace -source`
  [../../fpga/scripts/synth_modular_single_core.tcl](../../fpga/scripts/synth_modular_single_core.tcl)
  `-log`
  [../../build/modular_single_core_synth/synthesis_only_vivado.log](../../build/modular_single_core_synth/synthesis_only_vivado.log).
- Implementation mode: 17:08:38–17:10:06 local, about **88 s**, exit **0**;
  `PASS_ROUTED_OOC`. Same batch/source arguments, `-log`
  [../../build/modular_single_core_synth/vivado.log](../../build/modular_single_core_synth/vivado.log)
  and `-tclargs -implement`.

An earlier implementation completed routing but exited 1 on a utilization
parser expecting the synthesis-only LUT-label asterisk. The parser was fixed
and **both modes rerun from the actual final script**. Values below are from
post-route `report_timing_summary`, not the router's provisional
2.554 ns / 0.044 ns estimate.

| Observation | Synthesized OOC | Routed OOC |
|---|---:|---:|
| CLB LUTs (device-accounted) | 6,679 (5.70%) | **6,616 (5.65%)** |
| LUT as logic / distributed RAM | 6,519 / 160 | 6,456 / 160 |
| FFs / latches | 7,366 / 0 | **7,367 / 0 (3.15%)** |
| BRAM36 / BRAM18 / 36K tiles | 2 / 0 / 2 | **2 / 0 / 2 (1.39%)** |
| DSPs / bonded IOBs | 0 / 0 | **0 / 0** |
| Overall WNS / TNS (ns) | +6.677 / 0.000 | **+2.574 / 0.000** |
| Overall WHS / THS (ns) | +0.046 / 0.000 | **+0.045 / 0.000** |
| Setup / hold failing endpoints | 0 / 0 | **0 / 0** |
| Setup / hold total endpoints | 18,561 / 18,561 | 18,563 / 18,563 |
| Worst pulse width slack / total violation (ns) | +4.238 / 0.000 | +4.238 / 0.000 |
| Worst internal setup slack / datapath delay (ns) | +6.677 / 3.040 | **+2.574 / 7.298** |
| Worst internal hold slack / datapath delay (ns) | +0.046 / 0.179 | **+0.045 / 0.149** |
| DRC Errors | 0 | **0** |
| Missing input / output delays | 1 / 0 | **1 / 0 (only aresetn)** |

Common structure: 10 generated Verilog / 1 initialization data / 6 physical
Verilog inputs; 63 logical ports / 554 scalar bits; zero black boxes; actual
synthesized core has 11,850 primitive cells. Raw synthesized LUT primitives:
7,963, distinct from the device-accounted LUT total. All **11,473 / 11,473**
routable nets are fully routed, with **zero routing errors**. There are no
negative timed setup/hold paths in the final reports. The former non-OOC
548-IOB/189-pin overuse is eliminated by correctly modeling platform boundaries,
not by invented pin constraints or waived package DRCs.

Worst routed setup: `system_adapter/core/state_core_lane_reg[2]/C` to
`system_adapter/core/p_3_1_2_0_0_0_reg_5041_reg[13]/CE`: **+2.574 ns**,
7.298 ns datapath (1.032 ns logic, 6.266 ns routing), eight levels including
a BUFGCE inserted in the high-fanout data/enable path. Worst routed hold:
`host_backend/load_data_reg[31]/C` to
`program_store/ram_reg_192_255_28_31/RAMD/I`: **+0.045 ns**, 0.149 ns datapath
(0.084 ns logic, 0.065 ns routing). No negative paths were hidden or waived.

### Diagnostics and limitations retained

- Methodology: one **TIMING-18 Warning**, the deliberately missing `aresetn`
  arrival constraint. No unexplained missing data-interface delays.
- Routed DRC: one **RTSTAT-10 Warning** covering 233 nets with no routable loads,
  including shell-boundary outputs. There are no DRC Errors and no
  NSTD-1/UCIO-1/IOCNT-1 package-I/O findings. OOC DRC explicitly warns that not
  all connectivity checks can run without the enclosing design.
- **Timing 38-242**: `HD.CLK_SRC` is unset on `aclk`; the real parent clock-buffer
  location is unknown. Clock-path nets show `unset` in expanded reports. The
  fabric data paths are placed/routed, but these slack values retain OOC clock
  source/skew assumptions, and boundary loads/routes are incomplete. No fake
  clock location is supplied to silence the warning. Full integration may
  change both setup and the narrow hold margin.
- The eight synthesis warnings remain: two generated RAM reset inputs have
  no load and six AXI protection bits are unused. RAM contents are not reset;
  these are not unexplained undriven functional outputs.
- One `aclk` domain, no timing exceptions, unclocked pins, unconstrained
  internal endpoints, partial I/O delays, or combinational loops. External
  async reset safety is still an integration obligation, not a timed PASS.

**PASS_ROUTED_OOC is scoped to this illustrative platform contract. It is not
board readiness, full-design clock/CDC/reset closure, bitstream validation, or
hardware execution.**

## Retained artifacts

Under [../../build/modular_single_core_synth](../../build/modular_single_core_synth):

- [Final summary](../../build/modular_single_core_synth/summary.txt),
  [synthesis snapshot](../../build/modular_single_core_synth/synthesis_summary.txt),
  [routed snapshot](../../build/modular_single_core_synth/routed_summary.txt),
  [final marker](../../build/modular_single_core_synth/PASS_ROUTED_OOC.PASS),
  [input hashes](../../build/modular_single_core_synth/inputs.sha256).
- [Synthesis-only log](../../build/modular_single_core_synth/synthesis_only_vivado.log),
  [full implementation log](../../build/modular_single_core_synth/vivado.log).
- [Synthesized DCP](../../build/modular_single_core_synth/modular_single_core_top.dcp),
  [routed DCP](../../build/modular_single_core_synth/routed_modular_single_core_top.dcp),
  [effective synthesized XDC](../../build/modular_single_core_synth/synthesis_constraints.xdc),
  [effective routed XDC](../../build/modular_single_core_synth/routed_synthesis_constraints.xdc).
- [Synthesis utilization](../../build/modular_single_core_synth/utilization.rpt),
  [routed utilization](../../build/modular_single_core_synth/routed_utilization.rpt),
  [routed hierarchical utilization](../../build/modular_single_core_synth/routed_utilization_hierarchical.rpt).
- [Synthesis timing](../../build/modular_single_core_synth/timing_summary.rpt),
  [routed timing](../../build/modular_single_core_synth/routed_timing_summary.rpt),
  [routed internal setup](../../build/modular_single_core_synth/routed_internal_reg_to_reg_max.rpt),
  [routed internal hold](../../build/modular_single_core_synth/routed_internal_reg_to_reg_min.rpt),
  [routed timing checks](../../build/modular_single_core_synth/routed_check_timing.rpt).
- [Routed DRC](../../build/modular_single_core_synth/routed_drc.rpt),
  [routed methodology](../../build/modular_single_core_synth/routed_methodology.rpt),
  [route status](../../build/modular_single_core_synth/routed_route_status.rpt),
  [clocks](../../build/modular_single_core_synth/routed_clocks.rpt),
  [clock interaction](../../build/modular_single_core_synth/routed_clock_interaction.rpt),
  [exceptions](../../build/modular_single_core_synth/routed_exceptions.rpt).
- Intermediate optimized/placed/physical-optimized checkpoints, corresponding
  synthesis reports, exact staged RTL/manifest, and data initialization asset.

Only this document and the Tcl implementation linked above were edited. RTL,
HLS manifest, shared runners, board design, and other constraints were unchanged.