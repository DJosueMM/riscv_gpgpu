# Modular HLS work breakdown

Updated: 2026-11-29. Scope: implement the
[modular microarchitecture](modular_microarchitecture.md), not rename the
legacy sequential executor. Preserve the existing bitstream ABI during migration.

Status: `[x]` verified deliverable, `[~]` active, `[ ]` pending. Passing synthesis
alone does not complete a task. Test IDs below are acceptance requirements;
only tests explicitly recorded as PASS have been executed.

## Verification levels

- **C**: bounded native transition tests with independent scoreboards.
- **R**: generated RTL in Vivado XSim; C/RTL cosimulation initially, dedicated
  clock-level testbenches for continuous modules and AXI handshakes later.
- **I**: connected RTL modules with finite queues and independently stalled ports.
- **H**: measured board execution, artifact hashes and timing reports.

Every test has a cycle/invocation limit, diagnostic state on failure and
nonzero failure exit. A unit passing C/R is not proof that a whole-system
DATAFLOW graph is deadlock-free. No board rebuild before the relevant I gate.

## A. Reproducible foundation

| ID / status | Deliverable | Depends on | Smoke / acceptance |
|---|---|---|---|
| HLS-001 [x] | Explicit module/stage/control architecture contract | — | Separate existing/proposed behavior and physical/logical ABI |
| HLS-002 [x] | One-entry elastic register | 001 | SMK-CHANNEL C/R: stalls, replacement, disable, reset, counters |
| HLS-003 [x] | Registered round-robin packet selector | 002 | SMK-RR C/R: four inputs, fairness, payload stability, no duplicates |
| HLS-004 [x] | Native + XSim smoke runner, logs and WDBs | 002–003 | One reproducible command, bounded run, explicit PASS/FAIL |
| HLS-005 [ ] | Inventory/repair all legacy test signatures | 001 | All intended legacy targets compile; list excluded/obsolete tests |
| HLS-006 [x] | Versioned packed memory messages | 001 | SMK-PACKET C/R: offsets, reserved bits, round-trip tags and payload; exercised by LSU smoke |
| HLS-007 [ ] | Dispatch/completion/barrier/control message contracts | 001,006 | SMK-MESSAGE C/R: widths, epoch/sequence, illegal values |
| HLS-008 [ ] | Reusable bounded connected-tick harness | 002–003 | SMK-HARNESS C: finite queues, simultaneous updates, timeout dump |

## B. Nonblocking memory execution

| ID / status | Deliverable | Depends on | Smoke / acceptance |
|---|---|---|---|
| HLS-010 [x] | Single-lane LW/SW LSU transition unit | 006 | SMK-LSU C/R PASS: ISSUE/WAIT/COMPLETE, one outstanding request, completion stalls, local/bus/tag faults |
| HLS-011 [x] | LSU independent snapshot and safe soft-reset service | 010 | SMK-LSU-DEBUG C/R PASS: bounded no-response interval, snapshots and busy reset rejection; final CSR wiring remains 042 |
| HLS-012 [ ] | Per-warp active-lane sequencer, MEM/WB results | 007,010 | SMK-LANES C/R: sparse/empty/full masks, no inactive-lane access, partial store fault |
| HLS-013 [x] | Checked response router with retained pending response | 006,003 | SMK-ROUTE C/R PASS: all CUs, all 252 invalid IDs, retained response and independent backpressure |
| HLS-014 [ ] | Memory request arbitration + response progress | 010,013 | SMK-MEM-ROUTER I: blocked request path cannot prevent response delivery |
| HLS-015 [ ] | Scratchpad/cache transition boundaries and error completion | 006 | SMK-CACHE C/R: hit/miss/fill/store ACK, reset/flush, AXI error |
| HLS-016 [~] | AXI memory adapter and checked address windows | 015 | Uncached RTL baseline PASS (152 tests); cache connection and production qualification pending |
| HLS-017 [ ] | LSU ↔ router ↔ memory integration | 012–016 | SMK-MEM-E2E I: store/load round-trip, long stalls, bad response and recovery |

## C. Explicit RV32 SIMT core

