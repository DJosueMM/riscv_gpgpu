# Experimental transport-independent modular host runtime

This C++17 runtime is **experimental**, separate from the legacy driver and
ABI. It owns no device mapping and performs no raw MMIO. It is not evidence of
board safety, hardware correctness, ISA compliance, or a deployed hang fix.
Only the new [header](../../driver/src/modular_runtime.h),
[implementation](../../driver/src/modular_runtime.cpp), standalone
[tests](../../driver/src/test_modular_runtime.cpp), and this document are added.
The independent `modular_runtime_lib` CMake target and mock test are registered
in the common build. The runtime itself needs no HLS headers or dependencies.
Additional [real-HLS integration tests](../../tests/hls/modular/runtime_README.md)
link the library and require vendor headers only in the test executable.

## Source of truth

- Generated CSR definitions are included directly from
  [modular_csr_offsets.h](../../software/common/modular_csr_offsets.h) using
  the relative include `../../software/common/modular_csr_offsets.h`.
- The [CSR wire contract](../hls/modular_csr_map.md) defines sequence ACK,
  status, W1C events, commands, and explicit snapshots.
- The [host backend RTL](../../fpga/rtl/modular_host_backend.v) and its
  [aperture documentation](../../tests/rtl/modular_host_backend_README.md)
  define the loader registers below. These offsets are not generated CSR
  definitions and are private constants in the implementation.
- The [program store RTL](../../fpga/rtl/modular_program_store.v) defines
  BEGIN/WRITE/COMMIT, contiguous-prefix validity and 32-bit program bounds.
- The [integrated engine](../../hls/src/modular/single_core_system.h) requires
  soft reset between launches, restricts WORK to a nonzero four-lane mask,
  removes debug capability bit 4, and rejects HALT/RESUME/STEP. This runtime
  exposes none of those unsupported debug commands.

## Transport and address contract

`Transport::read32(uint64_t)` returns `Read32 { data, error }`;
`Transport::write32(uint64_t, uint32_t, uint8_t strobes = 15)` returns an error.
Calls are synchronous, ordered and nonthrowing. Successful completion semantics
are specified by each transport; CPU MMIO completion is not an observed AXI
response. Errors use
AXI encodings: **0 OKAY, 2 SLVERR, 3 DECERR**, not logical CSR ACK encodings.
Any nonzero value, including reserved encoding 1, fails closed. Implementations
must convert their own platform failures into a nonzero result without throwing.
No buffering, posted writes, implicit retries, or outstanding async transactions
are permitted by this interface. Every runtime write uses all four strobes.

**Each transport call must itself be bounded.** The runtime cannot interrupt a
hung syscall, bus transaction, transport method, or kernel driver. The poll
budget bounds read iterations, not wall-clock duration. A platform adapter must
provide its own finite call-return contract. An error may leave hardware work
outstanding; `Transport::mayHaveOutstanding()` defaults conservatively to true
and is copied to `Diagnostic::may_have_outstanding` on error. No error proves
drainage. The runtime permanently blocks further I/O, but cannot prevent another
process or FPGA reset from violating ownership. The
[Linux supervised backend](modular_linux_transport.md) documents its parent-only
deadline and outstanding-worker limitations explicitly.

`Runtime(transport, csr_base, config)` requires an explicit base:

- Pass **0** for the local aperture or **0xA0000000** for the experimental
  board control aperture; neither is guessed or mapped automatically.
- Base must be **64 KiB aligned**, and the complete 64 KiB aperture must fit
  in `uint64_t`. All base-plus-offset arithmetic is checked by this invariant.
- Generic transports support addresses above 32 bits; no truncation or universal
  32-bit physical-address restriction is imposed. A physical 32-bit board
  adapter must additionally validate its own mapped range and reject unsupported
  addresses, rather than masking them into aliases.
- `Config::program_base` is the RTL `BASE_PC` (default 0), word aligned.
  `capacity_words` defaults to 256 and must be 1..256, matching the actual store.
  The configured window may end exactly at 2^32, but cannot extend beyond it.
  These parameters are **not discoverable** from the aperture and must match RTL.
- `poll_budget` defaults to 1000 and must be 1..1,000,000.

### Exclusive ownership

