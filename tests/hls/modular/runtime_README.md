# Native runtime against the real modular HLS system

[runtime_system_tb.cpp](runtime_system_tb.cpp) links the actual
[C++ runtime implementation](../../../driver/src/modular_runtime.cpp) against
[`singleCoreSystemTick`](../../../hls/src/modular/single_core_system.h).
CSR commands, snapshots, instruction execution, retirement, lane sequencing,
launch epochs and terminal events come from that HLS model, **not a mocked
runtime register bank**. This complements, rather than replaces, the existing
six-suite/8,531-check mock-only driver regression.

The source is now registered as `test_modular_runtime_system`, linked against
`modular_runtime_lib` without duplicating its implementation. CTest registers
local and DDR variants with artifact `--check` fixture prerequisites. The shared
smoke runner rebuilds both images before running these tests. Production HLS
and RTL remain unchanged by this runtime integration.

## Artifact and CLI contract

Run from the repository root. The executable accepts
`runtime_system_tb [compiled.hex [data_base]]`. The default artifact is the
normal sentinel under the build tree and the default data address is `0x1000`.
For the DDR-addressed artifact, pass its HEX path as `argv[1]` and `0x60000000`
as `argv[2]`. Base-0 numeric parsing also accepts decimal addresses. Unaligned,
negative, overflowing or trailing-junk numeric arguments fail; the two-word
window must fit in unsigned 32-bit address space.

Instructions are read with `std::ifstream` from the compiled HEX artifact, then
passed to `Runtime::load`. There is no duplicated sentinel instruction array,
assembler, instruction decoder or replacement executor in this test. The small
parser accepts at most 256 eight-hex-digit words, rejects malformed/empty input,
and requires the current checked seven-word sentinel contract. Entry zero,
seven retired words, three retirements before the first store ACK, twelve memory
requests/responses, four lanes and expected value `0x1123` are directed test
expectations, **not dynamically validated metadata**. A compiler change producing
a different checked contract requires deliberately updating those expectations.

The parser does **not** authenticate metadata, source/compiler hashes, ELF layout
or HEX freshness. The runner must execute
[the artifact builder](../../../scripts/build_modular_sentinel.py) with
**`--check` before each registered artifact variant**, failing closed before
executing this test. It must not silently rebuild missing/stale artifacts during
the test. CTest fixtures now enforce that check for both registered variants.

## Reproduce without build-system changes

Prepare artifacts separately with the existing builder if needed. The following
commands only check existing artifacts, compile the two C++ sources, and run the
default and DDR variants. Set `XILINX_HLS_INCLUDE` to the installed directory
containing `ap_int.h` (the observed installation is
`/mnt/vivado/2026.1/Vitis/include`). No HLS synthesis or generated RTL is needed.

```bash
env -u LD_LIBRARY_PATH -u LD_PRELOAD /usr/bin/python3 -I \
  scripts/build_modular_sentinel.py --check
env -u LD_LIBRARY_PATH -u LD_PRELOAD /usr/bin/python3 -I \
  scripts/build_modular_sentinel.py --output-dir build/modular_sentinel_ddr \
  --data-base 0x60000000 --check

mkdir -p build/modular_runtime
g++ -std=c++17 -Wall -Wextra -Wno-unknown-pragmas \
  -Ihls/src -I"${XILINX_HLS_INCLUDE:?set the vendor HLS include directory}" \
  tests/hls/modular/runtime_system_tb.cpp driver/src/modular_runtime.cpp \
  -o build/modular_runtime/runtime_system_tb

build/modular_runtime/runtime_system_tb
build/modular_runtime/runtime_system_tb \
  build/modular_sentinel_ddr/modular_sentinel.hex 0x60000000
```

Vendor-header warnings are not promoted to errors: no `-Werror` is used.
The program exits nonzero on input/runtime errors. A failed internal oracle
latches the transport's `trap` state and calls `std::abort`; nothing throws
through `Transport::read32` or `Transport::write32`, which remain `noexcept`.

## Modeled transport and bounded progress

- Full 64-bit address validation precedes narrowing. Only aligned accesses in
  the entire `0xa0000000..0xa000ffff` window can decode. Unmapped offsets also
  fail. Addresses below/above the window and high-bit aliases never wrap into
  a valid register. Local and logical CSR address errors map to AXI error 3;
  other logical CSR failures map to AXI error 2; success maps to 0.
- A host call executes four idle logical HLS ticks before its one transaction
  tick and four afterward: **nine bounded ticks per call**, including rejected
  accesses. CSR response payload/error is captured on the transaction tick,
  before post-transaction progress. Polling therefore advances the actual core.
- System offsets below `0x100` call the real system CSR interface exactly once.
  The local loader model follows the host backend's read-only ID/status/metadata,
  byte-strobed staging, busy/zero-strobe behavior, command direction, full-strobe
  and reserved-bit rules. BEGIN invalidates the old image and all valid bits;
  WRITE requires an open image and a bounded aligned address; COMMIT checks
  nonzero capacity, entry and every word in the committed valid prefix.