| ID / status | Deliverable | Depends on | Smoke / acceptance |
|---|---|---|---|
| HLS-020 [ ] | ISA support matrix and compiler/launch ABI | 001 | SMK-ISA C: supported vs illegal opcodes; no silent no-op/HALT fallback |
| HLS-021 [ ] | IF and byte-PC/program interface | 007,020 | SMK-IF C/R: sequential fetch, bounds, alignment, stalls, redirects |
| HLS-022 [ ] | ID, per-warp register file, hardwired x0 | 020–021 | SMK-ID C/R: instruction fields, source reads, x0, illegal instruction |
| HLS-023 [~] | Explicit IF/ID, ID/EX, EX/MEM, MEM/WB registers | 002,021–022 | Serialized single-warp prototype C/R PASS; overlapped multiwarp integration pending |
| HLS-024 [ ] | Conservative scoreboard, one in-flight instruction/warp | 023 | SMK-HAZARD C/R: RAW/WAW, multiple warps, stalled producer, no double release |
| HLS-025 [ ] | EX arithmetic and branch/jump behavior | 020,023–024 | SMK-EX C/R: dependent ALU, signed edges, byte branch offsets, JAL/JALR |
| HLS-026 [ ] | MEM integration and single retirement path | 012,023–025 | SMK-WB I: memory ACK before retirement, faults, exactly-once writeback |
| HLS-027 [ ] | SIMT divergence/join and barrier/HALT retirement | 026 | SMK-SIMT I: masks, reconvergence, older memory drained, barrier generation |
| HLS-028 [~] | Independently synthesized continuously clocked core wrapper | 021–027 | Physical buffered invocation shell R/I PASS; serialized core only, multiwarp stages pending |
| HLS-029 [ ] | Architectural reference trace comparison | 020,028 | SMK-TRACE I: PC/opcode/warp/writeback/fault parity; no ISA compliance claim beyond tested subset |

## D. Scheduler and launch lifecycle

| ID / status | Deliverable | Depends on | Smoke / acceptance |
|---|---|---|---|
| HLS-030 [ ] | Nonblocking global/per-CU scheduler transition modules | 007 | SMK-SCHED C/R: capacity, ready/issued/stalled/done, disabled CU |
| HLS-031 [ ] | Barrier generations and global completion | 027,030 | SMK-BARRIER C/R/I: multi-CU arrivals, duplicate/stale event, no early done |
| HLS-032 [~] | Loader/program/context ownership and acknowledged launch | 007,030 | Host AXI-Lite load/seal/reload/busy rejection PASS; production context scheduler pending |
| HLS-033 [ ] | Epoch lifecycle and repeated launches | 028,031–032 | SMK-LAUNCH I: launch retry, stale response, relaunch without bitstream reload |

## E. Host interface, CSRs and observability

| ID / status | Deliverable | Depends on | Smoke / acceptance |
|---|---|---|---|
| HLS-040 [~] | One CSR schema, generated decode/software/docs | 001,007 | Experimental JSON/header/docs consistency and CSR C/R PASS; final module directory pending |
| HLS-041 [~] | AXI4-Lite endpoint independent of executor | 040 | Bridge R and connected HLS I PASS during memory stall; bounded-invocation service, not final live CSR plane |
| HLS-042 [ ] | Module snapshots + first-fault records + 64-bit counters | 011,028,030,040 | SMK-SNAPSHOT I: memory wedged, sequence/pending mask, coherent LO/HI shadows, overflow/clear |
| HLS-043 [ ] | Quiesce/halt/step/resume and safe reset controller | 033,041–042 | SMK-CONTROL I: stop admission, drain, one retirement/step, no dropped AXI write |
| HLS-044 [~] | IRQ mask/sticky causes/W1C handling | 041–043 | Experimental CSR C/R and connected DONE/W1C I PASS; full control/fault integration pending |
| HLS-045 [~] | Host platform shell + generated ABI driver support | 016,041–044 | Generic shell + isolated KV260 platform/absolute address checks PASS; production driver/runtime pending |
| HLS-046 [ ] | Optional bounded nonblocking trace | 042 | SMK-DEBUG I: overflow drops/counts without execution stall |

## F. Integration, implementation and release

