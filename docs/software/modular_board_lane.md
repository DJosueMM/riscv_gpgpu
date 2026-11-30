# Controlled post-relaunch mask test (not lane-distinct)

Implemented and validated **2026-10-18**. The runner was transferred and its
mock-only fixtures passed on AArch64; no physical device access, sudo, FPGA
programming, RTL/HLS source, package or CMake changes occurred. The loaded HPM32
image and supplied physical boundary remain untouched. See the
[staging record](../verification/modular_board_predeploy_2026-10-17.md).

## Fundamental limitation: there is no lane-ID register

[Core register initialization](../../hls/src/modular/rv_core.h#L27-L28) is zero
for every GPR in every lane. Soft reset replaces the whole core with this state;
START sets mask/PC/tags but does not initialize a lane-ID register.
[Core configuration](../../hls/src/modular/rv_core.h#L140-L147) can set individual
lane registers in a standalone core, but
[the system wrapper](../../hls/src/modular/single_core_system.h#L76-L91) does
not expose those inputs. CSR instructions are not supported. `SLLI` **is**
supported by the ALU, but shifting identical zeros cannot manufacture lane IDs.

Consequently **no unchanged-system program can compute distinct per-lane
addresses or values from a lane-ID intrinsic**. All lanes start identically and
execute this straight-line vector identically; different memory-response data
or new configuration/RTL would be required to break that symmetry. No guessed
`xN` convention, hidden register seed, arbitrary image, or mock-only lane
intrinsic has been added.

The best supported fallback is explicitly named `shared_address_mask_only`:
run masks **1, 2, 4, 8, 5, 10, 15**, checking shared-address store/load/arithmetic
results and untouched memory. The real HLS test additionally checks every packet
lane tag, inactive-lane absence and inactive GPR preservation. **Board DDR
results alone cannot prove which or how many lanes executed**, nor associate the
six untouched slots with inactive lanes. JSON always reports
`lane_distinct_proven: false` and `epoch_observed: false`.

## New files

- [Entrypoint](../../driver/src/modular_board_lane.cpp),
  [fixed-vector/interface](../../driver/src/modular_board_lane.h),
  [controlled policy](../../driver/src/modular_board_lane_flow.cpp).
- [Mock policy/fixtures](../../tests/test_modular_board_lane.cpp),
  [CLI/JSON tests](../../tests/test_modular_board_lane_cli.py).
- [Actual HLS system test](../../tests/hls/modular/lane_system_tb.cpp).
- [Independent assembly](../../tests/fpga/kernels/modular_lane_mask.S),
  [build verifier](../../scripts/verify_modular_lane_vector.py),
  [verifier tests](../../tests/test_verify_modular_lane_vector.py).
- [Standalone build/test script](../../scripts/build_modular_board_lane.sh),
  [offline evidence](../verification/modular_lane_offline_2026-10-18.json).

Existing sentinel `Session`/`Factory`, numeric option parser, descriptor policy,
JSON session schema, Runtime and supervised transport are linked unchanged.
The new guard forwards **every** write, including Runtime's real W1C. Physical
entrypoint has no mock factory, fixture switch, image path or mapping overrides.

## Exact entry boundary, before any write

This consumes only the supplied
[physical relaunch PASS](../verification/modular_relaunch_2026-10-18.json),
not the original sequence-2 sentinel PASS or a fresh/reset board.

| Field | Exact required value |
| --- | --- |
| ID / VERSION / CAPS / loader ID | `0x4d435301 / 0x10000 / 15 / 0x4c445231` |
| STATUS / ENABLE / IRQ_PENDING | `6 / 1 / 9` |
| ACK | `0x00050000` (sequence 5, full-width successful ACK) |
| loader status / entry / words | `1 / 0 / 7` |
| existing SNAP_SEQ / SNAP_LO / SNAP_HI / SNAP_SEQ | `5 / 7 / 0 / 5` |
| DDR at `0x60000000` and `0x60000004` | `0x1123 / 0x1123` |

First session is read-only full discovery/ENABLE/existing-snapshot validation;
second session checks both old words without writes. Third session revalidates
the full terminal/metadata/ACK/ENABLE/snapshot boundary **before** reset. Extra
bits, torn sequence, different retirement count, pending `1`, fault, busy, idle,
old sentinel sequence, or changed memory reject. No snapshot command is issued
to inspect the old snapshot. Snapshot comparisons include all CSR bits.

External exclusive ownership, reserved DDR/cache safety, correct device
identity, no conflicting mappings/accesses, compatible loaded image, drained
old work and an operator recovery plan are mandatory. This is **not** a safe
generic recovery tool. Run before threads with no unrelated supervisor sockets
or inherited conflicting owners. `O_SYNC` and identity CSRs do not prove those
external conditions. No deployment/invocation on real descriptors was done.

## Per-run ordering and fixed vector

There are 30 sequential supervised sessions: two read-only initial sessions,
then four per run. Each parent transport/socket is destroyed before the next
factory call/fork. Nonblocking worker reaping is not proof of worker exit or
hardware drainage. Borrowed original descriptors remain owned by the caller.

For run index `n=0..6`:

1. **Control:** discover exact prior terminal tuple (`6/9`, enabled), ACK and
   coherent existing snapshot sequence `5+3*n`; old image/count is `7` on first
   run, `8` afterward. Explicit `Runtime::softReset()` issues sequence `6+3*n`.
   Rediscover exact disabled idle `0/0`, retained loader metadata and reset ACK;
   require snapshot `0/0/0/0`. No poison before successful reset validation.
2. **DDR:** recheck untouched sentinel words. Poison/check four guards and all
   eight target slots, in declared offset order, with
   `0xd0000000 | (n << 16) | (slot * 0x101)`. Each write is followed by readback;
   mismatch stops before the next slot. Old sentinel words are **never written**.
3. **Control:** rediscover/revalidate exact reset boundary and zero snapshot;
   reload the built-in vector through `Runtime::load()`, entry zero (retained
   loader metadata is not adopted as host sealing). `Runtime::start(mask)`
   issues sequence `7+3*n`, wait requires exactly STATUS `6` and pending `1`.
   `Runtime::snapshot()` requires sequence `8+3*n` and retired **8**. Revalidate
   exact terminal `6/9`, ENABLE, metadata, ACK and coherent snapshot afterward.
4. **DDR:** read/check all 14 locations, stopping at first mismatch. Only then
   admit the next run; its complete terminal gate is rechecked before reset.

| PC | Instruction | Meaning |
| --- | --- | --- |
| `0x00` | `LUI x11,0x60000` | shared DDR base |
| `0x04` | `ADDI x11,x11,256` | shared address `0x60000100` |
| `0x08` | `ADDI x10,x0,0x321` | shared value |
| `0x0c` | `SW x10,0(x11)` | store first value |
| `0x10` | `LW x12,0(x11)` | real load roundtrip |
| `0x14` | `ADDI x12,x12,1` | transform loaded value |
| `0x18` | `SW x12,64(x11)` | store `0x322` at `0x60000140` |
| `0x1c` | custom `0x0000302b` HALT | terminate, retire count 8 |

The independent RV32I assembly object is build-verification input **only**.
Its ELF32 `.text` is checked against the constexpr vector and a literal contract;
wrong machine/endian/type/table/size/words or relocations reject. No object or
raw image can be supplied to the executable at runtime.

Checked offsets relative to `0x60000000`, in JSON array order:

- Sentinel: `0, 4`, retained `0x1123` throughout.
- Guards: `0xfc, 0x110, 0x13c, 0x150`, retain run-specific poison.
- First group: `0x100, 0x104, 0x108, 0x10c`; only `0x100` becomes `0x321`.
- Second group: `0x140, 0x144, 0x148, 0x14c`; only `0x140` becomes `0x322`.

A complete hypothetical physical PASS leaves sequence **26**, retired **8**,
STATUS `6`, pending `9`, loader `1/0/8`. This runner **cannot** accept its own
PASS or a partial run. Do not retry, weaken the gate or clear events to reenter.

## CLI, failure and evidence contracts

CLI: `modular_board_lane --control-fd N --ddr-fd N --timeout-ms N --poll-budget N`.
Exactly four explicit option/value pairs, order independent; decimal/`0x`
numbers, distinct nonnegative FDs, timeout `1..1000` ms, polls `1..1000000`.
No device/image opens. `F_GETFL`/`fstat` require RW character descriptors;
DDR requires **full `O_SYNC`**, not `O_DSYNC` alone. Fixed mappings:

| Space | mmap offset | bytes | bus base |
| --- | --- | --- | --- |
| control, expected UIO map0 | `0` | `0x10000` | `0xa0000000` |
| DDR | `0x60000000` | `4096` | `0x60000000` |

Exit 0 is complete PASS; 2 is argument/descriptor preflight failure; 3 is
policy/runtime/transport failure. Except help, stdout is one JSON object.
Diagnostics are cached; catch handlers do **no** I/O. Transport failure stops
at the failing operation, permanently, without a retry/reset/new session.
`Runtime::discover()` collects its tuple before policy comparison, so tuple
reads can complete before a semantic mismatch is known. Timeout does no snapshot
or next DDR session. No recovery, HALT command, failure diagnostic probe, or
failure-driven reset is attempted. Parent timeout does not cancel GPU work.

`gpu_may_be_running` is set **before calling start**, including its configuration
accesses, and cleared only on exact clean `6/1` completion. Timeout, fault,
contradiction or unrecognized terminal bits preserve it. Snapshot/guard/result
failures after proven clean completion leave it false; uncertainty and possibly
outstanding transport operations are independent flags.

JSON includes exact initial tuple, old words/snapshot and valid masks, immutable
program/offsets, per-session worker/counts/observed tuples, and per-run mask,
phase, completion, coherent snapshot, expected/actual/poison arrays, validity
bitmaps and cached diagnostics. Array slots are observations, **not lane IDs**.
Top-level inherited sentinel completion/memory fields remain invalid defaults;
**`runs[]` is authoritative** for run completion/results. Mock fixtures are
clearly offline, not captured hardware evidence.

## Reproduce all new local builds/tests

From repository root:

```sh
bash scripts/build_modular_board_lane.sh
```

The script builds strict-warning native policy/runner, runs independent assembly
verification, eight verifier tests, nine CLI/JSON tests, actual HLS core/system
tests using `/mnt/vivado/2026.1/Vitis/include`, then static AArch64 runner and
fixtures and ASan/UBSan host policy/CLI tests. No AArch64 execution or transfer.
No vendor-header sanitizer claim: sanitizers cover host code, not `ap_int` HLS.

Verified counts:

- Policy: **2,502 cases, 3,726,900 checks**, **1,389** every-operation failures,
  identical prefixes and no next I/O, including every mask. Same under ASan/UBSan.
- Mock successful trace: **1,053 reads + 336 writes**, **30 sequential sessions**,
  seven resets, starts, real W1Cs and snapshots. Guards/poison/results and
  fault/timeout tested on every run; initial full-width gates bitwise tested.
- Actual `singleCoreSystemTick`: **7 masks, 3,583 checks, 36 tagged requests,
  661 logical ticks**, delayed responses, all exact active-lane tags, no inactive
  packets, SW/LW/SW semantics, guard retention, retired 8 and sequences 8..26.
  No mocked output/register injection; finite ROM/DDR peers only, not RTL/AXI.
- Python: **9 CLI/JSON + 8 vector-verifier tests**; CLI tests also pass sanitized.
- Unchanged relaunch regression: **675 cases / 50,520 checks / 151 injections**.
  Unchanged sentinel: **192 / 13,462 / 107**. Both passed separately.

Artifacts: [native runner](../../build/modular_board_lane/modular_board_lane_native),
[native fixtures](../../build/modular_board_lane/test_modular_board_lane),
[HLS test](../../build/modular_board_lane/lane_system_tb),
[static AArch64 runner](../../build/modular_board_lane/modular_board_lane_aarch64),
[static AArch64 fixtures](../../build/modular_board_lane/test_modular_board_lane_aarch64),
[generated four mock JSON fixtures](../../build/modular_board_lane/mock_fixtures.jsonl).

No new physical PASS, lane-distinct result, epoch observation, RTL validation,
cache qualification, or legacy/multiwarp correctness is claimed.