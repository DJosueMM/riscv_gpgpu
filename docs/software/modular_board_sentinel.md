# Controlled, single-run physical modular DDR sentinel

Standalone runner: [driver/src/modular_board_sentinel.cpp](../../driver/src/modular_board_sentinel.cpp).
Testable policy/orchestration: [header](../../driver/src/modular_board_sentinel.h),
[implementation](../../driver/src/modular_board_sentinel_flow.cpp).
CMake and the shared native runner include the runner and C++ policy fixtures.
The shared runtime and transport are unchanged.

## Preconditions and non-approval

The operator reported corrected HPM32 image discovery on 2026-10-17:
ID `0x4d435301`, version `0x10000`, capabilities `0xf`, loader `0x4c445231`;
status, pending, ACK, loader status, entry and words all zero; no uncertainty.
This is operator-supplied evidence, **not a physical execution of this runner**.
No board connection, device access, sudo, programming or physical DDR test was
performed while implementing/testing it.

Before invocation the external owner must establish compatible loaded hardware,
exclusive control/DDR ownership (including other processes, threads and debug
agents), reserved DDR safety, correct mapping/cache attributes, no conflicting
aliases, and a recovery plan. CSR identity and `O_SYNC` do not establish these.
Launch before threads, with no other live supervisor sockets in the process.
Descriptor numbers are borrowed, not closed in the parent or opened by path.
The only path opened by the runner is the explicit image input.

## Exact CLI and mappings

Five mandatory option/value pairs, in any order:

```text
modular_board_sentinel --control-fd N --ddr-fd N --image PATH --timeout-ms N --poll-budget N
```

No default device opens, offset/base overrides, test/fixture flags, resets,
retries or FPGA programming. Different nonnegative descriptor numbers are
required. Timeout is `1..1000` milliseconds **per transport access**;
poll budget is `1..1000000` runtime wait iterations. Numeric values accept
unsigned decimal or `0x` hexadecimal; duplicates/unknowns/trailing junk fail.

Both supplied descriptors must be read/write character devices, verified by
`F_GETFL`/`fstat`. DDR additionally requires the **full** `O_SYNC` flag combination;
`O_DSYNC` alone is insufficient. Regular files and memfds are rejected regardless
of their flags. This checks descriptor policy, not which device a descriptor
names and not the actual hardware memory attributes.

| Space | Caller-supplied descriptor | mmap offset | bytes | bus base |
| --- | --- | --- | --- | --- |
| Control | UIO map0, expected board UIO4 | `0` | `0x10000` | `0xa0000000` |
| DDR | synchronously opened physical memory descriptor | `0x60000000` | `4096` | `0x60000000` |

Mappings are fixed in the executable, not inferred from bus addresses. No IRQ
file operations or IRQ-mask writes are used.

## Image and ordered policy

The entire image is parsed and checked **before any device descriptor operation**.
It must contain exactly seven lines of eight hex digits, representing this exact
compiled vector (optional final newline; no comments, spaces, blank lines or CRLF):

```text
00001537
12350513
600005b7
00a5a023
0005a503
00a5a223
0000302b
```

This matches the actual offline [DDR artifact](../../build/modular_sentinel_ddr/modular_sentinel.hex).
It stores `0x1123` at `0x60000000`, loads it, stores at `0x60000004`, then halts.
No other program or entry is accepted, including through the unit API.

One invocation does exactly this, stopping immediately on failure:

1. Fresh control supervisor, `Runtime::discover()`, exact identity including
   capabilities `0xf`; require **all six** status/pending/ACK/loader status/entry/
   words values zero. No writes. Destroy supervisor.
2. Fresh DDR supervisor. Write word0 `0xdead`, read/check it, then write word1
   `0xbeef`, read/check it. Checking each before the next write makes a first-word
   mismatch stop before the second write. Destroy supervisor.
3. Fresh control supervisor. Discover and check the same exact fresh-idle gate
   again. `Runtime::load(image, 0)`, `start(15)`, one `wait()`. Require clean
   completion status `6` and pending `1`. Snapshot, require retired count `7`
   (runtime also verifies snapshot sequence). Destroy supervisor.
4. Only after the clean terminal and correct snapshot, fresh DDR supervisor.
   Read/check word0 and then word1, both `0x1123`. No writes. Destroy supervisor.

No supervisor object survives into the next factory call/fork, so a new worker
cannot inherit a previous supervisor's parent socket. Destruction uses the
existing nonblocking library reaping; it does **not** wait for worker exit or
prove hardware drainage. A failed operation never creates the next supervisor.

### Runtime prelaunch W1C adaptation

The unchanged shared `Runtime::start()` normally writes `0xf` to IRQ pending.
The local guard **never forwards an IRQ-pending write**. It acknowledges that
one exact would-be clear as a local no-op only after a successful zero-pending
read and no intervening forwarded write. Runtime still performs its subsequent
zero-pending check. Any other pending write fails closed. The guard permits only
START and SNAPSHOT command opcodes, never reset/halt/resume. This is intentionally
not an IRQ-clear operation or recovery path. Exclusive ownership remains crucial:
it cannot eliminate hardware races between separate CSR transactions.

## Result and uncertainty

Except `--help`, stdout contains one JSON object; stderr may explain preflight
errors. Exit `0` = complete validated sentinel; `2` = argument/image/descriptor
preflight rejection; `3` = orchestration/transport/runtime/memory failure.
Failure stops without diagnostic follow-up reads, retries, clear or reset.