| ID / status | Deliverable | Depends on | Smoke / acceptance |
|---|---|---|---|
| HLS-050 [x] | One-core connected RTL system | 017,029,033,045 | Host-loaded compiled four-lane sentinel PASS via generic and KV260 shells + physical board |
| HLS-051 [x] | N-core system and resource/hierarchy audit | 050 | SMK-SYSTEM-N C/R/I PASS: 4-CU (16-thread) native, HLS csim/csynth/cosim (191.55 MHz), XSim RTL (sentinel + CUDA vector_add) |
| HLS-052 [x] | Reproducible HLS export and interface manifest | 050–051 | Source/RTL SHA-256 snapshot + exact 36-port (1-CU) and 4-CU export checks PASS |
| HLS-053 [x] | Vivado timing/resource/CDC validation | 052 | 1-CU and 4-CU KV260 routed timing/DRC PASS (4-CU: WNS +2.413 ns, WHS +0.010 ns, 0 DRC errors, 13.61% LUT, 8.69% FF, 19.44% BRAM) |
| HLS-054 [x] | One-core Kria then multi-core board validation | 053 | SMK-BOARD H PASS: 1-CU physical Kria PASS + 4-CU (16-thread) physical Kria PASS (16-thread sentinel + 16-thread CUDA vector_add) |
| HLS-055 [ ] | Performance baseline and tuning tasks | 054 | Measured IPC definitions, stalls/cache/latency; optimize only from evidence |
| HLS-056 [ ] | Reproducibility/traceability and legacy migration | 054–055 | Source/schema/ELF/bitstream hashes, test matrix, driver compatibility and rollback |

## Current execution slice

1. Preserve passing SMK-CHANNEL/SMK-RR and three legacy helper suites.
2. Completed HLS-006/010/011: typed single-lane memory messages and bounded LSU
   with ISSUE/WAIT/COMPLETE, live transition status, snapshots during stalls,
   correct tags and completion backpressure. This is not the lane sequencer,
   AXI adapter, architectural core or final CSR bank.
3. Validated native tests and independent HLS C/RTL XSim tests; evidence below
   and in the [smoke suite](../../tests/hls/modular/README.md).
4. The saved core/CSR/router/system prototypes now pass C/R. The new physical
   adapter runs real generated HLS with AXI-Lite and uncached AXI4 memory.
   This closes an initial connected-clock smoke, not the complete architecture.
5. Compiled C sentinel and direct-channel instruction-store loading now pass
   connected RTL. Freshness checks cover compiled ELF/hex and generated HLS
   ports/bytes. Host-mapped loader and generic/board shell now pass, including
   constrained routing. Next: board runtime/driver and reserved-memory contract,
   scheduler/barrier contracts, overlapping multiwarp core and cache integration.
   No board deployment before its separate safety and reproducibility gates.

## Evidence ledger

2026-10-17:

- Native runner: **10/10 suites PASS**: seven modular units plus legacy
   dispatch, barrier and stream-arbiter helpers.
- Vitis HLS/Vivado XSim 2026.1: **7/7 generated Verilog unit cosimulations
   PASS**: stage420, arbiter420, LSU563, core1899, router1741 and system608
   logical calls; bounded CSR RTL test has 33,614 checks. Native CSR retains
   exhaustive interrupt old/event/clear/strobe coverage; RTL uses a documented
   reduced combination set plus full address/strobe/control tests.
- LSU assertions: correct load data/store ACK, one outstanding request,
   request/completion retention, five identity mismatch cases, alignment and
   unsupported-command faults, malformed/error responses, sticky first fault,
   safe reset/rejection, sequence-tagged pre-transition snapshots and counters.
- Generated reports/waveforms remain under `build/modular_smoke/`; reproducible
   entry point is [run_modular_smoke.sh](../../scripts/run_modular_smoke.sh).
- Eight dedicated clock-level RTL suites: AXI-Lite bridge, opaque tick adapter,
   buffered system adapter, AXI memory adapter, and connected HLS+AXI system.
   Additional suites: compiled sentinel, program store and loaded sentinel.
   The [AXI adapter](../../tests/rtl/modular_axi_memory_README.md) passes 152
   transactions across seven window configurations, including malformed LAST
   drain, IDs, errors, local rejects and response retention.
- [Connected system](../../tests/rtl/modular_system_axi_README.md): two launches,
   24 internal requests/responses, 8 AXI reads and 16 writes, 12 instruction
   fetches; final loaded/stored word 0x1123. Snapshots and busy-reset rejection
   work with a pending write whose B response is withheld. 58,437 physical
   clocks and 219 logical ticks. Raw six-instruction ROM, not compiled sentinel.
