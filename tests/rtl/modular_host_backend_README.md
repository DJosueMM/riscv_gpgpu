# Experimental host loader backend/router

[modular_host_backend.v](../../fpga/rtl/modular_host_backend.v) connects the
backend of [modular_axil_bridge.v](../../fpga/rtl/modular_axil_bridge.v) to the
CSR port of [modular_system_adapter.v](../../fpga/rtl/modular_system_adapter.v)
and programming port of
[modular_program_store.v](../../fpga/rtl/modular_program_store.v).
This is a **standalone, experimental aperture**, not a production ABI or an
integrated top-level shell. No existing sources, runners, or manifests changed.

## Exact ports

35 named ports: **19 inputs, 16 outputs**. All signals use `aclk`; active-low
`aresetn` is shared by the bridge, router, both endpoints, and engine.
Directions below are relative to the router. No parameters.

| Port | Direction | Bits |
|---|---|---:|
| `aclk` | input | 1 |
| `aresetn` | input | 1 |
| `backend_req_valid` | input | 1 |
| `backend_req_ready` | output | 1 |
| `backend_req_write` | input | 1 |
| `backend_req_address` | input | 32 |
| `backend_req_data` | input | 32 |
| `backend_req_strb` | input | 4 |
| `backend_rsp_valid` | output | 1 |
| `backend_rsp_ready` | input | 1 |
| `backend_rsp_data` | output | 32 |
| `backend_rsp_error` | output | 2 |
| `system_req_valid` | output | 1 |
| `system_req_ready` | input | 1 |
| `system_req_write` | output | 1 |
| `system_req_address` | output | 32 |
| `system_req_data` | output | 32 |
| `system_req_strb` | output | 4 |
| `system_rsp_valid` | input | 1 |
| `system_rsp_ready` | output | 1 |
| `system_rsp_data` | input | 32 |
| `system_rsp_error` | input | 2 |
| `load_valid` | output | 1 |
| `load_ready` | input | 1 |
| `load_opcode` | output | 2 |
| `load_address` | output | 32 |
| `load_data` | output | 32 |
| `load_words` | output | 32 |
| `load_rsp_valid` | input | 1 |
| `load_rsp_ready` | output | 1 |
| `load_rsp_error` | input | 2 |
| `image_valid` | input | 1 |
| `entry_pc` | input | 32 |
| `image_words` | input | 32 |
| `engine_busy` | input | 1 |

Connect the `system_*` ports directly to the corresponding `csr_*` ports on
the system adapter. The `load_*` and status inputs match the store by name;
`engine_busy` must be the same live signal used by the store. There is no
loader response data port; its host response payload is always zero.

## Address and error contract

Addresses are **32-bit byte addresses**, decoded without truncation or masks.
Misalignment anywhere (including below `0x100`) returns DECERR without issuing
an endpoint request. Aligned addresses below `0x100` forward the entire
captured write/address/data/strobe tuple untouched, including read data/strobes
and zero-strobe writes. The system endpoint determines CSR legality.

Only these exact loader addresses exist:

| Address | Register | Access | Meaning |
|---|---|---|---|
| `0x100` | ID | RO | `0x4c445231` (`LDR1`) |
| `0x104` | STATUS | RO | bit 0 `image_valid`, bit 1 `engine_busy`, other bits zero |
| `0x108` | ENTRY | RO | live store `entry_pc` |
| `0x10c` | WORDS | RO | live store `image_words` |
| `0x110` | ADDRESS | RW | staging address; resets to zero |
| `0x114` | DATA | RW | staging data; resets to zero |
| `0x118` | COUNT | RW | staging word count; resets to zero |
| `0x11c` | COMMAND | WO | `0` BEGIN, `1` WRITE, `2` COMMIT |

Every other aligned address at or above `0x100` returns DECERR (`2'b11`).
RO writes and COMMAND reads return SLVERR (`2'b10`) even with zero strobes.
COMMAND writes require `strb == 4'hf`, `data[31:2] == 0`, and opcode not `3`;
all malformed commands return SLVERR without touching either endpoint.
No unmapped or misaligned access can change staging or emit a command.

RW writes merge the four little-endian byte lanes independently, supporting
all 16 strobe masks. While busy, any **nonzero** strobe RW write returns SLVERR
and leaves the complete register unchanged. A **zero-strobe RW write is an
accepted harmless no-op even while busy**. Reads remain available while busy.
Busy/status inputs are evaluated when the captured request is processed, not
at its earlier host acceptance edge. Read results are then retained, not live.

