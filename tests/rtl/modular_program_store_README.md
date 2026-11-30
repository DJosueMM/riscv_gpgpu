# Standalone experimental instruction store

`modular_program_store` is host-neutral RTL, **not** the final AXI-Lite-mapped
loader. It is not wired into the engine, the smoke runner, a board design, or
the RTL manifest. No generated HLS sources are needed. This qualification is
behavioral simulation only; it makes no synthesis, RAM-inference, utilization,
timing, or hardware claims.

## Exact module interface

Parameters: `parameter integer WORDS = 256`,
`parameter [31:0] BASE_PC = 32'h00000000`.
All signals use one rising-edge clock, `aclk`.

| Direction | Port | Width |
| --- | --- | --- |
| input | `aclk`, `aresetn`, `engine_busy` | 1 each |
| input | `load_valid` | 1 |
| output | `load_ready` | 1 |
| input | `load_opcode` | 2 |
| input | `load_address`, `load_data`, `load_words` | 32 each |
| output | `load_rsp_valid` | 1 |
| input | `load_rsp_ready` | 1 |
| output | `load_rsp_error` | 2 |
| input | `fetch_req_valid` | 1 |
| output | `fetch_req_ready` | 1 |
| input | `fetch_req_address` | 32 |
| output | `instruction_valid` | 1 |
| input | `instruction_ready` | 1 |
| output | `instruction` | 32 |
| output | `instruction_fault` | 1 |
| output | `image_valid` | 1 |
| output | `entry_pc`, `image_words` | 32 each |

## Lifecycle and errors

Reset is active-low, asynchronously asserted, and **drained-only**: the caller
must first drain the engine and both request/response endpoints. Reset is not a
runtime cancellation mechanism. During reset all endpoint READY/VALID ownership
and published image metadata are gated off. Reset clears validity, publication,
and open-image state, never the RAM contents. The first programming operation
after reset must be BEGIN. A synchronous RAM write port has no reset.

Accepted requests have exactly one registered response. AXI-style error encoding
is `OKAY=0`, `SLVERR=2`, `DECERR=3`; code 1 is never emitted. Inputs are sampled
only on VALID/READY handshakes. Unused opcode operands are ignored.

| Opcode | Operation |
| --- | --- |
| 0 BEGIN | Clear all word-valid bits, unseal/open the image, clear `image_valid`, `entry_pc`, `image_words`. Does not erase RAM. Allowed on either an open or sealed image when idle. |
| 1 WRITE | Require an open image. Write `load_data` to aligned absolute byte address `load_address` in the capacity aperture; mark that word valid. Rewrites before sealing are legal. Data is opaque, with no compressed-instruction check. |
| 2 COMMIT | Require an open image, `load_words` in 1..WORDS, every word in that prefix written since BEGIN, and aligned `load_address` (entry) inside that prefix. Publish `image_valid=1`, `entry_pc=load_address`, `image_words=load_words`, and seal. |
| 3 | Invalid opcode: `SLVERR`, no effects. |

Error precedence is deterministic:

1. `engine_busy` or an already-owned instruction response: `SLVERR` for **any**
   opcode. Even a response consumed on this edge still owns its slot.
2. Invalid opcode: `SLVERR`.
3. Invalid static configuration: `DECERR`.
4. WRITE/COMMIT without an open image (including sealed): `SLVERR`.
5. WRITE misalignment or address outside capacity: `DECERR`.
6. COMMIT zero/excessive count: `SLVERR`; bad entry alignment/range: `DECERR`;
   missing prefix word: `SLVERR`.

All errors leave RAM, validity, open/sealed state, and published metadata
unchanged. In particular, failed COMMIT remains open. Successful COMMIT need not
include every written word; words beyond its prefix cannot execute. BEGIN
invalidates all earlier writes, preventing a truncated reload from reusing old
RAM contents. Entry is metadata only: it never rebases a fetch address.

The half-open capacity aperture is `[BASE_PC, BASE_PC + 4*WORDS)`, computed at
64-bit width. A nonpositive capacity, misaligned base, or end above 2^32 fails
closed for the entire configuration, even if a shorter prefix would fit.
An exclusive end **equal** to 2^32 is legal (last word at `0xfffffffc`). There
is no wrapping/aliasing into low addresses. COMMIT prefix arithmetic is also
widened, and its validity loop has a static capacity bound, not a host count bound.

