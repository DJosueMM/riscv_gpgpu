# Connected program-store compiled sentinel

Owned only by [modular_loaded_sentinel_tb.sv](modular_loaded_sentinel_tb.sv),
[run_modular_loaded_sentinel.tcl](run_modular_loaded_sentinel.tcl), and this
README. Isolated sibling of
[modular_compiled_sentinel_tb.sv](modular_compiled_sentinel_tb.sv); no shared
runner, production RTL, HLS source, compiler utility, or CSR ABI changes.

## Actual connected path

AXI4-Lite → `modular_axil_bridge` → `modular_system_adapter` → actual generated
`modular_system_tick` HLS RTL. The unchanged internal 160-bit memory request /
128-bit response path connects through `modular_axi_memory` to a retained finite
two-word AXI4 slave. Fetch connects directly to the actual
[modular_program_store.v](../../fpga/rtl/modular_program_store.v), including its
registered `instruction_fault` output. There is no behavioral delayed fetch
responder or tied-off instruction fault. All endpoints share the startup reset
and 10 ns clock. `engine_busy` is `status[0] || dut.fetch_owned`.

**Loader commands are direct testbench-only ready/valid stimulus. They are NOT
mapped into AXI4-Lite and do NOT define a production loader or change any CSR.**
Opcode 0 = BEGIN, 1 = WRITE, 2 = COMMIT; expected errors are physical OKAY 0 /
SLVERR 2. The compiled hex is read into a bench scoreboard, then every instruction
is written through the store's load interface; the bench never initializes the
store RAM directly. Internal RAM/valid-bit reads only assert image integrity.

## Directed checks

- Required metadata defines `MODULAR_PROGRAM_WORDS`,
  `MODULAR_FIRST_STORE_RETIRED`, `MODULAR_ENTRY` are parsed from checked JSON by
  Tcl, exactly as in the compiled sibling. No duplicated instruction encodings
  or default word counts. The current artifact contract requires entry zero.
- Before each START: BEGIN, WRITE every compiled word, COMMIT with metadata entry
  and count, assert `image_valid`, `entry_pc`, and `image_words`. PC configuration
  uses the store's committed `entry_pc`, not a bench constant.
- Two launches, epochs 1 and 2, four active lanes. On **each** first committed
  store, hold the external B response (not AW/W acceptance or the memory write).
  Issue BEGIN, destructive WRITE of the complemented entry instruction, and
  COMMIT with a changed count. All three must return SLVERR while held busy.
  After each, check image metadata, all compiled words/valid bits, unchanged
  first-store outstanding counts and busy state. Completion and exact subsequent
  instruction/data traffic prove the active program was unaffected.
- Every loader response is deliberately stalled for nine clocks. Monitor VALID
  and error stability through its eventual handshake; check response conservation
  and command/stall coverage at completion.
- After launch 1 completes: clear DONE IRQ, drained CSR SOFTRESET; verify the
  store still contains the image. Next BEGIN must invalidate it and clear its
  metadata. COMMIT with no words written must reject a missing prefix with
  SLVERR and leave the image invalid. WRITE all words again and COMMIT before
  starting epoch 2. No mid-flight cancellation or hard reset between launches.
- Fetch scoreboard checks committed image, bounds/alignment, exact sequential PC
  and metadata-sized count per launch, one outstanding fetch, instruction equality
  against compiled hex, actual `instruction_fault == 0`, instruction/fault
  stability under backpressure, and equal request/consumption counts.
- Retained sibling monitor checks **every internal packet field**, including
  CU/warp/lane/epoch/transaction tags, reserved fields, access flags, exact data,
  one outstanding request, response conservation, and external ACK before reply.
  Each launch has four SW to 0x1000, four LW from retained data, four SW to
  0x1004, then HALT; exact stored/loaded value 0x1123.
- Retained AXI checks: captured AW/W independently, alternating acceptance order,
  later retained-memory write commit, full strobes/attributes/aperture, delayed B
  and AR/R, physical-clock VALID/payload stability. Retained CSR checks: high
  address DECERR/no alias, capabilities, held-B busy/snapshot retirement equal
  to `first_store_retired`, busy SOFTRESET SLVERR, final metadata-sized retirement,
  fault-free status, DONE IRQ/W1C, drained reset/endpoints. A finite 500,000-clock
  watchdog bounds all waits.

## Reproduction and evidence