Exactly one runtime owner may access the device, across threads, processes,
debuggers, and other bus masters. The runtime is noncopyable/nonmovable and has
**no locking**, cross-process arbitration, or ownership lease. All operations
must be externally serialized. ACK checks detect some ownership violations, not
all: a competing staging/config write or an ACK-preserving reset can be invisible.
Never treat those checks as a concurrency mechanism.

## API and lifecycle

The public namespace is `modular_runtime`. Errors throw `RuntimeError`, with an
`Error` enum and a copied `Diagnostic`: last absolute transaction address,
transport error, latest observed STATUS/IRQ_PENDING/ACK, validity flags, and
an uncertainty flag. Allocation exceptions are not wrapped. Diagnostic values
are the **last observations**, not necessarily fresh or an atomic tuple; an
ambiguous failed command deliberately performs no follow-up diagnostic reads.
`diagnostic()`, `needsReset()`, and `uncertain()` perform no transport calls.

1. **`discover()`** requires ID **0x4D435301**, version **0x00010000**, loader
   ID **0x4C445231**, and capability mask **0x0F**. Additional capability bits
   are tolerated but do not enable extra APIs. It reports CSR status/pending/ACK
   and loader status/entry/count. Existing hardware images are reported, never
   adopted as host-verified images. Busy, halted, DONE, FAULT, or REJECTED at
   discovery marks reset-needed; discovery itself does not modify the device.
2. **`load(words, entry)`** accepts raw 32-bit words, including zero, unsupported
   encodings, and illegal instructions that may fault. It does not require low
   instruction bits `11` and is not an ELF/ISA validator. It validates nonempty
   size <= capacity, aligned in-prefix entry and all program bounds **before
   BEGIN**. It refuses busy and pending FAULT/REJECTED before any modification.
3. **`start(active_mask = 15)`** accepts masks 1..15. It requires a runtime-verified
   image, clean idle, no pending fault/rejection, and no reset-needed condition.
   It verifies metadata again, writes and reads back PC low/high, WORK and ENABLE,
   rechecks idle/events, then clears stale IRQ bits and verifies the clear before
   issuing START. It does not silently clear faults to recover. Configuration
   and enable are always restored after reset; IRQ_MASK is not enabled or used.
4. **`wait()`** returns `Completion { status, pending, polls }` only for sticky
   DONE plus idle/halted status. It samples STATUS/PENDING/STATUS per iteration,
   skipping state transitions rather than confusing them with contradictions.
   FAULT is recognized even with busy=0 and halted=0. REJECTED is an error;
   DONE with busy, without halt, with FAULT, or busy+halt is contradictory.
   Halt without DONE is not successful completion. FAULT/rejection/contradiction
   ends local waiting but leaves reset-needed set. No terminal path clears IRQ.
5. **`softReset()`** is an explicit recovery operation. It refuses busy in both
   CSR and loader status **before issuing a write**; it is never cancellation.
   It may explicitly clear idle fault/rejection state. It verifies clean,
   disabled idle after ACK. The store image survives this reset, so a previously
   verified image can be launched again without reloading. A second launch
   requires this reset even if IRQ bits have been cleared externally. No hard
   reset API exists.
6. **`snapshot()`** explicitly issues SNAPSHOT (legal while busy or disabled),
   checks command ACK, reads SNAP_SEQ, LO, HI, and SNAP_SEQ again, and requires
   both sequences to match the command. `Snapshot` contains an unsigned 64-bit
   value and the accepted 16-bit sequence. Neither counter rollover nor LO/HI
   carry is inferred from live reads; both halves come from the latched shadow.
   Snapshot is a **new command**, never an automatic timeout diagnostic.

### Loader protocol

| Offset | Register | Runtime use |
|---|---|---|
| 0x100 | ID | Expect 0x4C445231 |
| 0x104 | STATUS | image_valid bit 0, engine_busy bit 1 |
| 0x108 | ENTRY | Verify committed entry |
| 0x10C | WORDS | Verify committed count |
| 0x110 | ADDRESS | Stage absolute program PC; read back |
| 0x114 | DATA | Stage raw word; read back |
| 0x118 | COUNT | Stage prefix count; read back |
| 0x11C | COMMAND | BEGIN=0, WRITE=1, COMMIT=2; no command retry |

BEGIN must clear image_valid. WRITE visits every word contiguously from
`program_base`, checking ADDRESS and DATA staging readback for each word.
COMMIT stages entry and count, checks their readback, then verifies image_valid,
not-busy, entry and count metadata. No instruction RAM readback port exists:
staging readback and committed metadata are not a proof of RAM contents.