## Ownership, arbitration, and fetch

There is one outstanding programming command including its retained response,
and independently one outstanding fetch including its retained response. No slot
supports consume-and-replace on the same edge; this intentionally allows bubbles.

- `load_ready = aresetn && !load_pending`. Busy/fetch ownership never hangs a
  programming request: the accepted command returns `SLVERR` with no effects.
- `fetch_req_ready = aresetn && !fetch_pending && !load_valid`. A simultaneous
  new load and fetch deterministically accepts **only the load**. Thus no
  incoming accepted fetch can conflict with a modifying command. The fetch must
  retain VALID/payload until later accepted.
- Priority is based on `load_valid`, even if a previous load response blocks
  `load_ready`. A host continuously asserting load VALID can starve fetch.
  Neither READY depends on the peer's READY; there is no local ready loop.
- A stalled programming response alone does **not** block fetch, nor does
  `engine_busy`. Once a rejected busy load deasserts VALID, fetch can proceed
  even before the load error response is consumed.
- An accepted fetch at an edge produces a registered instruction response in
  the following cycle (one-cycle synchronous read latency). There is no separate
  unowned pipeline stage. Its slot is owned through the response handshake.
- Uncommitted, misaligned, below-base, past-prefix, and invalid-configuration
  fetches are accepted normally but return `instruction_fault=1`,
  `instruction=0`. Valid fetches return the exact stored word and fault 0.
- Both response VALID signals and their payloads remain stable under stalls,
  irrespective of subsequent request payloads, busy changes, or activity on
  the other endpoint. Reset is the drained-only exception.

## Standalone qualification

From the repository root, in **one shell**: disable `pipefail`, source the
existing environment setup, enable `pipefail`, then invoke Vivado in batch with
`-source tests/rtl/run_modular_program_store.tcl`. Use an external process timeout
as well as the testbench watchdog (for example 180 seconds). Keep Vivado's log
and journal under the test's build directory, not at the repository root.
No existing runner is modified or needed.

The Tcl script deletes the previous PASS marker **before** project creation or
compilation, launches only this RTL/testbench, runs to completion, and requires
both `test_pass=1` and the exact newly written `MODULAR_PROGRAM_STORE_PASS` marker.
Fatal errors, watchdog expiry, early finish, missing/wrong markers, and Tcl/tool
errors fail qualification. The simulation watchdog is 2 ms of simulated time.

Nine independent public-port reference-model instances cover:

- Default 256-word, eight-word, non-power-of-two three-word, one-word, and
  exact-top-of-address-space capacities.
- Overflowing aperture, misaligned base, zero and negative capacities.
- Before-BEGIN access, empty and holed commits, invalid opcodes, zero/huge
  counts, every aperture edge, misalignment, and nonzero/last-word entries.
- Reverse writes, rewrites, seal protection, busy BEGIN/WRITE/COMMIT with no
  image changes, full images, smaller committed prefixes, truncated reloads,
  repeated replacement, and drained reset/reload without RAM reset.
- One-cycle latency, fault data zeroing, stalled good/fault instruction
  payloads, retained load errors/successes, endpoint request/response conservation,
  load/fetch priority, stalled-load priority, fetch-owned configuration rejection,
  same-edge instruction consumption plus BEGIN, and fetch during engine busy
  and while a programming error response is held.

Build evidence is isolated under the test's build directory. The simulator
prints per-case PASS lines and `MODULAR_PROGRAM_STORE_PASS`; successful Tcl
qualification additionally prints `MODULAR_PROGRAM_STORE_TCL_PASS`.

### Recorded result (2026-10-17)

Vivado/XSim 2026.1 behavioral qualification passed all nine configurations,
finishing at 38.430 us simulated time. Both the fresh marker and Tcl PASS check
succeeded. The environment was sourced in the same shell with `pipefail`
disabled around sourcing, then restored; Vivado ran with a 180-second external
timeout. An XSim host-environment warning (`43-3431`) was emitted; no compilation
or simulation errors occurred in the passing run. No synthesis or timing run
was performed.
