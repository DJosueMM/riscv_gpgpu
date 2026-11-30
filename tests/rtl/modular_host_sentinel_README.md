# Experimental AXI-Lite host-loaded compiled sentinel

[modular_host_sentinel_tb.sv](modular_host_sentinel_tb.sv) adapts
[modular_loaded_sentinel_tb.sv](modular_loaded_sentinel_tb.sv), replacing its
direct programming tasks with actual AXI-Lite transactions. The connected path is:

- Host AXI-Lite → [modular_axil_bridge.v](../../fpga/rtl/modular_axil_bridge.v)
  → [modular_host_backend.v](../../fpga/rtl/modular_host_backend.v).
- Router `system_*` → [modular_system_adapter.v](../../fpga/rtl/modular_system_adapter.v)
  → actual generated `modular_system_tick` HLS RTL.
- Router `load_*` → [modular_program_store.v](../../fpga/rtl/modular_program_store.v)
  → adapter instruction fetch/response ports.
- Engine memory packets → [modular_axi_memory.v](../../fpga/rtl/modular_axi_memory.v)
  → finite, independently stalled two-word AXI4 memory responder.

The testbench **never drives store programming ports**, modifies hierarchical
state, or probes private program RAM/valid bits. Only the router drives `load_*`.
Image checks use public store metadata and host reads; every fetched instruction
is independently compared with the checked compiled hex. Read-only adapter
ownership/initialization/drain observations are retained from the sibling.
`engine_busy = status[0] || dut.fetch_owned` is shared by router and store.

This loader remains an **isolated experimental aperture**, independent of the
legacy ABI. Only these three test/runner/documentation files are added; no shared
runner, production shell, CSR map, manifest, or legacy implementation is changed.

## Host aperture

Exact 32-bit byte addresses; see the full
[backend contract](modular_host_backend_README.md).

| Address | Register | Use |
|---|---|---|
| `0x100` | ID, RO | `0x4c445231` (`LDR1`) |
| `0x104` | STATUS, RO | bit 0 image valid; bit 1 engine busy |
| `0x108` | ENTRY, RO | committed entry PC |
| `0x10c` | WORDS, RO | committed word count |
| `0x110` | ADDRESS, RW | staged byte address/commit entry |
| `0x114` | DATA, RW | staged instruction word |
| `0x118` | COUNT, RW | staged commit count |
| `0x11c` | COMMAND, WO | BEGIN `0`, WRITE `1`, COMMIT `2` |

All commands use full `WSTRB = 4'hf`. Each image is loaded using BEGIN, every
compiled instruction WRITE, then COMMIT. DATA is first poisoned with the inverse
instruction and reconstructed using masks `0101` and `1010`; readback and actual
execution both verify the merged result. ADDRESS/COUNT use full-strobe staging.
No automatic increment or direct RAM initialization is assumed.

## Connected coverage

- Two complete loads/launches, actual epoch tags **1, 2**, four active lanes.
  Each launch executes the same compiled sentinel: store `0x1123` to `0x1000`,
  load it back, store it to `0x1004`, HALT. Word count, entry, and retired count
  before the first store come from checked artifact metadata, not duplicated
  instruction encodings.
- First external store B is withheld **after** independent AW/W capture and
  actual finite-memory commit. During this hold, BEGIN/WRITE/COMMIT each return
  SLVERR from the real store, on **both** launches. Destructive WRITE data and an
  invalid COMMIT count are staged **before launch**; busy commands do not try to
  change staging first. Image metadata, subsequent instruction fetches, and all
  held transaction counts must remain correct.
- Nonzero writes to all three staging registers fail atomically while busy,
  including a partial DATA write. All staging readbacks remain unchanged.
  A busy zero-strobe DATA write succeeds as a no-op. These local operations must
  not emit a store command or release the held memory response.
- Actual store request/response counting and a command scoreboard require each
  valid host command to receive exactly one real store result **before host B**,
  with identical error code. This complements, rather than replaces, delayed
  mock-response/no-pre-ACK coverage in the
  [standalone backend test](modular_host_backend_README.md).
- After the first launch: DONE IRQ and W1C, drained CSR soft reset, retained
  image metadata, then BEGIN/reload. A nonempty COMMIT before any second-image
  WRITE fails SLVERR and cannot publish an image; the subsequent full reload
  succeeds. The same drained soft-reset retention check follows launch two.
- `0x10000110` read/write return DECERR and cannot alias the staged ADDRESS
  register or issue a loader command. Existing high CSR read/write anti-alias
  checks are retained.
- Busy CSR status, snapshot sequence, exact pre-store retired count, snapshot
  high word, busy soft-reset rejection, capabilities, DONE/W1C, final status,
  architectural results, and final endpoint drain are retained.
