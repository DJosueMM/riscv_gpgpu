# Controlled rearm and relaunch from the exact sentinel PASS boundary

This is a **separate, one-transition runner**, not generic recovery or a repeat
loop. It accepts only the terminal state left by the first physical sentinel.
The existing runner, Runtime, transport, CMake, shared runner and verification
evidence are unchanged. No SSH, device access, sudo, programming or physical
relaunch was performed during implementation or offline validation.

## Files

- [Standalone entrypoint](../../driver/src/modular_board_relaunch.cpp)
- [Policy interface](../../driver/src/modular_board_relaunch.h)
- [Policy implementation](../../driver/src/modular_board_relaunch_flow.cpp)
- [C++ mock tests](../../tests/test_modular_board_relaunch.cpp)
- [CLI/JSON tests](../../tests/test_modular_board_relaunch_cli.py)

The policy reuses the sentinel `Session`/`Factory` interface. The executable
always supplies physical supervised sessions; it has no fixture/bypass mode.
It reuses `parseOptions`, `parseImage`, `descriptorAccepted`, and the common
JSON fields from the unchanged [sentinel flow](../../driver/src/modular_board_sentinel_flow.cpp).
Linking that implementation does **not** invoke the original sentinel policy.

## Required known boundary — never weaken this gate

The external owner must have retained the exact prior PASS state, with no
intervening reset, START, SNAPSHOT, W1C, loader/config write, or DDR modification.
A genuinely read-only probe does not mutate this state. The completion tuple in
the [prior evidence](../verification/modular_sentinel_2026-10-17.json) was sampled
**before** its SNAPSHOT: completion pending `1` is not the final pending value.

| Observation | Exact required value |
| --- | --- |
| ID | `0x4d435301` |
| Version | `0x00010000` |
| Capabilities | `0x0000000f`, no extra bits |
| Loader ID | `0x4c445231` |
| STATUS | `6` (halted, enabled, not busy) |
| ENABLE | `1` |
| IRQ_PENDING | **`9`** (DONE `1` plus SNAPSHOT `8`) |
| ACK | **`0x00020000`**, successful sequence 2, no reserved/error bits |
| Loader status / entry / words | **`1 / 0 / 7`** |
| Existing SNAP_SEQ / SNAP_LO / SNAP_HI / SNAP_SEQ | **`2 / 7 / 0 / 2`**, full-width CSR comparison |
| DDR words at `0x60000000`, `0x60000004` | **`0x1123`, `0x1123`** |

The source confirms pending `9`: accepted SNAPSHOT adds IRQ_SNAPSHOT to the
sticky DONE event in [csr_bank.h](../../hls/src/modular/csr_bank.h). No new
snapshot command is used to inspect the old snapshot. Both old DDR words must
match **before any write**, including reset, poison, loader or IRQ clear.
Busy, fault, rejected, pending `1`, fresh idle, another ACK sequence, extra bits,
or any other mismatch rejects without a write.

External preconditions remain mandatory: compatible loaded hardware, exclusive
ownership including processes/threads/debuggers, reserved DDR safety, correct
cache/mapping attributes, no conflicting aliases or outstanding unrelated work,
and an operator recovery plan. Run before threads with no other live supervisor
sockets in the process. Identity/metadata, character-device type and `O_SYNC`
do **not** establish those external safety conditions or verify device identity.

## CLI, descriptors and bounds

```text
modular_board_relaunch --control-fd N --ddr-fd N --image PATH --timeout-ms N --poll-budget N
```

Exactly five explicit option/value pairs, in any order, with different
nonnegative descriptor numbers. Unsigned decimal and `0x` hexadecimal accepted;
no unknown, duplicate, trailing or bypass options. The image is the exact seven
eight-digit hex lines accepted by the original sentinel parser, checked entirely
before descriptor operations. Only the image path is opened by this executable.

| Space | Borrowed descriptor | mmap offset | bytes | bus base |
| --- | --- | --- | --- | --- |
| Control | read/write character device, expected UIO map0 | `0` | `0x10000` | `0xa0000000` |
| DDR | read/write character device with full `O_SYNC` | `0x60000000` | `4096` | `0x60000000` |