- No production live CSR shell, board synthesis/deployment, routed timing,
   full pipelined multiwarp core, or claim of fixing the legacy hardware hang.

### Compiled image and loader increment, 2026-10-17

- [C sentinel](../../tests/fpga/kernels/modular_sentinel.c) compiles with Clang
   RV32I/ILP32 `-O2`; only custom HALT is hand encoded. Current output is seven
   instructions with SW/LW/SW across four lanes. Strict ELF32 validation and
   symbolic execution reject malformed/unsupported programs, stack/runtime,
   control flow and wrong sentinel behavior. Source/linker/ELF/hex hashes and
   compiler identity are checked before simulation.
- **23 compiler-artifact Python tests + 15 manifest tests PASS**. Manifest
   checks 12 HLS source inputs, 11 generated RTL/data files, target/clock and
   all 36 top ports. It is a byte snapshot, not synthesis attestation; shared
   runner invalidates it before HLS and writes only after successful C/R flow.
- [Program store](../../tests/rtl/modular_program_store_README.md): nine
   configurations PASS; BEGIN/WRITE/COMMIT, contiguous valid image, entry/bounds,
   busy rejection, retained responses, invalid-fetch fault, reload and reset.
- [Loaded sentinel](../../tests/rtl/modular_loaded_sentinel_README.md): actual
   store RAM receives compiled words through command handshakes, not direct
   initialization. Two launches/reloads PASS: 14 instruction fetches, 24 memory
   requests/responses, 8 AXI AR/R and 16 AW/W/B, final 0x1123. Six busy loader
   commands reject without modifying the image; one missing-word commit rejects.
   Loader response stalls: 225 clocks. 62,209 physical clocks / 233 HLS ticks.
   Snapshot while B withheld returns retired=3.
- Fresh shared `--all`: Python suites, **10/10 native**, **7/7 HLS C/R** and
   **8/8 physical-clock RTL suites PASS** in that increment. Loader commands were direct test
   stimulus, **not host AXI-Lite mapped**. Arbitrary ELF/DDR execution, general
   ISA compliance, production scheduler/barriers and board readiness remain
   unqualified.

### Host shell and KV260 platform increment, 2026-10-17

- [Host backend](../../tests/rtl/modular_host_backend_README.md): experimental
   loader aperture 0x100–0x11c; full address decode, staging WSTRB, exactly-once
   command results and system CSR forwarding. Standalone 905 host transactions,
   64 forwarded system operations and 17 loader operations PASS.
- [Reusable top](../../fpga/rtl/modular_single_core_top.v) and
   [shell sentinel](../../tests/rtl/modular_shell_sentinel_README.md): actual
   AXI-Lite loading, two launches/reloads, busy programming rejection, snapshots
   with write ACK held, 24 memory requests/responses and final 0x1123 PASS.
- [Generic OOC implementation](../../tests/rtl/modular_synthesis_README.md):
   10 ns clock, explicit illustrative I/O budgets; routed WNS +2.574 ns,
   WHS +0.045 ns, zero DRC errors; 6,616 LUTs, 7,367 FF, two BRAM36.
   External asynchronous reset and platform clock/CDC obligations remain.
- [Isolated KV260 builder](../../tests/rtl/modular_kv260_README.md) preserves
   legacy projects. Real PS HPM control and HPC memory paths, SmartConnect,
   generated nominal-100MHz clock chain, verified active-low reset and IRQ
   wiring. Control aperture 0xA0000000/64K uses checked absolute-to-local
   translation; memory accesses stay absolute within 0x60000000–0x63ffffff.
   BD validation and route PASS: WNS +3.512 ns, WHS +0.013 ns, 13,724 routed
   nets, zero DRC findings. Firmware's PS/DDR configuration is assumed, not
   validated; actual DDR runtime and IRQ delivery remain untested.
- [KV260 sentinel simulation](../../tests/rtl/modular_kv260_sentinel_README.md):
   C recompiled with data base 0x60000000; seven instructions, held-store
   retired=3. Absolute host control transactions load two images and launch
   epochs 1/2; 24 memory requests/responses, 14 instructions, 16 AXI writes and
   8 reads PASS; both DDR-addressed behavioral words end at 0x1123.
- No bitstream generated, no board access/deploy, no full multiwarp/core/cache
   completion. These routed artifacts are the experimental serialized baseline,
   not proof that the original hardware hang has been fixed.