- Instruction RAM is a fixed 256-word C++ array plus a separate valid-bit array.
  Contents alone cannot make an image executable. Committed metadata bounds
  fetches. Only a previous tick's fetch produces an instruction response; a
  one-slot queue delivers it on the next tick and does not requeue the old
  PRE-transition fetch output on its consumption tick. Fetch order is independently
  checked against the seven-word straight-line PC sequence.
- The data peer has exactly two retained words and one outstanding request slot.
  `memory_ready` is tied to slot availability; requests are accepted only on
  output `memory_valid` plus that tick's ready. Stores commit on acceptance;
  ACKs wait seven additional logical ticks. A configurable hold flag can retain
  the first ACK indefinitely regardless of elapsed host calls or wall time.
- Request checks use raw bit slices independently of `unpackRequest`, including
  all reserved bits, data/address, operation, size, strobes, transaction, epoch,
  CU, warp and all four lane tags. Responses are explicitly sliced from the
  **saved accepted request**, not a new live request or a shared packing helper.
  Memory/scoreboard indexes are exact bounded indexes, never modulo aliases.
- Fixed I/O padding, a 512-tick first-request bound, 32-poll runtime budget,
  bounded RAM scans and a two-million-logical-tick global watchdog bound progress.
  No wall-clock polling or unbounded tick-until-completion loop is used.

The aperture self-test covers high-address rejection, real CSR error mapping,
rejected command ACK, metadata permissions, command/strobe errors, partial-byte
staging, invalid RAM addresses, missing prefix, count/entry rejection, seal and
BEGIN invalidation. These are tests of the **C++ transport model**, not evidence
that the Verilog loader or AXI bridge is correct.

## Real-runtime scenarios

| Epoch | Scenario and required result |
| --- | --- |
| 1 | `discover`, actual compiled-image `load`, START with four lanes. Commit the first store and indefinitely hold its ACK. `wait` returns `Timeout` after exactly 97 reads (32 three-read polls plus ownership read), zero writes and 873 advancing ticks. Snapshot64 returns actual stable retired value 3. Busy `softReset` returns `Busy` with **zero transport writes** and preserves outstanding work. Release the flag; retry `wait` completes. |
| 2 | Explicit drained `softReset`, then START **without reload**. Same committed metadata and RAM, fresh epoch 2 on every packet, successful execution. |
| 3 | After draining/resetting, load a copy whose first word is invalid `0xffffffff`. The actual decoder reports `CORE_ILLEGAL`, zero retirements/requests, FAULT IRQ and no DONE. Runtime returns `Fault`; another START cannot silently recover. |
| 4 | Explicit soft reset and reload of the original compiled image; successful recovery proves reset/load/start are not ACKed no-ops. |
| 5 | A separate drained tag-fault launch. Inject epoch 4 against epoch 5's accepted first request, then retain/send its correct ACK. The stale response does not finish the request; after the correct ACK drains, the actual core reports `CORE_PROTOCOL` and runtime returns `Fault`. |
| 6 | Explicit reset, no reload, successful recovery after the protocol fault. |

Each successful launch checks exactly seven fetches/retirements, twelve accepted
requests and twelve correct ACKs: four SW to the first word, four LW from that
retained word, four SW of the loaded value to the second word, then HALT.
Both words must be `0x1123`. Each packet's transaction is exactly 0 through 11,
lanes exactly 0 through 3 in each group and epoch exactly the launch number.
Terminal checks require memory drain, real halted/fault distinction, exact retired
count, appropriate real IRQ output/pending bits and no opposite terminal event.
Snapshot64 is also checked after completion. No private core state is modified
to manufacture a counter carry, fault, completion or launch epoch.

The test explicitly enables the real CSR IRQ mask (the runtime itself does not
own that policy) and reenables it after each soft reset. Those direct writes do
not modify command ACK ownership. Snapshot IRQ may coexist with terminal IRQ.

## Observed result and limits

On 2026-10-17 with GCC, Vitis 2026.1 headers and both externally checked artifact
sets, each invocation passed **23,654 checks**. Each six-launch integration used
**5,302 logical ticks, 458 reads and 130 writes**; these counts exclude its
separate aperture-model self-test. Expected final marker:
`PASS modular runtime SYSTEM: 23654 checks`, followed by the input HEX/data base.
Check counts include repeated per-tick invariants, not 23,654 distinct cases.

ASan+UBSan builds also reached all PASS markers for both variants. However,
unsuppressed UBSan reported signed-left-shift diagnostics in the vendor
`ap_int` implementation (the vendor `ap_private` header, at its internal
1451 and 2244 locations). This is **not a clean UBSan result**; vendor headers
were not changed and sanitizer recovery did not make those reports disappear.

This is native C++ logical-tick integration, not generated HLS RTL co-simulation,
physical clock timing, AXI handshakes or an RTL program-store proof. The behavioral
loader deliberately does not reproduce the router/store's cycle-by-cycle FSMs.
The DDR variant only checks absolute packet addresses against a two-word C++
array: it does not access DDR, a board, Linux MMIO, cache/coherency or interconnect.
No arbitrary ELF execution, general ISA verification, multi-outstanding/bursts,
multiwarp execution, cancellation, transport failure recovery, snapshot rollover,
epoch exhaustion, synthesis/P&R or board validation is claimed. Reset is only
startup or explicitly drained idle; busy work is never cancelled.