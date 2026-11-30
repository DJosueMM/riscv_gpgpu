# Compiled sentinel ROM through generated HLS and AXI

Isolated compiled-ROM sibling of [modular_system_axi_tb.sv](modular_system_axi_tb.sv).
Only this README, [modular_compiled_sentinel_tb.sv](modular_compiled_sentinel_tb.sv),
and [run_modular_compiled_sentinel.tcl](run_modular_compiled_sentinel.tcl) belong to
this integration. The original test, shared runner, production RTL, HLS sources,
compiler utility, and production software ABI are unchanged.

## Compiled instruction source

[The artifact builder](../../scripts/build_modular_sentinel.py) compiles
[the isolated C sentinel](../fpga/kernels/modular_sentinel.c) with
[its linker script](../fpga/kernels/modular_sentinel.ld), producing ELF, hex,
and metadata under `build/modular_sentinel/`. The Tcl invokes **--check**, never
a rebuild: it revalidates the ELF, exact hex and metadata, source/linker hashes,
compiler command/version and supported straight-line sentinel contract. Missing,
stale, tampered, or unsupported artifacts fail before simulation. Build the
artifacts explicitly first; the simulator must not silently replace them.

The checked metadata supplies `word_count`, `first_store_retired`, and `entry`.
Tcl reads these with Python JSON parsing and sets the simulation fileset's
`verilog_define` list to `MODULAR_PROGRAM_WORDS`,
`MODULAR_FIRST_STORE_RETIRED`, and `MODULAR_ENTRY`. There are no default counts
and no duplicated raw instruction words in the sibling testbench. Vivado's
vendor Python and C++ library overrides are isolated from these host checks:
the Tcl uses `/usr/bin/python3 -I` with child-only removal of `LD_LIBRARY_PATH`
and `LD_PRELOAD`; it does not alter Vivado/XSim's own environment.

The source hex is staged every run and loaded using `$readmemh` into a finite
word ROM indexed by byte PC shifted right two. Unknown, unaligned, or
out-of-range accepted PCs fail the testbench; fetch order must be the exact
metadata-sized straight-line sequence on each launch. Missing/unknown ROM words
also fail. The artifact contract currently requires entry zero, contiguous
RV32I instructions, and no skipped instructions. CSR launch entry is still
programmed from metadata, not a duplicated constant.

## Connected path and retained assertions

Host AXI4-Lite -> `modular_axil_bridge` -> `modular_system_adapter` -> actual
generated `modular_system_tick` HLS RTL. Internal 160-bit memory requests and
128-bit tagged responses connect through `modular_axi_memory` to the finite
two-word behavioral AXI4 slave. Instruction fetch remains a separate ROM.
All endpoints share the same 10 ns physical clock and startup reset.

The Tcl consumes all generated Verilog from
`build/modular_smoke/system/solution1/syn/verilog/`, requires the actual HLS
top, and stages its source `.dat` initialization assets before launch. No HLS
stub or regenerated HLS is used. RAM assets and hex are copied from their
source directories, never from a previous simulation directory.

All original datapath/control assertions are retained:

- Two launches, four active lanes, epochs 1 then 2. Exactly twelve requests
  and responses per launch: four SW to 0x1000, four LW from retained storage,
  four SW of the loaded value to 0x1004, then HALT.
- Exact data 0x1123, full strobes, finite aperture 0x1000..0x1007, AXI
  attributes, internal CU/warp/lane/epoch/transaction tags, reserved fields,
  single outstanding transaction, and response conservation.
- Independent AW/W captures with alternating acceptance order, later write
  commit, delayed B (37 clocks), delayed AR acceptance and R (19 clocks).
  External B/R handshakes precede internal responses.
- At each first committed store, hold B while leaving AW/W acceptance and
  retained-memory update enabled. Busy CSR reads and sequenced SNAPSHOT work;
  retired count equals metadata `first_store_retired`, high word zero.
  Busy SOFTRESET returns SLVERR without losing the pending transaction.
- High AXI4-Lite read/write address DECERR without aliasing, capabilities,
  final retired count equal to ROM word count, terminal fault-free status,
  DONE IRQ, IRQ W1C, drained soft reset, and fully drained final endpoints.
