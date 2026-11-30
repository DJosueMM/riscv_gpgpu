# Experimental Linux mapped access and process supervision

This library opens **no device paths** and has **no board defaults**. It takes
an already-open descriptor and explicit mapping geometry. Its source files are
[the header](../../driver/src/modular_linux_transport.h),
[implementation](../../driver/src/modular_linux_transport.cpp),
[standalone tests](../../driver/src/test_modular_linux_transport.cpp), and this
document. CMake and the shared native runner include the fixture-only tests and
the [CSR-only probe](../../driver/src/modular_csr_probe.cpp), whose conditional
operator procedure is in the [board handoff](../reproducibility/modular_board_handoff.md).
Production RTL and deployment scripts are unchanged.
No live board or device access is needed for the tests.

## Safety and the existing Transport contract

**A volatile mmap load/store cannot bound a hung bus.** A CPU can remain blocked
in the access or in its following barrier. A signal, timeout, process termination,
descriptor close or unmap is not transaction cancellation or proof of drainage.

There are two deliberately distinct classes in namespace `modular_linux`:

* `BlockingMmioAccess` is a raw, explicitly **unbounded** MMIO primitive. It does
  **not** derive from `modular_runtime::Transport`, cannot be passed to `Runtime`,
  and does not catch memory-access signals in the calling process.
* `SupervisedTransport` derives from the **exact existing** `Transport` interface,
  with `noexcept` read/write overrides. Only its forked worker performs MMIO.
  Parent calls use a finite IPC deadline and permanently fail closed on ambiguous
  failure. `mayHaveOutstanding()` explicitly reports that the hardware/worker
  may still own an access; `uncertain()` reports permanent local poisoning.