Run the standalone Tcl with Vivado batch `-source` pointing to
[run_modular_loaded_sentinel.tcl](run_modular_loaded_sentinel.tcl), from a shell
with [setup-env.sh](../../scripts/setup-env.sh) sourced in that same invocation.
Do not enable pipefail while sourcing optional tool-discovery setup pipelines.
The shared smoke runner now builds/checks prerequisites and runs this test.

Before creating the project, Tcl first runs
[build_modular_sentinel.py](../../scripts/build_modular_sentinel.py) `--check`,
then [modular_rtl_manifest.py](../../scripts/modular_rtl_manifest.py) `--check`.
Both use child-only `env -u LD_LIBRARY_PATH -u LD_PRELOAD /usr/bin/python3 -I`;
Vivado's own vendor environment is unchanged. Neither check rebuilds or writes
artifacts. Missing/stale/tampered inputs fail closed. Build the compiled artifacts
and generate/snapshot the HLS RTL separately before running. The HLS manifest is
byte-level provenance, not synthesis/tool attestation; it cannot prove that a
deliberately rewritten manifest corresponds to fresh synthesis.

The Tcl uses actual generated Verilog and stages source HLS RAM data assets and
compiled hex fresh on every run. Output is under the build directory named
`modular_loaded_sentinel`, with project simulation subdirectory
`project/modular_loaded_sentinel.sim/sim_1/behav/xsim/`. Evidence includes logs,
WDB, source initialization copies, and a PASS marker. The old marker is removed
**before either prerequisite check**, and success requires both live
`test_pass == 1` and the fresh exact-content `MODULAR_LOADED_SENTINEL_PASS` file.
Exceptions exit nonzero. Expected anchored markers: two
`MODULAR_LOADED_SENTINEL_LAUNCH_PASS`, one counted
`MODULAR_LOADED_SENTINEL_PASS`, and `MODULAR_LOADED_SENTINEL_TCL_PASS`.

## Observed synchronous result

Vivado 2026.1 / XSim, 2026-10-17: **PASS**, including both read-only prerequisite
checks, live `test_pass`, and fresh file marker. Checked compiled image: **7
words**, entry **0**, held-first-store retirement **3** (observations, not bench
defaults). Both epochs completed with the exact internal tag and AXI monitors.

| Evidence | Launch 1 | Launch 2 | Total |
| --- | ---: | ---: | ---: |
| Fetches / consumed instructions each | 7 | 7 | 14 |
| Retired instructions before soft reset | 7 | 7 | 14 |
| Internal requests / responses each | 12 | 12 | 24 |
| AXI AR / R each | 4 | 4 | 8 |
| AXI AW / W / B / committed writes each | 8 | 8 | 16 |
| Busy loader BEGIN / WRITE / COMMIT rejections | 3 | 3 | 6 |
| Successful complete image loads | 1 | 1 | 2 |
| Missing-prefix COMMIT rejections | 0 | 1 | 1 |
| Loader commands / responses each | 12 | 13 | 25 |

Completion: **62,209 physical cycles**, **233 logical HLS ticks**; final word1
**0x00001123**. Loader responses deliberately stalled for **225 clocks** total.
AW-before-W **8**, W-before-AW **8**; AW/W/AR stalls **80/80/56** clocks.
Instruction stalls **0**, because the adapter immediately consumes the registered
store response. An initial unnecessary nonzero-instruction-stall coverage gate
was removed; no timing shim or artificial instruction driver was introduced.
All instruction data/fault and stability monitors remain. The only simulator
warning was XSIM 43-3431 about the inherited `LIBRARY_PATH` affecting its C
compiler; compilation/elaboration and simulation completed successfully.

## Limits

Directed straight-line compiled sentinel, not arbitrary ELF loading, ISA/AXI
compliance, or fault injection. Instruction faults are connected and checked for
absence on valid loaded fetches, not deliberately injected. No loader AXI-Lite
mapping, DDR/interconnect, memory-AXI instruction fetching, cache/coherency,
bursts, multi-outstanding, multiwarp scheduling, CDC, synthesis/P&R/timing or
board qualification. Generated HLS is checked/reused, not resynthesized. Loader
response stalls are forced. The directly connected adapter can accept each
registered instruction immediately: the instruction stability monitor is
retained, but nonzero instruction stalls are not required or claimed. Other
stability monitors alone do not imply deliberate prolonged response backpressure
on every channel.