`F_GETFL` and `fstat` enforce the same descriptor policy as the first runner;
`O_DSYNC` alone, read-only/write-only descriptors and regular files are rejected.
No device opens, IRQ file operations, FPGA programming or mapping overrides.
The mapping offset `0` denotes **UIO map0**, not a hardcoded UIO device number;
the prior board used `/dev/uio4`, which the operator must independently verify.

Timeout `1..1000` ms bounds each parent-side supervised transport request.
Poll budget `1..1000000` bounds Runtime wait iterations (three CSR reads per
iteration; timeout also checks ACK ownership before reporting failure).
Neither bounds total execution, image I/O, descriptor checks, mapping, fork or
allocation. A timed-out parent is not hardware cancellation or proof of drain.

## Ordered transition

Each numbered step constructs one fresh supervisor and destroys its transport
and parent socket **before** the next factory call/fork. There is never a live
previous supervisor object/socket to inherit. Destruction uses the existing
nonblocking reaping; it does not wait for worker exit or prove bus drainage.

1. **Control, read only:** `Runtime::discover()`; capture and require exact
   initial identity/terminal tuple, ENABLE `1`, and old snapshot `2/7/0/2`.
2. **DDR, read only:** check word0 then word1, both `0x1123`. Stop on the first
   failed operation or mismatch; do not read the next word after a mismatch.
3. **Control, explicit idle reset:** rediscover and revalidate the full exact
   terminal/identity/ENABLE/old snapshot boundary. Discovery adopts ACK sequence
   `2`. Call `Runtime::softReset()` once, issuing **`0x00030005`**. It checks
   ownership/idle first, clears CSR config, pending events and snapshot state,
   and retains its sequence-3 ACK. Discover again and require exact identity,
   STATUS `0`, pending `0`, ACK **`0x00030000`**, retained loader `1/0/7`,
   and ENABLE `0`. No poison is permitted before this validation succeeds.
4. **DDR, poison:** write word0 **`0xdeadc0de`**, read/check it, then write word1
   **`0xcafebabe`**, read/check it. A failed check stops before the next write.
5. **Control, reload and launch:** rediscover and require the exact reset tuple
   and ENABLE `0`; adopt ACK sequence `3`. Load the exact seven words at entry
   `0` even though the loader image was retained: a fresh Runtime does **not**
   adopt the old image as host-sealed. Start mask `15`, issuing
   **`0x00040001`**. Forward Runtime's real prelaunch IRQ-pending W1C `0xf`;
   there is **no fake/suppressed I/O**. Wait once, require completion STATUS
   **`6`** and pending **`1`**. Issue SNAPSHOT **`0x00050006`**, require coherent
   sequence **`5`** and 64-bit retired count **`7`**.
6. **DDR, read only:** only after clean completion and valid snapshot, read/check
   word0 then word1, both **`0x1123`**.

There is no automatic reset, retry, alternate state acceptance or follow-up
diagnostic I/O on failure. The only reset is step 3 after the proven initial
terminal and both old DDR words. If any reset operation fails, the runner stops
there; it does not attempt another reset or DDR inspection. If wait times out,
there is no snapshot or final DDR session. A first-word poison/final mismatch
stops before touching the second word. Already-issued accesses cannot be undone.

### Image retention and epoch

The [program store](../../fpga/rtl/modular_program_store.v) retains committed
metadata until BEGIN or hard reset; CSR soft reset is not its reset input in the
[top-level wiring](../../fpga/rtl/modular_single_core_top.v). The runner checks
that retention rather than assuming it. Reload is still mandatory for host
sealing in the new Runtime instance.

The [system adapter](../../hls/src/modular/single_core_system.h) preserves
`launch_epoch` across soft reset and increments it on START. This runner neither
hard-resets hardware nor changes RTL. **The exposed CSR snapshot is only the
retired counter, not the internal epoch.** JSON explicitly says
`epoch_observed: false`; no physical epoch transition is claimed.

## Diagnostics and terminal semantics

