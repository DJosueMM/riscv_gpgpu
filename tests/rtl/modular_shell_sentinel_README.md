# Reusable single-core shell: host-loaded compiled sentinel

[modular_shell_sentinel_tb.sv](modular_shell_sentinel_tb.sv) is a new sibling of
[modular_host_sentinel_tb.sv](modular_host_sentinel_tb.sv). Its **only DUT** is the
actual reusable [modular_single_core_top.v](../../fpga/rtl/modular_single_core_top.v),
including its bridge, host router, program store, system adapter, real generated
`modular_system_tick`, and external AXI memory adapter. Those components are not
reinstantiated or rewired in the testbench. Shell parameters select 256 instruction
words, base PC zero, and the inclusive data window **0x1000–0x1007**.

## Public-interface stimulus and checks

All image programming is through host AXI-Lite: BEGIN, each compiled word WRITE,
then COMMIT. The checked hex is only the host stimulus/independent instruction
scoreboard; it is never a fetch responder or direct instruction-RAM initializer.
The only testbench memory responder is the retained **external AXI4 two-word
slave**, initialized to `0xdeadbeef`. No private RAM pokes, hierarchical writes,
force/release, external load/fetch logic, or mock HLS engine are used.

The shell has no `initialized` port. After startup reset, the test waits for
public `ticks > 0`, covering the two-edge synchronized reset release plus the
adapter's startup invocation, then checks the host loader ID/status. It never
references child-private initialization or ownership state. Hard reset is only
asserted at startup; subsequent resets are drained CSR soft resets.

Preserved host-sibling coverage:

- Two complete host loads and STARTs, four lanes, exact epoch tags **1 and 2**.
  Checked artifact metadata supplies entry, word count, and pre-store retirement
  count; there are no duplicated instruction encodings.
- DATA poison plus disjoint partial strobes `0101`/`1010` reconstruct each word;
  host readback and real fetched instructions check correctness.
- Independently captured AW/W and a real external memory commit precede the
  deliberately withheld first B on each launch. While B is held: busy status,
  snapshot sequence/high word/exact pre-store retired count, busy soft-reset
  rejection, BEGIN/WRITE/COMMIT rejection, and all three staging-register busy
  rejections (including partial DATA). Zero-strobe busy DATA is a successful no-op.
  The destructive data and invalid count are staged **before START**.
- Image metadata and staging readbacks remain correct; no rejected operation
  can acknowledge the held store, alter counts, or corrupt subsequent execution.
- DONE, result words, exact external transaction counts, IRQ/W1C, drained soft
  reset, retained image metadata, reload, and missing-word COMMIT rejection.
  BEGIN and failed COMMIT metadata, and every uncommitted WRITE, are checked
  through host reads rather than relying only on internal wires.
- High loader/CSR addresses return DECERR without low-address aliases.
- Host writes alternate separated AW-first/W-first; B is held nine physical
  clocks and R eleven. Independent external AXI AW/W ordering, delayed B/R,
  AR/AW/W stalls, complete-payload stability, watchdog, and public combined
  protocol-fault checks remain. Additional **public host handshake counters**
  require exactly one AW/W/B per write and AR/R per read, with no unsolicited
  responses. Final drain checks use interfaces and scoreboard ownership only.

The experimental loader aperture is unchanged: ID `0x100`, STATUS `0x104`,
ENTRY `0x108`, WORDS `0x10c`, staged ADDRESS/DATA/COUNT `0x110/0x114/0x118`,
COMMAND `0x11c` (full-strobe BEGIN=0, WRITE=1, COMMIT=2). See the
[backend contract](modular_host_backend_README.md).

## Explicit read-only hierarchy dependency

Supplemental monitors alias **top-level interconnect wires** under `top`, not
child-private registers. The alias block documents the mapping:

| Original test signals | Shell interconnect observed read-only |
|---|---|
| `cq*`, `cr*` | `top.host_req_*`, `top.host_rsp_*` |
| `sq*`, `sr*` | `top.system_req_*`, `top.system_rsp_*` |
| `load_*`, image metadata | same-name shell wires |
| `fq*`, `ivalid/iready/ins/ifault` | `top.fetch_req_*`, `top.instruction*` |
| `mq*`, `mr*` | `top.memory_*`, `top.response*` |