Valid COMMAND writes capture all three staging values into the load payload:
`load_opcode = data[1:0]`, `load_address = ADDRESS`, `load_data = DATA`,
`load_words = COUNT`. These values are sent unchanged even for fields unused
by a particular store opcode. Commands never clear or otherwise modify staging.
The router forwards valid commands even while busy. **The store must check
live busy and fetch ownership at its eventual request handshake**; a busy
change during request backpressure cannot cancel, mutate, or pre-approve a
command. Host completion waits for `load_rsp_valid && load_rsp_ready`, not
merely `load_valid && load_ready`.

Local success is OKAY (`2'b00`); local errors and all local writes have zero
response data. Endpoint errors already use AXI encoding, not HLS logical CSR
encoding. System response payload/error are forwarded verbatim, including
nonzero data on error. Store response errors are also forwarded verbatim.
The test injects all four two-bit values, including reserved `01`, to verify
opacity. The upstream AXI-Lite bridge independently normalizes reserved `01`
to SLVERR; this router does not normalize it.

## Ownership, reset, and limits

- Exactly one accepted host request at a time. Capture occurs at the request
  handshake, followed by a separate processing state. Live host inputs cannot
  affect an owned transaction.
- Destination payload/valid remain stable until acceptance. Only that
  destination's response is accepted. No duplicate command/request and no
  combinational bypass of a response. An endpoint may assert its response as
  early as its request handshake but must retain it until response acceptance.
- Host response data/error/valid remain stable under backpressure. No new host
  request is accepted until after that response is consumed (including no
  replacement on the same consumption edge). Conservative state bubbles.
- Shared reset is legal **only at startup or with every endpoint and the engine
  drained**. It clears staging/ownership; it cannot safely cancel an external
  operation. No reset recovery protocol, CDC, timeout, burst, queue, concurrent
  CSR servicing during a stalled load, or multiple outstanding requests.
- No software loader, AXI bridge integration test, real-store integration,
  HLS regeneration, synthesis, timing/utilization, FPGA deployment, or hardware
  correctness claim. Store bounds/image validation remain the store's job.

## Standalone qualification

[modular_host_backend_tb.sv](modular_host_backend_tb.sv) uses independent mock
system and loader endpoints, without HLS or the actual store. Coverage:

- All 64 aligned system addresses, read/write routing, all 16 strobes in each
  direction, exact payloads and all four response codes.
- All 16 byte masks at each staging register with observable byte patterns;
  all masks again while busy; zero-strobe no-op and atomic busy rejection.
- Live ID/status/entry/count reads; wrong direction, partial command strobes,
  opcode `3`, and each upper command bit `2..31` individually rejected.
- System and every loader-register byte misalignment; unmapped holes; high
  address aliases for every system high bit `8..31` and loader high bit
  `9..31`; near-maximum addresses. Local/decode errors have no side effects.
- All three valid opcodes, unchanged captured staging, store success/error
  propagation; busy rejection and both rising/falling busy during load stalls.
- Independent request stalls and delayed/early-held endpoint responses;
  unsolicited wrong-endpoint responses ignored; no ACK on request acceptance.
- Poisoned live host payload with another valid request held throughout every
  owned transaction; five-cycle host response retention, changing status inputs,
  edge-based stability assertions and exact request/response counts.
- Startup and drained reset, watchdog, `test_pass`, and fresh PASS marker.

Run [run_modular_host_backend.tcl](run_modular_host_backend.tcl) in Vivado batch
mode from the repository root. Source [setup-env.sh](../../scripts/setup-env.sh)
in the **same shell invocation** as Vivado, with `pipefail` disabled during
sourcing and enabled afterward (optional tool discovery uses failing `find`
pipelines). The Tcl script removes the old marker before project creation,
runs to completion, checks `test_pass == 1` plus exact fresh marker contents,
and exits nonzero on Tcl/compile/simulation/qualification failure. Evidence
is under the ignored build directory's `modular_host_backend` subdirectory.

Expected final counts: **905 host requests/responses, 64 system
requests/responses, 17 loader requests/responses**. The loader mock models
handshake-time busy rejection and injected errors, not RAM/image semantics.