Except help, stdout is one JSON object; preflight detail may appear on stderr.
Exit `0`: complete PASS; `2`: preflight rejection; `3`: policy/runtime/transport
failure. Top-level `phase` identifies the current stage; session `phase` names
the stage at creation (for example `reset_discovery` spans reset/validation).

Common sentinel JSON includes completion/snapshot, cached diagnostics with
validity flags, poison/final word masks, and per-session PID, read/write counts,
observed tuple cache and uncertainty/outstanding flags. `suppressed_irq_clears`
is always zero here. The successful mock trace has **116 reads, 35 writes**,
distributed over six sessions; this is offline evidence only.

Additional fields include:

- `initial_tuple` and `reset_tuple`: STATUS, pending, ACK, loader status, entry,
  words, with `initial_valid`/`reset_valid` indicating complete captured tuples,
  **not** successful policy acceptance. Per-session observed arrays also retain
  partial discovery reads when Runtime rejects before returning a tuple.
- Initial/reset ENABLE and validity flags.
- `old_snapshot_before`, `old_snapshot_after`, `old_retired`, decoded sequence,
  and `old_snapshot_mask`: bits `1/2/4/8` indicate successful before/low/high/after
  reads. Mask bits indicate observations, not matches. The initial snapshot is
  retained; a separate read-only pre-reset recheck does not overwrite it.
- `old_memory`, `old_memory_mask`: per-word observed old DDR values.
- `epoch_observed: false` unconditionally.

`gpu_may_be_running` is set **before** calling start and cleared **only** on the
exact clean `6/1` terminal. Start failure, timeout, fault, or contradictory/extra
terminal bits keep it true. Snapshot/final-memory failures after clean completion
leave it false, without claiming overall success. Transport uncertainty and
`may_have_outstanding` are independently retained. Timeout may leave GPU work
running even if both transport flags are false. No catch handler accesses CSR or
DDR; errors use only cached observations. Process/worker exit does not imply drain.

A PASS leaves STATUS `6`, pending `9`, ACK `0x00050000`, snapshot sequence `5`,
and the committed image intact. **This runner cannot be rerun from its own PASS**:
it intentionally accepts only the first runner's ACK/snapshot sequence `2`.
Never alter the gate, retry after a partial failure, or clear events just to make
the runner accept a changed board state. Recovery belongs to the external owner.

## Exact independent build and offline test commands

From the repository root; no CMake or shared-runner integration is added:

```sh
mkdir -p build/modular_board_relaunch
g++ -std=c++17 -Wall -Wextra -Wpedantic -Werror -O2 -Idriver/src tests/test_modular_board_relaunch.cpp driver/src/modular_board_relaunch_flow.cpp driver/src/modular_board_sentinel_flow.cpp driver/src/modular_runtime.cpp -o build/modular_board_relaunch/test_modular_board_relaunch
build/modular_board_relaunch/test_modular_board_relaunch
g++ -std=c++17 -Wall -Wextra -Wpedantic -Werror -O2 -Idriver/src driver/src/modular_board_relaunch.cpp driver/src/modular_board_relaunch_flow.cpp driver/src/modular_board_sentinel_flow.cpp driver/src/modular_runtime.cpp driver/src/modular_linux_transport.cpp -o build/modular_board_relaunch/modular_board_relaunch_native
python3 tests/test_modular_board_relaunch_cli.py -v
aarch64-linux-gnu-g++ -std=c++17 -Wall -Wextra -Wpedantic -Werror -O2 -static -Idriver/src driver/src/modular_board_relaunch.cpp driver/src/modular_board_relaunch_flow.cpp driver/src/modular_board_sentinel_flow.cpp driver/src/modular_runtime.cpp driver/src/modular_linux_transport.cpp -o build/modular_board_relaunch/modular_board_relaunch_aarch64
aarch64-linux-gnu-g++ -std=c++17 -Wall -Wextra -Wpedantic -Werror -O2 -static -Idriver/src tests/test_modular_board_relaunch.cpp driver/src/modular_board_relaunch_flow.cpp driver/src/modular_board_sentinel_flow.cpp driver/src/modular_runtime.cpp -o build/modular_board_relaunch/test_modular_board_relaunch_aarch64
```