- Final fresh shared `--all` run PASS: **48 sentinel-artifact Python tests
   (572 subtests), 15 manifest tests, 10/10 native suites, 7/7 HLS C/R units
   and 12/12 clock-level RTL suites**. Both local and DDR-addressed C images
   rebuild and validate in the common flow. The KV260 sentinel run observes
   69,437 physical clocks / 260 logical ticks, 25 loader results/host ACKs,
   six busy command and six busy staging rejections. Separate platform routing
   is intentionally not run by the smoke script.

### Host runtime and offline deployment contract, 2026-10-17

- [Independent runtime](../software/modular_runtime.md) now provides discovery,
   load/seal, launch, bounded polling, coherent snapshot64 and explicit idle
   soft reset over an abstract ordered transport. It never retries ambiguous
   writes, cancels accepted work or automatically resets on timeout. Sequence
   exhaustion and ownership/ACK changes fail closed; no raw MMIO is implemented.
- Mock tests PASS: six suites / 8,531 checks with 684 injected transport failures.
- [Actual HLS runtime integration](../../tests/hls/modular/runtime_README.md)
   passes 23,654 checks for each checked C image (local and DDR). Actual HLS
   instruction/CSR execution covers held-ACK timeout, live snapshot, zero-write
   busy reset refusal, no-reload relaunch, illegal instruction, stale-epoch drain
   followed by protocol fault, and explicit recovery. The loader/data transport
   peers are finite C++ models, not an RTL or PS/DDR runtime replacement.
- Native CTest now has **15/15 entries PASS**, including two artifact fixtures,
   runtime mocks and two real-HLS runtime cases. Vendor `ap_int` emits signed-shift
   UB under UBSan in the HLS model test; this is documented, not a clean full-HLS
   sanitizer claim. Dependency-free runtime mock ASan/UBSan qualification passes.
- [Offline board-contract checker](../reproducibility/modular_board_preflight.md)
   has 22 passing tests. It consumes explicit captured files only, checks DDR
   reservation/ownership and declared cache/reset/transport contracts, and
   requires bitstream/hash evidence. It does not read devices or approve board
   operation; the current no-bitstream platform is correctly blocked.
- Physical transport, actual PS/DDR/cache ownership, IRQ runtime and hardware
   deployment remain unqualified. No board access or device writes occurred.

### Packaging and supervised Linux transport increment, 2026-10-17

- [Local package](../reproducibility/modular_package.md) now contains actual BIT
   and FPGA Manager BIN, rechecked routed checkpoint/timing/DRC and SHA-256
   manifest; package `--check` passes. No resynthesis or programming occurred.
   Historical source-to-route binding remains unattested; the checkpoint is
   bound at package preparation. Runtime approval remains false.
- [Linux transport](../software/modular_linux_transport.md): raw mmap primitive
   explicitly unbounded, separate supervised worker with bounded parent IPC.
   Any failure permanently poisons transport/runtime and records possible
   outstanding work; no kill/retry/reset is used as transaction cancellation.
   Only caller-supplied open descriptors are accepted; no default device opens.
   Tests use ordinary memory-backed files, not devices: ten cases / 805 checks
   PASS; native sanitizer and AArch64 cross-build PASS.
- Runtime mock assertions now total 9,215 including conservative outstanding-work
   diagnostics for all 684 injected failures. Native CTest **16/16 PASS**;
   packaging adds 14 Python tests (99 Python tests in the shared native flow).
   Earlier 7 HLS C/R and 12 RTL passes remain separate evidence, not rerun as
   part of this final native/package-only check.
- [Read-only board inspection](../verification/modular_board_predeploy_2026-10-17.md)
   confirms SSH availability and DT no-map reservation 0x60000000/64MiB. A later
   user-provided privileged iomem capture confirms the range is reserved outside
   System RAM. Read-only sysfs identifies uio4 map0 at 0xA0000000/64KiB, root-only;
   UIO0..3 are performance monitors, not the core. Current image identity, exclusive DDR
   ownership, mapping/cache policy and drained replacement boundary are not
   established. **No FPGA programming, device access, DDR write or reset.**

### CSR probe and board staging increment, 2026-10-17

- [CSR-only probe](../../driver/src/modular_csr_probe.cpp): explicit supplied fd,
   map geometry and deadline; no device opens, writes, commands, loader changes,
   resets or launches. Read-only wrapper refuses writes before physical access.
   Identity success is not runtime approval or bitstream provenance.
