# KV260 wrapper: host-loaded compiled DDR sentinel

[modular_kv260_sentinel_tb.sv](modular_kv260_sentinel_tb.sv) adapts the actual
[shell sentinel](modular_shell_sentinel_tb.sv), with **one DUT**: the real
[modular_kv260_wrapper.v](../../fpga/rtl/modular_kv260_wrapper.v). Its nested
[modular_single_core_top.v](../../fpga/rtl/modular_single_core_top.v), all five
physical dependencies, and actual generated `modular_system_tick` are compiled
directly. No replacement shell, HLS mock, fetch responder, or private RAM
initialization is used. The wrapper's exact public ports are AXI-Lite, AXI4,
clock/reset and IRQ; status/ticks are not invented wrapper ports.

Only this testbench, [run_modular_kv260_sentinel.tcl](run_modular_kv260_sentinel.tcl),
and this README are new source files. Existing RTL, tests, shared runners,
builder and platform documentation are unchanged. The existing **control-only**
regression is generated inside
[build_modular_kv260.tcl](../../fpga/scripts/build_modular_kv260.tcl), enabled by
`-test-control` (13 reads / 7 writes). It exists without separate standalone
control testbench/Tcl files and was inspected, not changed or rerun here.

## Address contract and independent external memory

- Every valid host transaction uses an **external absolute** address in
  **0xA0000000–0xA000FFFF**, the wrapper's checked 64 KiB control aperture.
  Offset convenience tasks check the full offset is at most `0xffff`, then add
  `0xA0000000`; they never mask or truncate. For example loader ID is read at
  **0xA0000100**, staging DATA at **0xA0000114**, COMMAND at **0xA000011C**.
- Raw negative-test tasks transmit their full 32-bit absolute input unchanged.
  Original high-local cases `0x10000110`, `0x10000000`, `0x10000010` remain
  outside-board negatives, not translated offsets. They must return DECERR.
- Ten further addresses each receive a read and write expecting DECERR:
  `0x00000100`, `0x00000110`, `0x0000011C`, `0x00000010`, `0x9FFF0110`,
  `0xA0010110`, `0xA1000110`, `0xFFFF0110`, `0x9FFFFFFC`, `0xA0010000`.
  These cover local-looking aliases, matching low bits in other windows and
  aligned addresses immediately below/above the aperture. Each pair is followed
  by valid absolute staging/ENABLE readback and checks for no loader command,
  image publication, execution or data request. The separate inherited
  `high_rejections` counter counts the two high-loader accesses, not every
  high-address negative.
- Inside the aperture, undefined/end/misaligned accesses are still rejected:
  read/write `0xA000FFFC`, read `0xA000FFFF`, read `0xA0000101`, write
  `0xA0000111` (five DECERR responses). Rejected accesses cannot mutate staging.
- The wrapper configures its actual data adapter for the inclusive **absolute
  DDR window 0x60000000–0x63FFFFFF**; it does not translate DDR addresses.
  The compiled artifact and both internal160 packet and external AXI scoreboards
  use **0x60000000 / 0x60000004**, never the shell sibling's `0x1000 / 0x1004`.

The sole testbench memory responder is a **finite external two-word AXI4 slave**
at those DDR addresses, initially `0xdeadbeef`. It is not a PS/DDR model. AW/W
are independently delayed and captured in both orders; external memory updates
only after both captures. B follows the real commit and is deliberately withheld
on each launch's first store. AR and R are delayed independently; only the first
word is read by this sentinel. Every accepted address and complete AXI attribute/
payload set is checked; unsupported accesses fail rather than aliasing memory.

## Preserved connected-shell coverage

The checked compiled hex is host stimulus and an independent instruction
scoreboard, **not** a direct initialization of DUT instruction RAM. All BEGIN,
per-word WRITE and COMMIT operations use public absolute AXI-Lite transactions.
There are no duplicated/hardcoded instruction encodings. Metadata supplies image
word count, entry, first-store retired count and `DATA_BASE` through Tcl defines.

- Two full host loads and launches, four lanes, exact epochs **1 and 2**.
  Ordered fetches match every compiled word. All internal packet address,
  lane/epoch/transaction tags, reserved fields, byte enables, store data and
  returned128-bit response fields are checked. Internal completion must follow
  the corresponding external B/R ACK; exactly one request may be outstanding.