These preserve exact ordered fetch/instruction conservation, compiled-word
comparisons, lane/epoch/transaction/format/address/data checks on internal160
requests and tagged128 responses, and the rule that internal completion follows
external B/R acknowledgment. The command scoreboard checks exactly one actual
store result before each host command B, with matching error. Stability monitors
cover these interconnects as well as public host/data channels. They are **not**
alternate hookup drivers. `engine_busy` is observed as public `status[0]`, matching
the actual shell; no testbench expression reintroduces private `fetch_owned`.
Renaming shell interconnects may require alias updates even if public ports stay
compatible. Public host/data results and counts are the primary integration gates.

## Isolated run and evidence

Prerequisites: checked compiled sentinel artifacts from
[build_modular_sentinel.py](../../scripts/build_modular_sentinel.py), and generated
HLS RTL/assets plus manifest from
[run_modular_smoke.sh](../../scripts/run_modular_smoke.sh). This test does not
regenerate or modify those inputs, old tests, shared runners, or production RTL.

Run [run_modular_shell_sentinel.tcl](run_modular_shell_sentinel.tcl) with Vivado
batch mode after sourcing [setup-env.sh](../../scripts/setup-env.sh). Disable
`pipefail` while sourcing, enable it afterward, and execute Vivado synchronously
in that **same shell invocation**. Create the ignored build output directory
before supplying explicit log/journal paths there.

The Tcl deletes stale PASS evidence **before** prerequisite checks, runs both
artifact and RTL-manifest `--check` with child-only sanitized Python, validates
metadata, and recreates its isolated project. It freshly stages checked generated
Verilog and RAM data, includes the actual reusable top plus all five dependencies,
stages RAM data/compiled hex in the simulator working directory, and supplies
metadata defines. Waves cover the shell and its real children. Success requires
both `test_pass == 1` and a newly created marker containing exactly
`MODULAR_SHELL_SENTINEL_PASS`; only then is `MODULAR_SHELL_SENTINEL_TCL_PASS`
printed. Compile, simulation, watchdog, or qualification failures exit nonzero.
The HLS manifest check authenticates freshness against its source snapshots,
not the handwritten shell; the shell is compiled directly in this run.

Outputs are isolated under the ignored build directory's `modular_shell_sentinel`
subdirectory (project, staged inputs, simulator logs, WDB, and PASS marker).

## Verified result (Vivado/XSim 2026.1, 2026-10-17)

Synchronous same-shell run **PASS**; compiled artifact check and RTL manifest
check PASS (12 source snapshots, 11 generated artifacts, 36 HLS ports). Checked
image: seven words, entry zero, `first_store_retired = 3`. Both launch markers,
the final simulation marker, and the Tcl success gate passed; Vivado exited zero.

| Quantity | Final total |
|---|---:|
| Successful images / launches / epochs | 2 / 2 / 1, 2 |
| Internal memory requests / responses | 24 / 24 |
| Fetches / instructions | 14 / 14 |
| Retired instructions per launch | 7 |
| AXI4 AR / R | 8 / 8 |
| AXI4 AW / W / B / commits | 16 / 16 / 16 / 16 |
| AXI4 AW-first / W-first | 8 / 8 |
| AXI4 AW / W / AR stall clocks | 80 / 80 / 56 |
| Loader commands / results / host command ACKs | 25 / 25 / 25 |
| Busy command / missing-word COMMIT rejections | 6 / 1 |
| Busy staging rejections / partial-strobe staging writes | 6 / 28 |
| High loader address rejections | 2 |
| Host AW / W / B | 123 / 123 / 123 |
| Host AR / R | 113 / 113 |
| Host AW-first / W-first | 62 / 61 |
| Physical clocks / logical ticks | 64125 / 240 |
| Loader-response / instruction stall clocks | 0 / 0 |
| Final external word0 / word1 | 0x00001123 / 0x00001123 |

For `N` image words, loader commands total `2*(N+2)+7`. The extra host metadata
reads compared with the host sibling deliberately move image checks to the
public interface. These clocks/ticks are test-sequence measurements, not a
performance claim. XSim emitted a nonfatal inherited `LIBRARY_PATH` environment
warning; compilation, elaboration, simulation and qualification all completed.

## Limits

Behavioral connected simulation only: fixed compiled sentinel contract, finite
two-word external memory, serialized single-clock experimental engine, and
startup/drained reset only. This is not arbitrary ELF loading, a software loader,
exhaustive AXI/ISA verification, HLS regeneration, synthesis, timing/utilization,
CDC, busy hard-reset recovery, board deployment, or a legacy correctness claim.
Read-only interconnect monitors are intentionally not black-box-only verification.
Store-response/instruction stalls are counted but not forced; host B/R and
external AXI channel stalls are deliberately exercised.