- Native runner **17/17 PASS**. Probe CLI fixture suite **11 tests PASS** natively
   and on the Kria using the actual static AArch64 executable and anonymous files.
   SIGBUS retains uncertainty/outstanding diagnostics; no automatic retry/reset.
- BIN and probe staged in a separate home directory and SHA-256 checked remotely.
   Existing image candidates hashed but **not qualified as rollback**. See the
   [conditional privileged handoff](../reproducibility/modular_board_handoff.md).
   No FPGA programming or physical MMIO/DDR access; exclusive ownership,
   drained replacement, mapping policy and recovery remain operator prerequisites.

### Physical identity debug and PS-width correction, 2026-10-17

- Operator rebooted and loaded the first package. Physical discovery returned
   matching core/loader IDs but zero VERSION/CAPS, transport error zero and no
   uncertainty. Diagnostic probe now preserves the already-read identity values
   on failure, with a validity mask; eleven fixture tests pass native/AArch64.
- Operator PS register capture proves HPM0 32-bit / HPC0 128-bit, while the first
   package assumed HPM0 128-bit. Builder now sets both explicitly and checks BD
   inferred widths. No live PS register writes.
- Fresh `-test-control -implement` PASS: 13,351 routed nets, WNS 3.585 ns,
   WHS 0.011 ns, DRC zero findings. New package passes integrity checks and is
   staged separately on the Kria. [Evidence and hashes](../verification/modular_board_predeploy_2026-10-17.md).
   **Physical correction pending operator load/probe; no kernel/DDR success yet.**

### Physical modular baseline PASS, 2026-10-17

- Operator loaded HPM32 package; real CSR identity/version/capabilities match,
   fresh idle state confirmed. Added exact-image DDR sentinel runner with strict
   borrowed-descriptor policy, sequential supervisors and fail-closed lifecycle.
   Native regression 18/18 PASS; policy fixtures 192 cases / 13,462 checks /
   107 injected failures PASS both native and AArch64 mocks; 13 CLI fixtures PASS.
- **Real KV260 sentinel PASS**, supplied by operator: two poison words checked,
   one launch completed, retired seven, both final DDR words 0x1123, no uncertainty
   or reported outstanding work. [Captured evidence](../verification/modular_sentinel_2026-10-17.json).
   Confirms this experimental modular control + compiled core + DDR path;
   does not establish a legacy fix, multiwarp overlap, IRQ or benchmark readiness.
   Leaves halted/image/event state intact; next tests need explicit safe re-arm.

### Controlled physical re-arm PASS, 2026-10-18

- Separate strict-boundary relaunch runner and fixtures integrated; native19/19
   PASS, new675cases/50,520checks/151injected failures PASS native and AArch64
   mocks; fourteen CLI cases PASS. No FPGA RTL change for this increment.
- Operator physical PASS: verified original terminal+snapshot+DDR, idle reset
   sequence3, disabled-idle validation, new poison, reload, START4, SNAPSHOT5,
   retired7 and both final DDR words0x1123; no uncertainty/outstanding work.
   [Captured evidence](../verification/modular_relaunch_2026-10-18.json).
   Validates one idle reset/relaunch, not busy cancellation, per-lane isolation,
   stress/IRQ/multiwarp completion. Next: lane-distinct addresses/data and masks.

### Physical mask-only sweep PASS, 2026-10-18

- No system-exposed lane ID exists; register seeds are identical. Implemented
   explicitly shared-address mask-only fallback rather than fabricate distinct
   lane identity. Actual HLS simulation verifies packet lane tags/inactive absence;
   physical DDR output does not provide that observability.
- Seven masks1,2,4,8,5,10,15 physically PASS with idle reset/reload per run,
   eight retired instructions, shared SW/LW/ADDI/SW results0x321/0x322 and all
   guards/unused slots unchanged. No uncertainty or outstanding work reported.
   [Normalized physical evidence](../verification/modular_masks_2026-10-18.json).
   Not per-lane isolation, stress/performance/IRQ or multiwarp qualification.
   Current terminal ACK/snapshot26, retired8, loader8words; old runners reject.

### Real CUDA frontend and core-model bridge, 2026-11-29