**A deadline is not hardware drainage.** The
[runtime transport contract](modular_runtime.md#transport-and-address-contract)
now explicitly permits uncertain outstanding work on error. The runtime captures
the virtual `mayHaveOutstanding()` observation in its copied diagnostics and
permanently refuses subsequent I/O after any transport error. Unknown transports
default conservatively to true. Supervision provides **parent-bounded calls**,
not cancellation or a completed-on-error bus guarantee. Never create a fresh
runtime, reset the FPGA, or reclaim its memory domain to bypass that uncertainty.

For a strict completed-on-error transport, a lower-level independently verified
finite hardware/driver completion contract is required. mmap, pread on a UIO
descriptor, and process supervision alone cannot provide one.

## Construction and externally supplied ownership

`Mapping { offset, bytes, bus_base }` specifies a **file offset**, a byte extent,
and the absolute logical bus address of the first mapped byte. Constructors are
`BlockingMmioAccess(fd, mapping)` and
`SupervisedTransport(fd, mapping, timeout_ms)`. There is no filename constructor,
implicit base, default timeout, discovery, or reservation-attestation boolean.

The external owner must establish all of the following before construction:

* Correct descriptor, permission, device-specific mmap offset semantics and
  aperture. For UIO, the map selector and any intra-page device displacement must
  be handled externally; this API does not parse UIO metadata or add displacement.
  Only directly representable page-aligned mapping starts are supported.
* Safe physical range and address width, Device/uncached attributes as required,
  clocks, reset state, interconnect reachability and power. There is no claim that
  a mapped file offset or successful mmap validates a physical address.
* Reserved-memory exclusion from Linux, firmware and other masters where relevant.
  Successful construction is **not** a reservation, IOMMU, cache-coherence,
  privilege, deployment, or board-safety check. No sysfs/device tree is inspected.
* Exclusive ownership across processes, threads, debuggers and bus masters,
  including the entire lifetime of any uncertain worker/request. No other actor
  may reset, reload, access or reclaim that domain while it may be outstanding.

The library duplicates the borrowed descriptor with `F_DUPFD_CLOEXEC`, creates
`PROT_READ | PROT_WRITE`, `MAP_SHARED` mappings, and closes the duplicate after
mmap. The caller retains ownership of its original fd and can close it after
construction. Mappings retain the backing object independently. The child closes
its inherited copy of the supplied fd, retaining only the mapping and worker
socket for this library. The parent unmaps its own view before construction
returns; the child inherits and retains its private mapping reference.

Offsets must be page aligned, nonnegative/representable in 64-bit `off_t`, and
the extent must not exceed its representable range. `bytes` must be at least 4
and a multiple of 4; `bus_base` must be word aligned and its complete inclusive
range must fit `uint64_t`. Subtraction-based bounds checks prevent overflow,
wraparound and truncation aliases. A four-byte range ending at `UINT64_MAX` is
allowed. No universal 32-bit bus-address limitation is imposed or guessed.
File extent is **not** inferred with fstat: many device fds do not describe an
ordinary file size. A mapping beyond a regular file's end can construct normally
but fault on access; the SIGBUS test exercises this explicitly.

Constructors can throw `std::invalid_argument`, `std::system_error`, or other
construction-time exceptions. Allocation, mmap, fork and teardown are **not**
covered by the per-transaction deadline. Constructor failure unwinds resources;
a failed fork starts no worker. Neither class is copyable or movable.

### Fork/process restrictions

Create before starting threads. There is no mutex or cross-thread arbitration;
serialize all methods and destruction externally. The worker executes C++ MMIO
code after fork, so this is not a general fork-after-threads facility. Do not
fork/exec with a live parent object, share it across processes, or create another
supervisor that inherits a live supervisor's parent socket. Inherited socket
copies can prevent EOF and hence prevent worker exit. Unrelated inherited fds,
address-space contents and signal dispositions are not globally sanitized:
launch from a controlled process, with no unrelated live I/O ownership. CLOEXEC
prevents exec leakage, **not fork inheritance**. This worker is not a sandbox.
Arrange ordinary SIGCHLD disposition and external eventual child reaping.

## Access semantics and errors

Both APIs use `read32(uint64_t)` returning `modular_runtime::Read32` and
`write32(uint64_t, uint32_t, uint8_t strobes = 15)` returning an error byte.
Addresses are absolute and must identify a complete aligned 32-bit word inside
the mapping. All 64 address bits are checked before computing a pointer.

Only strobes **15** are accepted, including for zero-valued writes. Every other
strobe value, including zero or high reserved bits, is rejected before I/O.
There is no read-modify-write emulation, byte-store substitution, readback,
automatic retry, or hidden register read, since registers can have side effects.
Each successful operation performs exactly one volatile 32-bit load/store with
compiler/CPU barriers before and after. AArch64 uses `dsb sy` with a memory
clobber on both sides; other builds use a sequentially consistent atomic fence
as a **host-test fallback**, not a portable Device-memory guarantee. Register
values use native endianness; intended device targets are little-endian AArch64.
Correct mapping attributes remain the caller's responsibility. Barriers neither
fix cache attributes nor make an interconnect with posted/early acknowledgments
report peripheral-level completion.

Error **0** means the CPU operation and its barriers returned in the worker (or
the raw caller). Error **3** is the synthetic fail-closed platform code; it is
**not an observed AXI DECERR**. Raw mappings do not expose an AXI response and
cannot truthfully distinguish SLVERR/DECERR or prove peripheral acceptance.
On failure, read data is zero and must not be used as register contents.

Locally invalid addresses/strobes return 3 without sending IPC and do not poison
an otherwise healthy supervisor. The runtime nevertheless marks itself uncertain
on *any* error, as before. Every IPC failure, deadline expiry, sequence exhaustion,
worker fault/EOF or malformed response permanently sets both `uncertain()` and
`mayHaveOutstanding()`. Conservative true does not prove there *is* outstanding
MMIO; it means completion/drainage has not been established. Both flags initially
are false. The outstanding flag does not describe whether the GPU is executing
an already accepted launch; it only describes uncertain transport work.

## IPC deadline and failure lifecycle

The supervisor uses a CLOEXEC `AF_UNIX`, `SOCK_SEQPACKET` socket pair. Fixed-size
local request packets carry a strictly increasing 64-bit sequence, full 64-bit
address, operation, data, strobes and reserved field; responses carry sequence,
data and error. Exact packet sizes and response sequence are checked. No wire
protocol with another machine or separately built executable is implied.
There is at most one submitted request and no retry after a completed send.

`timeout_ms` is explicitly required and limited to **1..1000 ms**. Each parent
operation uses one `CLOCK_MONOTONIC` deadline across send/read waits and EINTR or
EAGAIN handling. The parent socket is nonblocking and uses `MSG_DONTWAIT` and
`MSG_NOSIGNAL`; no blocking send/receive or SIGPIPE handler is required. Rounded
millisecond poll waits and Linux scheduling can overrun the nominal timeout;
this is a finite waiting budget, **not a hard real-time wall-clock guarantee**
against arbitrary process descheduling or a broken kernel. Subsequent poisoned
calls fail immediately with no IPC, diagnostics, reset, drain attempt or retry.
No mutex wait or MMIO is present in parent read/write calls.

The worker blocks on its own socket and performs raw MMIO serially. It installs
SIGBUS/SIGSEGV handlers which only `_exit`; the parent treats EOF as uncertainty.
This catches ordinary synchronous mapping faults, not every asynchronous ARM
SError, machine check, kernel failure, or system-wide lockup. A worker stuck in a
bus access can remain stuck indefinitely, and can complete its side effect much
later. Even a queued request not yet started can execute after parent timeout.

There is **no automatic kill, signal, reset, transaction cancellation, follow-up
read or recovery API**. `workerPid()` is a read-only observation aid, not a
cancellation facility. Destroying the supervisor closes its socket and calls
`waitpid(pid, ..., WNOHANG)` **once**, never a blocking wait or kill. A normally
idle worker exits when it reads peer EOF. If a request was queued before close,
the worker can still perform it and then fail sending the reply. Closing a
socket therefore does not cancel even a request that has not reached MMIO yet.

A stuck/stopped worker retains its mapping, socket and inherited process
resources, potentially for the lifetime of the system. A worker exiting after
the destructor's nonblocking check can become a zombie; the application/service
must arrange eventual `waitpid(..., WNOHANG)` reaping (record the PID first).
There is no hidden reaper thread, blocking destructor or guaranteed cleanup of
an uninterruptible worker. Reaping a dead worker is **not** proof of hardware
drainage. The application must preserve uncertainty independently after object
destruction and must not use a new object, new runtime or reopened descriptor
as recovery. Reuse requires external evidence of drained hardware and exclusive
ownership; this library provides neither that evidence nor a recovery sequence.

## Standalone validation (no devices or board)

The tests use `memfd_create` anonymous ordinary files. The only path opened by
the test is its own anonymous file through procfs, read-only, to test mapping
protection failure. They do not open `/dev/mem`, UIO, another device, or SSH.
Test-only `SIGSTOP`/`SIGCONT` produce deterministic delayed workers; production
code never sends signals. A timed-out write is explicitly verified to execute
after destruction when the test resumes the child, demonstrating **no cancellation**.

Build independently with C++17, GNU/Linux declarations (`-D_GNU_SOURCE`), and
64-bit file offsets (native on x86-64/AArch64; otherwise `-D_FILE_OFFSET_BITS=64`).
Link the implementation, standalone test, and existing runtime implementation
for the runtime failure-policy case. CMake registers the library, transport tests,
and the read-only CSR probe. For example, from the repository root:

```sh
g++ -std=c++17 -D_GNU_SOURCE -Wall -Wextra -Wpedantic -Werror -O2 \
  driver/src/modular_linux_transport.cpp driver/src/modular_runtime.cpp \
  driver/src/test_modular_linux_transport.cpp -o /tmp/test-modular-linux-transport
/tmp/test-modular-linux-transport
```

Use `-g -O1 -fsanitize=address,undefined -fno-omit-frame-pointer` instead of
`-O2` for native sanitizer validation. Children use `_exit`, so child leak
sanitizer finalizers are not run; parent ASan/UBSan and descriptor-lifecycle
checks do not prove cleanup of a permanently hung worker.

Replacing `g++` with `aarch64-linux-gnu-g++` cross-compiles the same library and
test executable, including the actual `dsb sy` instructions. Do **not** execute
that binary on a live board as part of this validation. Local test coverage:

1. Invalid fd, closed fd, read-only backing, offsets, extents, timeout bounds,
   overflow and exception-path descriptor cleanup.
2. Raw and supervised reads/writes, full 64-bit bases, nonzero file offsets,
   upper-address edge, alignment, bounds, truncation aliases and rejected strobes.
3. Mapping backing lifetime after caller fd close and shared-write visibility.
4. Ordered supervisor round trips via the existing `Transport` virtual API.
5. Read and write deadlines, permanent poison, fast subsequent rejection,
   nonblocking destruction and explicitly demonstrated late write side effects.
6. Child SIGBUS containment, EOF failure, runtime uncertainty/no-reset behavior,
   repeated EINTR without refreshing deadlines and normal child/descriptor cleanup.

These checks do not test real MMIO, physical mappings, actual AXI responses,
cache attributes, reserved-memory correctness, posted hardware writes, a truly
hung bus, fault containment on silicon, or board deployment. Allocation/fork
failure injection, corrupted private IPC packets and arbitrary hostile callers
are not exhaustively tested.

Validation performed locally: **10 cases / 805 checks** passed in both strict
native and ASan/UBSan builds. The unchanged runtime regression passed **6 suites /
8531 checks / 684 injected transport failures**. The same source and test binary
cross-compiled successfully for Linux AArch64 and was **not executed** on a board.