- Complement-poisoned DATA plus disjoint WSTRB `0101`/`1010` reconstructs every
  word, verified by host readback and actual fetched instructions. BEGIN,
  uncommitted WRITE, failed COMMIT and published metadata are read through CSRs.
- During each held first B: real external commit precedes acknowledgment, busy
  remains observable, snapshots return exact sequence and pre-store retirement
  count, busy soft reset/control is rejected, BEGIN/WRITE/COMMIT each reject,
  and ADDRESS/DATA/COUNT staging writes reject without modification. Busy DATA
  with zero strobes succeeds as a no-op. Destructive payload/invalid count are
  staged **before** START, not written behind the busy freeze.
- DONE/result/counts, public IRQ and CSR W1C, drained soft reset, retained image,
  reload and one missing-word COMMIT rejection. Startup is the only hard reset;
  subsequent soft resets occur after drain. Startup waits on the read-only
  shell `ticks` output, not private initialization state.
- Separated host AW-first/W-first transfers alternate; host B/R are held for
  nine/eleven clocks. Complete VALID/payload stability monitors cover both host
  and external data channels plus supplemental internal interfaces. Independent
  public host handshake counters require one AW/W/B per write, one AR/R per
  read and no unsolicited responses. Final interface/scoreboard drain, coverage
  counts, protocol-fault checks and a 500,000-clock watchdog gate success.

### Explicit read-only hierarchy dependency

The wrapper intentionally exposes only IRQ in addition to buses. Supplemental
monitors alias the nested shell's **output/interconnect wires**, all under
`top.shell`, read-only:

| Aliases | Observed shell interface |
| --- | --- |
| `status`, `pending`, `ticks`, `protocol_fault` | Shell output wires |
| `cq*` / `cr*` | `host_req_*` / `host_rsp_*` |
| `sq*` / `sr*` | `system_req_*` / `system_rsp_*` |
| `load_*`, image metadata | Loader request/result and image wires |
| `fq*`, `ivalid/iready/ins/ifault` | Fetch and instruction wires |
| `mq*` / `mr*` | Memory request/response wires |

These preserve conservation and exact tags without probing child-private state,
ownership registers, HLS registers or RAM. No hierarchical drivers, force/release,
RAM writes, or additional DUT component instantiations exist. Host/data checks
remain primary, but this is intentionally not black-box-only verification.
Interconnect renaming can require alias updates even if public ports stay stable.

## Preparation and isolated run

Use the default generated HLS RTL/assets and manifest from
[run_modular_smoke.sh](../../scripts/run_modular_smoke.sh). Do not run concurrent
source/HLS writers. The default artifact directory is not the relocated image:
prepare the DDR image separately with
[build_modular_sentinel.py](../../scripts/build_modular_sentinel.py), using
`--output-dir build/modular_sentinel_ddr --data-base 0x60000000`, compiler
`--compiler /usr/bin/clang` and linker `--linker /usr/bin/ld.lld`. Run that Python
with `env -u LD_LIBRARY_PATH -u LD_PRELOAD /usr/bin/python3 -I`. Preparation may
build a missing image; **the Tcl never builds, repairs or regenerates inputs**.
The existing DDR image was present and passed read-only checking for this run;
no preparation rebuild was needed.

After creating the ignored output directory, source
[setup-env.sh](../../scripts/setup-env.sh) with `pipefail` disabled, then restore
`pipefail` and run Vivado synchronously in that **same shell invocation**. Use
Vivado batch `-source tests/rtl/run_modular_kv260_sentinel.tcl`, explicit
`-log build/modular_kv260_sentinel/vivado.log` and
`-journal build/modular_kv260_sentinel/vivado.jou`, with an external **900-second**
timeout. The flow creates only its isolated behavioral project under the ignored
build directory's `modular_kv260_sentinel` subdirectory.

The Tcl deletes old PASS evidence **before** checking prerequisites. Required
child-only sanitized Python calls perform the builder's `--check` with explicit
DDR output directory, base, compiler and linker, and the default HLS manifest's
`--check`. Metadata is additionally checked for the exact sentinel addresses,
four lanes, result, transaction counts, retirement/image length and valid bounds.
There is no unchecked fallback or rebuilding branch.