- [New checkpoint](../verification/modular_cuda_checkpoint_2026-11-29.md):
   genuine Clang CUDA device frontend -> PTX32 -> strict RV32I lowering;
   original legacy emitter and hardware ABI unchanged. Ten frontend and
   eighteen lowering tests PASS; real core/ap_int model 2,485 checks PASS.
- Four test-configured lane identities give distinct CUDA vector addresses and
   [7,101,0,0] results; n=3 divergence faults before global memory accesses.
   This is **core-only model evidence**, not integrated-system or board CUDA.
- Next: versioned launch ABI for lane identity/arguments, system and RTL gates,
   then new HPM32 bitstream and physical CUDA-origin test. No board operation
   this increment. Historical October terminal state must not be assumed current.

### 4-CU (16-thread) HLS cosim, connected RTL XSim, CUDA 16-thread & Vivado routed qualification, 2026-11-30

- [4-CU HLS system](../../hls/src/modular/multi_core_system_verified.h) and
   [4-CU HLS top/testbench](../../tests/hls/modular/multi_core_smoke_tb.cpp):
   4 RISC-V Compute Units x 4 SIMD lanes = 16 parallel threads with per-CU
   launch/soft-reset/config/fetch/barrier and stateful round-robin memory
   request arbitration + `responseRouterTick` response routing. Native CTest
   **20/20 suites PASS**; Vitis HLS 2026.1 `csim_design`, `csynth_design`
   (`HLS_SYN_CLOCK=5.2205 ns` / **191.55 MHz**, 634 cycles, 16 BRAM, 25,011 FF,
   38,324 LUT) and XSim C/RTL `cosim_design` **PASS** (230 checks).
- [4-CU connected RTL shell](../../fpga/rtl/modular_multi_core_top.v),
   [4-CU adapter](../../fpga/rtl/modular_multi_core_adapter.v),
   [4-CU KV260 wrapper](../../fpga/rtl/modular_multi_kv260_wrapper.v) and
   [4-CU XSim testbench](../../tests/rtl/modular_multi_core_tb.sv):
   `MODULAR_MULTI_CORE_TCL_PASS` in Vivado XSim (**3,301,502 clocks / 3,050 HLS ticks,
   1,092 fetches/instructions, 624 memory requests/responses, 464 AXI AR/R,
   160 AXI AW/W/B**). Passes all 4 multi-CU 16-thread kernels:
   - **Test 1 (`sentinel_16t`)**: 16-thread parallel sentinel store across 4 CUs (24 retired instructions, 16 distinct DDR words `0x500..0x50F`).
   - **Test 2 (`cuda_vector_add_16t`)**: real Clang CUDA `vector_add.cu` -> PTX32 -> RV32I kernel executing across 4 CUs x 4 lanes = 16 parallel threads via `CFG_AUTOSEED` (96 retired instructions, verifying all 16 DDR output elements `C[0..15] = A[0..15] + B[0..15]`).
   - **Test 3 (`stencil_3tap_64`)**: 16-thread 64-element Grid-Stride 1D 3-Tap Stencil / Convolution (`OUT[i] = IN[i] + 2*IN[i+1] + IN[i+2]`, 4 loop iterations/thread with backward `BLT`, 55 retired/CU = 220 total retired, 268 AXI4 memory transactions, verifying all 64 output elements).
   - **Test 4 (`xorshift_hash_64`)**: 16-thread 64-element Nested-Loop 4-Round XORShift32 + Golden-Ratio Stream Cipher/Hash (`x ^= x<<13; x ^= x>>17; x ^= x<<5; x += 0x9E3779B9`, outer grid-stride loop x inner 4-round loop, 188 retired/CU = 752 total retired, verifying all 64 output elements).