- Every fetch/instruction handshake is ordered and checked against the compiled
  hex. Every internal160 memory request and tagged128 response is checked,
  including lane, epoch, transaction, operation, format, address, and data.
  No internal completion may precede the corresponding external B/R ACK.
- Host write tasks alternate separated AW-before-W and W-before-AW acceptance;
  every B is held nine physical clocks and every R eleven. The AXI4 responder
  independently exercises both AW/W orders, delayed B/R, and AR/AW/W stalls.
  Stable VALID/full-payload assertions cover fetch, instruction, memory, host
  and system backend responses, system/loader requests, loader responses,
  AXI4 AW/W/B/AR/R, and AXI-Lite B/R. Watchdog and protocol-fault checks remain.

## Run and qualification

Prerequisites are the compiled sentinel artifacts produced by
[build_modular_sentinel.py](../../scripts/build_modular_sentinel.py) and the
actual generated system RTL/assets plus manifest produced by
[run_modular_smoke.sh](../../scripts/run_modular_smoke.sh). This test does not
regenerate them or silently accept stale inputs.

From the repository root, source [setup-env.sh](../../scripts/setup-env.sh) and
run Vivado batch mode with
[run_modular_host_sentinel.tcl](run_modular_host_sentinel.tcl) as its source.
Keep `pipefail` disabled during environment sourcing, then enable it afterward;
source and Vivado must be in the same shell invocation. Run synchronously.
For explicit log/journal paths, create the ignored build output directory
before starting Vivado (the Tcl creates it only after Vivado opens its logs).

The Tcl runner:

1. Removes the old simulation PASS marker **before** prerequisite validation.
2. Runs both sentinel `--check` and HLS manifest `--check` using child-only
   `env -u LD_LIBRARY_PATH -u LD_PRELOAD /usr/bin/python3 -I`; Vivado's own
   vendor environment is preserved. Reads the same checked metadata as the
   sibling and validates its supported bounds/entry.
3. Adds actual generated HLS Verilog and all five physical adapters/store/router
   modules, stages fresh generated RAM data assets and compiled hex, and launches
   behavioral XSim with metadata defines. No HLS model or loader mock is used.
4. Runs to completion with waves logged for all connected endpoints. Requires
   `test_pass == 1` and a fresh marker containing exactly
   `MODULAR_HOST_SENTINEL_PASS` (apart from surrounding whitespace).
5. Emits `MODULAR_HOST_SENTINEL_TCL_PASS` only after both gates; Tcl, compile,
   simulation, watchdog, or qualification failure exits nonzero.

Project, wave database, staged assets, simulator logs and marker are under the
ignored build output directory's `modular_host_sentinel` subdirectory, with XSim
evidence in its project simulation tree. Exact markers are distinct from both
the directly loaded sibling and standalone backend qualification.

## Verified result (Vivado/XSim 2026.1)

Synchronous connected simulation **PASS**, checked seven-word compiled image,
entry `0`, `first_store_retired = 3`; sentinel check and HLS manifest check PASS
(12 source snapshots, 11 generated artifacts, 36 HLS ports).

| Quantity | Final total |
|---|---:|
| Successful images / launches | 2 / 2 |
| Internal memory requests / responses | 24 / 24 (12 per launch) |
| Fetches / instructions | 14 / 14 (7 per launch) |
| AXI4 AR / R | 8 / 8 |
| AXI4 AW / W / B / memory commits | 16 / 16 / 16 / 16 |
| AXI4 AW-first / W-first | 8 / 8 |
| AXI4 AW / W / AR stall clocks | 80 / 80 / 56 |
| Actual loader commands / results / host command ACKs | 25 / 25 / 25 |
| Busy command / missing-word COMMIT rejections | 6 / 1 |
| Busy staging rejections | 6 |
| Partial-strobe image staging writes | 28 |
| High loader address rejections | 2 |
| Host writes / reads | 123 / 92 |
| Host AW-first / W-first | 62 / 61 |
| Physical clocks / logical ticks | 63857 / 239 |
| Final `word1` | `0x00001123` |

For `N` compiled words, command count is `2*(N+2)+7`: two BEGIN/full-WRITE/COMMIT
loads, six busy rejections, and one missing-word rejection. Physical clocks and
host transaction counts describe this test sequence, not performance claims.
Store-response and instruction stall counters are both zero in this connected
run: the real router accepts the store response immediately, while **host** B/R
backpressure is deliberately exercised. No hierarchical forcing is used to
manufacture endpoint stalls; standalone tests cover those additional cases.

Limits: finite two-word memory, serialized single-clock experimental engine,
fixed sentinel contract, startup/drained shared reset only. This is not arbitrary
ELF loading, a software loader/production top-level, exhaustive AXI compliance,
HLS regeneration, synthesis, timing/utilization, CDC/reset recovery, board
deployment, or a legacy hardware correctness claim.