The project is recreated, all checked generated Verilog is freshly staged with
its `.dat` assets, and the real wrapper, top and all five dependencies are added.
Initialization data is also copied to XSim's runtime directory. The DDR hex is
staged under the testbench's expected filename, `modular_sentinel.hex`. Waves
include the wrapper, shell and physical children. Success requires both
`test_pass == 1` and a **fresh marker with exact token**
`MODULAR_KV260_SENTINEL_PASS`; only then does Tcl print
`MODULAR_KV260_SENTINEL_TCL_PASS`. Missing/stale inputs, compilation/elaboration,
fatal/watchdog/early finish, or a missing/incorrect marker exit nonzero. The
manifest is a source/artifact freshness snapshot, not tool attestation, and does
not authenticate handwritten wrapper RTL (which is directly compiled here).

## Verified result: Vivado/XSim 2026.1, 2026-10-17

**PASS**, actual synchronous run, Vivado exit **0**, approximately **13 seconds**
within the 900-second bound. Artifact and manifest checks passed (12 source
snapshots / 11 generated assets / 36 HLS ports). Both launch markers, final
simulation marker, `test_pass` and Tcl marker passed. Image: **7 words**, entry
zero, first-store retired count **3**, DDR base **0x60000000**.

| Quantity | Final result |
| --- | ---: |
| Images / launches / epochs | 2 / 2 / 1, 2 |
| Internal requests / responses | 24 / 24 |
| Fetches / instructions | 14 / 14 |
| Retired instructions per launch / first-store snapshot | 7 / 3 |
| AXI4 AR / R | 8 / 8 |
| AXI4 AW / W / B / commits | 16 / 16 / 16 / 16 |
| AXI4 AW-first / W-first | 8 / 8 |
| AXI4 AW / W / AR stall clocks | 80 / 80 / 56 |
| Loader commands / results / host command ACKs | 25 / 25 / 25 |
| Busy loader / missing-word COMMIT rejections | 6 / 1 |
| Busy staging rejections / partial-strobe writes | 6 / 28 |
| Inherited high-loader / additional outside-board / in-aperture rejections | 2 / 20 / 5 |
| Host writes / reads | 135 / 169 |
| Host AW / W / B | 135 / 135 / 135 |
| Host AR / R | 169 / 169 |
| Host AW-first / W-first | 68 / 67 |
| Physical clocks / logical ticks | 69,437 / 260 |
| Loader-response / instruction stall clocks | 0 / 0 |
| External word at 0x60000000 / 0x60000004 | 0x00001123 / 0x00001123 |

For image length `N`, loader commands total `2*(N+2)+7`. These clocks/ticks are
test-sequence observations, not performance measurements. The only simulation
warning was the inherited nonfatal compiler `LIBRARY_PATH` warning.

Local ignored evidence: [Vivado log](../../build/modular_kv260_sentinel/vivado.log),
[simulation log](../../build/modular_kv260_sentinel/project/modular_kv260_sentinel.sim/sim_1/behav/xsim/simulate.log),
[PASS marker](../../build/modular_kv260_sentinel/project/modular_kv260_sentinel.sim/sim_1/behav/xsim/modular_kv260_sentinel.PASS).
The same simulator directory contains the WDB and freshly staged runtime assets.

## Limits — no deployment or PS runtime claim

This is connected behavioral RTL simulation at the **physical board wrapper
boundary**, with a finite two-word external slave. It does not simulate ARM,
SmartConnect, PS DDR, PLLs, Linux, reserved-memory ownership, caches/coherency,
GIC/IRQ delivery or board firmware. The wider configured DDR window is real RTL,
but this sentinel accesses only its first two words; this run is not an exhaustive
DDR-window rejection test. Control decode negatives are selected, not exhaustive.

No HLS regeneration, arbitrary ELF support, software loader/runtime, exhaustive
ISA/AXI proof, multiwarp overlap, CDC, busy hard-reset recovery, synthesis,
implementation/timing qualification, bitstream, hardware export, SSH, board access
or deployment was performed. The fixed compiled sentinel contract and serialized
single-clock experimental engine remain. Loader-result/instruction stalls are
counted but not forced. A passing wrapper sentinel supersedes neither platform
timing evidence nor any outstanding runtime/legacy correctness work.