- Physical-clock VALID/payload stability on fetch/instruction, internal memory,
  backend CSR, AXI AW/W/AR/B/R, and AXI4-Lite B/R. A 500,000-clock watchdog
  bounds every wait.

## Reproduce

From the repository root, generate the HLS RTL using the existing smoke flow
if it is not already present. Then build/check artifacts and run this standalone
Tcl (shared-runner registration is deliberately left to a later change):

```bash
python3 scripts/build_modular_sentinel.py
python3 scripts/build_modular_sentinel.py --check
mkdir -p build/modular_compiled_sentinel
set +o pipefail
source scripts/setup-env.sh > build/modular_compiled_sentinel/environment.log 2>&1
set -o pipefail
vivado -mode batch -nojournal -nolog \
  -source tests/rtl/run_modular_compiled_sentinel.tcl \
  > build/modular_compiled_sentinel/vivado.log 2>&1
```

Source the environment in the same shell as Vivado. The temporary pipefail
workaround accommodates optional tool-discovery pipelines in environment setup.
Run build/check before sourcing vendor tools, or use the same isolated host
Python environment as the Tcl.

The Tcl removes the previous marker **before artifact validation**, launches
at 0 ns, logs the testbench and three shell instances, and requires both live
`test_pass == 1` and a fresh exact-content `MODULAR_COMPILED_SENTINEL_PASS`
marker. Exceptions exit nonzero. Evidence is under
`build/modular_compiled_sentinel/`: environment/Vivado logs and
`project/modular_compiled_sentinel.sim/sim_1/behav/xsim/` containing compile,
elaboration and simulation logs, WDB, staged ROM/RAM assets, and the PASS file.
Expected anchored markers are two `MODULAR_COMPILED_SENTINEL_LAUNCH_PASS`
lines, one counted `MODULAR_COMPILED_SENTINEL_PASS`, and
`MODULAR_COMPILED_SENTINEL_TCL_PASS`.

## Observed result

Vivado 2026.1 behavioral XSim, 2026-10-17, current checked clang artifacts:
**7 words**, entry **0**, first-store held-B retirement **3**. These numbers
are observations, not hardcoded test expectations.

| Evidence | Launch 1 | Launch 2 | Total |
| --- | ---: | ---: | ---: |
| Fetches | 7 | 7 | 14 |
| Retired instructions (checked before each soft reset) | 7 | 7 | 14 |
| Internal requests / responses each | 12 | 12 | 24 |
| AXI AR / R each | 4 | 4 | 8 |
| AXI AW / W / B each | 8 | 8 | 16 |
| Committed writes | 8 | 8 | 16 |
| Held-B snapshot / busy-reset checks | 1 | 1 | 2 |
| Epoch on all memory tags | 1 | 2 | distinct |

Completion: **62,209 physical cycles; 233 completed logical HLS ticks**.
Final word1: **0x00001123**. AW-before-W **8**, W-before-AW **8**;
AW/W/AR stall clocks **80/80/56**. Both the fresh file marker and live PASS
signal were verified. The successful XSim compile/elaboration also verifies the
metadata-to-Verilog define syntax. The informational XSIM 43-3431
`LIBRARY_PATH` warning is present; missing RAM initialization is not ignored.

## Limits

This is a directed compiled straight-line sentinel integration, not arbitrary
software, full ISA/AXI compliance, or a production ELF loader. Only the existing
builder's conservative instruction/ELF contract is accepted. The instruction ROM
does not use memory AXI. There is no DDR/interconnect, cache/coherency, burst,
multi-outstanding, coalescing, multiwarp scheduling, randomized traffic, bus
error injection, synthesis/P&R/timing, CDC, or board validation. Generated HLS
RTL is reused, not resynthesized by this Tcl; its source/artifact/port manifest
is checked before reuse. The shared smoke runner generates it afresh first.
Response stability assertions do not imply deliberately forced prolonged
B/R-consumer or internal-response backpressure. Reset is startup/drained-only;
busy CSR soft reset is rejected, never used to cancel AXI. The shared runner
does not invoke this sibling yet.