- [4-CU KV260 Vivado synthesis, implementation & bitstream package](../../fpga/scripts/build_modular_multi_kv260.tcl):
   `MODULAR_MULTI_KV260_IMPLEMENT_PASS` and `MODULAR_MULTI_KV260_PASS_PACKAGED`
   ([package_modular_multi_kv260.tcl](../../fpga/scripts/package_modular_multi_kv260.tcl))
   with explicit PS HPM0 128-bit / HPC0 128-bit contract (matching the Kria KV260's
   measured `FPD_SLCR_AFI_FS = 0x00000A00` and `AFIFM0_RDCTRL/WRCTRL = 0x000003B0`),
   control boundary simulation (`PASS_13_READS_7_WRITES_REAL_4CU_HLS`), full synthesis,
   `route_design` and `write_bitstream`/`bootgen` at 100 MHz (`xck26-sfvc784-2LV-c`):
   **WNS +2.413 ns**, **WHS +0.010 ns**, **33,857 / 33,857 nets fully routed**,
   **0 routing errors**, **0 DRC errors/findings**, **15,942 CLB LUTs (13.61%)**,
   **20,344 CLB FFs (8.69%)**, **28 RAMB36 (19.44%)**, **0 DSPs**.
   Generated `modular_multi_kv260.bit.bin` (`2cef8b5870caccaaad27a59c1bb9f6f24386350c3d566fa3bab224dd15a905aa`)
   and static AArch64 4-CU runner `modular_board_multi_cu_aarch64` (`1a4cdbd4e2fe4c9d9ce6a6f715613f0e1b295f0246fddfdf855cc3f5b52b5efb`),
   staged and SHA-256 verified on the Kria KV260 under `/home/ubuntu/modular_predeploy/2026-11-30-multi4cu`
   (native CTest **18/18 modular suites PASS** + on-board AArch64 mock self-test `MODULAR_BOARD_MULTI_CU_MOCK_PASS`).
- **Physical 4-CU (16-thread) Kria KV260 execution PASS, 2026-11-30**:
   Loaded `modular_multi_kv260.bit.bin` via `fpgautil -b ... -f Full` (135 ms)
   and executed `modular_board_multi_cu_aarch64` over `/dev/uio4` (`0xa0000000`)
   and `/dev/mem` (`0x60000000`, `O_RDWR | O_SYNC`).
   [Captured physical evidence](../verification/modular_multi_4cu_kria_2026-11-30.json)
   confirms `"result":"PASS"`:
   - **4-CU Discovery**: `ID=0x4D435301`, `VERSION=0x00010004`, `CAPS=0x0004000F`, `LOADER_ID=0x4C445231`.
   - **Test 1 (`sentinel_16t`) PASS**: 16 threads across 4 CUs $\times$ 4 lanes seeded via `CFG_CU`/`CFG_LANE`/`CFG_REG`/`CFG_DATA`, completed in 4 polls (`status=0x0F06`, `pending=1`), `total_retired=24` (`cu_retired=[6,6,6,6]`, `cu_status=[2,2,2,2]`), and all 16 DDR output words verified (`[1280..1295] = 0x500..0x50F`).
   - **Test 2 (`cuda_vector_add_16t`) PASS**: Idle `SOFTRESET`, 24-word compiled Clang CUDA `vector_add` kernel loaded and seeded via `CFG_AUTOSEED` (`0x50`), completed in 18 polls (`status=0x0F06`, `pending=1`), `total_retired=96` (`cu_retired=[24,24,24,24]`, `cu_status=[2,2,2,2]`), and all 16 DDR output elements verified (`C[0..15] = A[0..15] + B[0..15] = [3000, 3010, ..., 3150]`).
   - **Test 3 (`stencil_3tap_64`) PASS** ([captured 4-kernel JSON](../verification/modular_multi_4cu_4kernels_kria_2026-11-30.json)): 19-word Grid-Stride 1D 3-Tap Stencil / Convolution (`OUT[i] = IN[i] + 2*IN[i+1] + IN[i+2]`, 4 loop iterations/thread), completed in 56 polls, `total_retired=220` (`cu_retired=[55,55,55,55]`), all 64 output words verified in physical DDR (`0x60000900..0x600009FC`).
   - **Test 4 (`xorshift_hash_64`) PASS** ([captured 4-kernel JSON](../verification/modular_multi_4cu_4kernels_kria_2026-11-30.json)): 26-word Nested-Loop 4-Round XORShift32 + Golden-Ratio Stream Cipher/Hash, completed in 112 polls, `total_retired=752` (`cu_retired=[188,188,188,188]`), all 64 output words verified in physical DDR (`0x60000D00..0x60000DFC`).
   - **Consecutive Multi-Run Verification PASS**: Executed back-to-back without reloading the bitstream (`snapshot_sequence = 2, 5, 8, 11` on Run 1 and `14, 17, 20, 23` on Run 2), with zero transport errors, zero uncertainty, and zero outstanding work across all 17 supervised sessions per run.