Sanitizer commands (non-PIE avoids host ASan address-layout instability):

```sh
g++ -std=c++17 -Wall -Wextra -Wpedantic -Werror -O1 -g -fsanitize=address,undefined -fno-omit-frame-pointer -fno-pie -no-pie -Idriver/src tests/test_modular_board_relaunch.cpp driver/src/modular_board_relaunch_flow.cpp driver/src/modular_board_sentinel_flow.cpp driver/src/modular_runtime.cpp -o build/modular_board_relaunch/test_modular_board_relaunch_sanitized
ASAN_OPTIONS=detect_leaks=1 UBSAN_OPTIONS=halt_on_error=1 build/modular_board_relaunch/test_modular_board_relaunch_sanitized
g++ -std=c++17 -Wall -Wextra -Wpedantic -Werror -O1 -g -fsanitize=address,undefined -fno-omit-frame-pointer -fno-pie -no-pie -Idriver/src driver/src/modular_board_relaunch.cpp driver/src/modular_board_relaunch_flow.cpp driver/src/modular_board_sentinel_flow.cpp driver/src/modular_runtime.cpp driver/src/modular_linux_transport.cpp -o build/modular_board_relaunch/modular_board_relaunch_native_sanitized
ASAN_OPTIONS=detect_leaks=1 UBSAN_OPTIONS=halt_on_error=1 MODULAR_BOARD_RELAUNCH_BIN="$PWD/build/modular_board_relaunch/modular_board_relaunch_native_sanitized" MODULAR_BOARD_RELAUNCH_TEST_BIN="$PWD/build/modular_board_relaunch/test_modular_board_relaunch_sanitized" python3 tests/test_modular_board_relaunch_cli.py -v
```

Verified offline 2026-10-18:

- Native C++: **675 cases, 50,520 checks**, including **151 injected transport
  failures**, one for every forwarded operation of a successful run. Checks
  include identical operation prefixes and no operation after the injected
  failure, exact initial bitwise gates, zero writes on old state/DDR mismatch,
  supervisor order/lifetimes, reset-only-after-validation, reset/rediscovery
  rejection, real W1C, reload, timeout/fault/ACK/readback/snapshot/poison/result
  mismatch, conservative launch state, and session construction failure.
- ASan/UBSan: same C++ counts, no findings.
- Python: **14 tests** passing normally and with ASan/UBSan executables. Only
  temporary regular images, rejected unmapped memfds, and mock JSON fixtures;
  no character device opens, MMIO mapping, or physical worker launches.
- Strict `-Werror` native runner/tests and **static AArch64 runner/tests** built.
  AArch64 binaries were not executed or transferred.
- Unchanged sentinel C++ regression: **192 cases, 13,462 checks, 107 injected
  transport failures** passing.

Mocks do not prove real cache attributes, AXI drainage, hardware execution,
supervisor timeout behavior, or physical epoch. No new physical PASS is claimed.

## Privileged invocation example — documentation only, not executed

Only the external operator may run this after independently checking every
precondition above. Example assumes the AArch64 runner and exact image have
already been staged together in the current directory and the verified device
is still `/dev/uio4`. The opener explicitly supplies full `O_SYNC` for DDR;
shell redirection alone does not. This is **not** a deployment/programming step.

```sh
sudo python3 -c '
import os
control = os.open("/dev/uio4", os.O_RDWR)
ddr = os.open("/dev/mem", os.O_RDWR | os.O_SYNC)
os.set_inheritable(control, True)
os.set_inheritable(ddr, True)
binary = "./modular_board_relaunch_aarch64"
os.execv(binary, [binary, "--control-fd", str(control), "--ddr-fd", str(ddr),
                 "--image", "./modular_sentinel.hex", "--timeout-ms", "1000",
                 "--poll-budget", "1000"])
'
```

Enter any sudo password directly in the operator's terminal, never in chat.
On **any** FAIL/timeout, preserve stdout/stderr and stop; do not rerun, probe,
reset, re-poison or program as an automatic follow-up. The external recovery
owner decides the next action using the cached diagnostics and recovery plan.