JSON includes phase, stable error label, numeric shared runtime error when
applicable, cached runtime diagnostic/validity fields, completion/poll count,
snapshot value/sequence/validity, poison/final words with per-word validity masks,
and session records. Each record contains worker PID (or `-1` before creation),
transport uncertainty/outstanding flags and forwarded read/write counts.
Suppressed prelaunch W1C is counted separately, never as a forwarded write.
Session `phase` identifies session creation; top-level `phase` identifies the
actual failure step (load/start/wait/snapshot etc.).

Session `observed` arrays cache the most recent successful reads, indexed by
`observed_mask`: ID, version, capabilities, loader ID, status, pending, ACK,
loader status, entry, words. The initial session retains the untouched discovery
tuple; later control records may include post-launch/metadata observations.
Invalid/missing fields must not be interpreted as observed zero.

`gpu_may_be_running` becomes conservatively true before attempting start, and
only becomes false on exact clean completion. In particular wait poll-budget
timeout can leave the GPU running **even when `uncertain` and
`may_have_outstanding` are both false**. A transport timeout/error can additionally
leave a worker and hardware transaction outstanding. Session transport flags and
runtime uncertainty are distinct (for example snapshot/ownership mismatches).
Never treat process exit or a parent-bounded operation as hardware cancellation.
The timeout bounds parent-side transport IPC, not hardware execution, total run
duration, image I/O, descriptor checks, mapping, fork, or memory allocation.

A successful run intentionally leaves halted state, the loaded image, command
ACK and DONE/SNAPSHOT events intact. A second invocation must fail fresh-idle;
there is no automatic re-arm. Recovery/replacement belongs to the external owner.

## Independent build and offline tests

Run from the repository root. These are the exact standalone commands; there is
also CMake/shared-runner integration. They do not access any board devices.

```sh
mkdir -p build/modular_board_sentinel
g++ -std=c++17 -Wall -Wextra -Wpedantic -Werror -O2 -Idriver/src tests/test_modular_board_sentinel.cpp driver/src/modular_board_sentinel_flow.cpp driver/src/modular_runtime.cpp -o build/modular_board_sentinel/test_modular_board_sentinel
build/modular_board_sentinel/test_modular_board_sentinel
g++ -std=c++17 -Wall -Wextra -Wpedantic -Werror -O2 -Idriver/src driver/src/modular_board_sentinel.cpp driver/src/modular_board_sentinel_flow.cpp driver/src/modular_runtime.cpp driver/src/modular_linux_transport.cpp -o build/modular_board_sentinel/modular_board_sentinel_native
python3 tests/test_modular_board_sentinel_cli.py -v
aarch64-linux-gnu-g++ -std=c++17 -Wall -Wextra -Wpedantic -Werror -O2 -static -Idriver/src driver/src/modular_board_sentinel.cpp driver/src/modular_board_sentinel_flow.cpp driver/src/modular_runtime.cpp driver/src/modular_linux_transport.cpp -o build/modular_board_sentinel/modular_board_sentinel_aarch64
aarch64-linux-gnu-g++ -std=c++17 -Wall -Wextra -Wpedantic -Werror -O2 -static -Idriver/src tests/test_modular_board_sentinel.cpp driver/src/modular_board_sentinel_flow.cpp driver/src/modular_runtime.cpp -o build/modular_board_sentinel/test_modular_board_sentinel_aarch64
```

Sanitizer commands (non-PIE avoids host ASan address-layout instability):

```sh
g++ -std=c++17 -Wall -Wextra -Wpedantic -Werror -O1 -g -fsanitize=address,undefined -fno-omit-frame-pointer -fno-pie -no-pie -Idriver/src tests/test_modular_board_sentinel.cpp driver/src/modular_board_sentinel_flow.cpp driver/src/modular_runtime.cpp -o build/modular_board_sentinel/test_modular_board_sentinel_sanitized
ASAN_OPTIONS=detect_leaks=1 UBSAN_OPTIONS=halt_on_error=1 build/modular_board_sentinel/test_modular_board_sentinel_sanitized
g++ -std=c++17 -Wall -Wextra -Wpedantic -Werror -O1 -g -fsanitize=address,undefined -fno-omit-frame-pointer -fno-pie -no-pie -Idriver/src driver/src/modular_board_sentinel.cpp driver/src/modular_board_sentinel_flow.cpp driver/src/modular_runtime.cpp driver/src/modular_linux_transport.cpp -o build/modular_board_sentinel/modular_board_sentinel_native_sanitized
ASAN_OPTIONS=detect_leaks=1 UBSAN_OPTIONS=halt_on_error=1 MODULAR_BOARD_SENTINEL_BIN="$PWD/build/modular_board_sentinel/modular_board_sentinel_native_sanitized" MODULAR_BOARD_SENTINEL_TEST_BIN="$PWD/build/modular_board_sentinel/test_modular_board_sentinel_sanitized" python3 tests/test_modular_board_sentinel_cli.py -v
```

Verified offline on 2026-10-17:

- Native C++ fixtures: **192 cases, 13,462 checks**, including **107** injected
  failures (every forwarded operation in the successful run); ASan/UBSan same,
  no findings. Covers zero writes on identity/nonfresh state, ordering/lifetimes,
  both poison/results, readback failures, wait timeout, faults, ACK/staging and
  snapshot failures, malformed/wrong images, and strict parser/descriptor policy.
- Python executable/JSON fixtures: **13 tests**, normal and ASan/UBSan pass.
  Only temporary regular image files and unmapped empty memfds; complete JSON
  runs come from the **test binary's** mock-only `--json-fixtures` option.
- Native runner and static AArch64 runner/tests compile with C++17 strict
  warnings as errors. AArch64 binaries were **not executed** or transferred.
- Fixtures do not model real MMIO, caches, AXI, worker hangs, PS configuration,
  or a physical kernel. No claim of physical sentinel success.