Once loading begins, the local executable-image seal is false until every
operation and final metadata verification succeeds. No partial/failed load can
be launched through this runtime. A pre-validation refusal leaves an older
verified image untouched. A failure before COMMIT normally leaves hardware
unsealed; an **ambiguous COMMIT may already have sealed hardware**, or metadata
checks may fail after a real commit. The runtime cannot promise the hardware
image is unsealed in those cases and never issues cleanup/retry/reset writes.
Its local seal still prevents execution.

### Sequence and failure policy

Discovery seeds the local sequence floor from ACK[31:16]. Each command checks
the complete ACK against the last expected value, chooses the next **nonzero**
sequence, writes the full command once, and requires exact sequence and logical
result zero. Logical ACK errors are distinct from transport errors. ACK changes
outside this owner, stale command ACKs, or snapshot sequence mismatches fail
closed. SOFTRESET clears the bank internally then retains its accepted sequence
ACK; it does not justify restarting the host counter at zero.

Although the wire protocol allows equality-deduplicated wrap, this conservative
host **does not wrap**. Sequence 65535 is the last usable value; subsequent
commands reject with `SequenceExhausted`, without automatic hard reset. A fresh
runtime seeds from hardware ACK too and cannot bypass exhaustion. Recovery
requires an out-of-band, externally proven drained hardware reset and exclusive
ownership before creating a new runtime. The engine's independent launch epoch
limit is also not reset/recycled automatically by this library.

Any transport error poisons the object, even a read error or a definite AXI
rejection: the policy does not guess whether a write side effect occurred.
Every later I/O API rejects `Uncertain` without issuing transactions, including
rediscovery and reset. There is **no retry, reset, W1C, snapshot, cancellation,
or diagnostic read following a failed transaction**. Destroying an object has
no device side effects and does not drain hardware. A new instance must not be
used as blind recovery from an ambiguous START or outstanding external request.

Timeout performs at most `3 * poll_budget + 1` reads: three per iteration plus
one ACK ownership/diagnostic read at exhaustion. It issues **zero writes** and
returns `Timeout` with last observed status/pending/ACK (unless that final read
itself fails or detects changed ownership). A timed-out launch remains locally
outstanding; another `wait()` may observe eventual completion. A busy
`softReset()` is still refused. No clock-time guarantee or bus cancellation is
implied. A read-only timeout does not poison transport state by itself.

## Validation and limitations

The standalone test executable uses an independent synchronous register/store
model, not HLS headers or the RTL implementation. It checks two successful
launches with explicit reset and reconfiguration, raw/illegal word acceptance,
full/zero/oversize program bounds and the 32-bit endpoint boundary, explicit
64-bit bases, discovery mismatches and unknown capabilities, busy/fault gates,
all staging/config readbacks, commit metadata, zero/stale/exhausted/external
ACKs, logical command rejection, coherent 64-bit counter rollover, both snapshot
sequence checks, status transition races, fault-without-halt, rejected and
contradictory terminals, timeout without cancellation, and eventual completion.

Every transaction position across discovery/load/start/wait/snapshot/reset and
a second launch is independently failed with codes 2, 3, and reserved 1, both
without write effects and with write effects already applied. Tests require an
immediate stop at the failing transaction and no further I/O from any API on the
poisoned object, including ambiguous START already running. This is mock-model
coverage, **not** RTL co-simulation or physical transport qualification.

The exact standalone compiler invocation is `g++ -std=c++17 -Wall -Wextra -Werror`
with [modular_runtime.cpp](../../driver/src/modular_runtime.cpp) and
[test_modular_runtime.cpp](../../driver/src/test_modular_runtime.cpp) as inputs.
No production build integration is added. Test counts and compiler version are
reported with the implementation results rather than embedded as timeless claims.

There is **no MMIO mapping, Linux device adapter, DDR allocation, DMA, cache
maintenance, memory reservation, memory-result validation, IRQ delivery handling,
board deployment, transport cancellation, thread/process synchronization,
multiwarp scheduling, or board safety validation**. Program loading alone does
not establish that kernel memory accesses are safe. Platform work must validate
control address translation, transaction bounds, DDR permissions and ownership,
cache coherence, reset/drain safety, and the bitstream/firmware contract separately.