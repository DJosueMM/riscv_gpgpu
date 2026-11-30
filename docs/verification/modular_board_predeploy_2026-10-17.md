# Modular KV260 pre-deployment inspection — 2026-10-17

## Scope and actions

The user authorized continuing bitstream packaging, physical transport and board
validation. Local packaging and transport tests were completed. Board inspection
used noninteractive SSH with existing host-key verification and **read-only**
commands. No privilege escalation, device open, FPGA programming, memory write,
reset, reboot, device-tree modification or IRQ configuration was performed.
Subsequently the user independently ran a privileged read-only iomem capture
and supplied its output. An agent noninteractive sudo attempt had returned
`a password is required`; no password was handled or stored.

## Local evidence

- [Package flow](../../fpga/scripts/package_modular_kv260.tcl) reused the routed
  checkpoint, rechecked timing/routing/DRC and generated the BIT and FPGA Manager
  BIN. [Package verification](../../scripts/package_modular_kv260.py) `--check`
  passes; `runtime_approval` remains false.
- BIN SHA-256:
  `dc65de9a9795eaeb8b0775c63ee4913cc77c27f9542d747831f08602b0e36d44`.
- Routed checkpoint was bound at package preparation, not historically at its
  original build. This limitation is retained in the manifest, not presented as
  a source-to-route attestation. See [packaging contract](../reproducibility/modular_package.md).
- Native common runner: **16/16 CTest entries PASS**, including Linux transport,
  runtime mocks, actual HLS-model runtime execution and artifact fixtures.
  Package Python suite: 14 tests; prior artifact/manifest/board-contract suites
  also pass (99 Python tests total).
- Runtime mocks: six suites, 9,215 checks, 684 injected transport failures;
  Linux transport: ten cases, 805 checks. AArch64 cross-compilation passes.
  Physical transport was **not run on the board**.

## Observed board facts

- Existing SSH alias resolves to the Kria; the board reports `aarch64`,
  unprivileged UID 1000, FPGA Manager state `operating`, and installed fpgautil.
  `operating` does **not** identify the loaded image or prove it is modular.
- The readable device tree uses two address cells and two size cells.
  Reserved node `riscv_gpgpu@60000000` has `reg` bytes
  `00000000600000000000000004000000`: base **0x60000000**, size **0x04000000**.
  Its `no-map` property exists. A separate PMU reservation exists at 0x7ff00000.
  The node has no `compatible` property. Do not invent a normalized owner label
  merely to satisfy the offline checker's expected contract.
- The initial unprivileged iomem read was redacted. The user then supplied an
  unredacted `sudo cat /proc/iomem` capture. Its relevant contiguous ranges are:

  ```text
  00000000-5fffffff : System RAM
  60000000-63ffffff : reserved
  64000000-7fefffff : System RAM
  7ff00000-7fffffff : reserved
  ```

  The target is a separate 64 MiB reservation outside System RAM. No nested
  resource is shown within it. This resolves the redacted-address blocker, but
  a generic `reserved` label does not identify an exclusive software owner or
  prove that no process/firmware has mapped it. The excerpt above is not a full
  captured-input artifact for the offline checker. The full output supplied
  by the user also contains no resource at the PL control aperture 0xa0000000;
  that absence does not imply missing hardware or permission to access it.
- Further read-only sysfs inspection identifies **uio4** as `fabric`, version
  `devicetree`, driver `uio_pdrv_genirq`, map0 `fabric@A0000000`, address
  **0xa0000000**, size **0x10000**, offset zero. Its aperture matches the
  modular shell's control address, but does not identify the currently loaded
  image. UIO mmap map0 uses file offset zero, not the physical bus address;
  the transport's `bus_base` would be 0xa0000000. This remains a candidate,
  not a qualified runtime mapping/cache policy.
- UIO0..3 are Xilinx AXI performance monitors, not the GPGPU control device.
  All UIO device nodes are root-only (`0600`); `/dev/mem` is root/kmem `0640`.
  No device was opened and no permissions were changed.
- FPGA Manager still reports `operating` without a readable firmware identity.
  Configfs lists overlays `k26-starter-kits_image_1` and `pynq`; their names do
  not prove the running bitstream identity or compatibility with the new shell.
  A process-name filter found no GPGPU/sentinel/devmem/FPGA/benchmark/Rodinia
  client. This heuristic is **not** proof of exclusive ownership or quiescence.

## Blockers and next required evidence

**No deployment performed.** Before any programming or MMIO/DDR access, obtain:

1. Actual reservation ownership/consumer evidence. The user-provided unredacted
  iomem capture establishes the physical reservation but not exclusive use.
  No password or secret should be sent through chat.
2. Confirmation of exclusive ownership of the FPGA and the entire reserved DDR
   window, plus a drained boundary for replacing the currently operating image.
3. Verified CPU mapping/cache attributes and PS firmware clock/reset/DDR setup.
   DT `no-map` alone does not establish those properties.
4. Matching package identity and an explicit rollback/recovery procedure. A local
   package hash and FPGA Manager `operating` do not identify the loaded image.
5. A bounded transport-call and outstanding-transaction ownership policy. Parent
   supervision bounds IPC wait only; it cannot cancel a hung hardware MMIO access.

The [offline contract checker](../reproducibility/modular_board_preflight.md)
must use factual captures and assertions, not fabricated approvals. Even a
consistent offline contract does not approve or prove hardware operation.

## Staging and CSR-only probe increment

The [privileged handoff](../reproducibility/modular_board_handoff.md) records the
staging directory, checked artifact hashes, conditional operator commands and
remaining prerequisites. A static AArch64 read-only probe and the checked BIN
were transferred to an isolated directory under the user's home, not installed
as firmware. Eleven anonymous-file fixture tests passed **on the Kria** with the
actual AArch64 executable. Native CTest now passes **17/17** entries. No UIO/MMIO
or DDR access, programming or permission changes occurred. Existing rollback
candidate hashes were captured, but their recovery suitability is not qualified.

## Fresh full-system regression, 2026-10-17

On the user's request to test the system, the full shared runner `--all`
completed successfully (not merely reused logs):

- 99 artifact/manifest/offline-contract/package Python cases; 17/17 native CTest
  entries, including the separate eleven-case CSR probe fixture suite.
- Seven HLS units each passed C simulation, synthesis and XSim C/RTL co-simulation:
  stage, arbiter, LSU, core, CSR, response router and integrated system.
- All twelve physical-clock RTL suites passed with newly generated HLS RTL and
  fresh PASS marker plus live test-pass checks. The connected KV260 sentinel
  completed two launches/epochs, 24 requests and 24 responses, eight load
  responses and sixteen store acknowledgements in 69,437 clocks/260 logical ticks.
  Both modeled DDR words ended at **0x00001123**. Six busy-loader commands and
  six busy staging writes were rejected, as was one incomplete image commit.
- The actual AArch64 probe again passed eleven anonymous-file tests **on the
  Kria**. Transferred BIN/probe hashes still match. Package `--check` still passes
  after HLS regeneration; historical route binding remains preparation-time only.

These results establish the covered simulation/software regressions, **not a
physical FPGA/DDR execution**. No image was loaded, no UIO/device descriptor was
opened, and no physical CSR/DDR access occurred. Privileged programming and
hardware tests remain conditional on the handoff prerequisites above.

## First physical CSR discovery: identity mismatch

Subsequent operator actions supersede the earlier no-programming status:
the user performed a remote software reboot and reported completing the full
modular BIN load with fpgautil. Boot ID observed after reboot and after load:
`c425422b-b29f-4b2e-9cb0-de2a77115501`. This was a software reboot, not a
confirmed power cycle. FPGA Manager reported `operating`; UIO4 remained
`uio_pdrv_genirq`, base 0xa0000000, size 0x10000, offset zero. These facts alone
do not attest the loaded image hash.

The operator then ran the original CSR probe through a root-opened UIO4 fd.
It exited 3 with `DISCOVERY_FAILED`, error_code 2 (identity), last_address
2684354816 (0xa0000100), transport_error 0, worker PID 3080,
`uncertain: false`, `may_have_outstanding: false`. The four identity reads
returned at the CPU/barrier level, but at least one of ID/version/loader ID
did not match. Actual values were not emitted by that probe. No kernel launch
or DDR access is known to have occurred. This is **not** a transport timeout,
nor evidence of a fixed legacy hang, and CPU success is not observed AXI OKAY.

An improved diagnostic probe caches and emits the four already-read identity
values plus `identity_valid_mask` on failure, without additional physical
reads. A zero value with a clear mask bit is not a valid register reading.
It is staged separately as `modular_csr_probe_diag_aarch64`, SHA-256
`29088ef9f4b265308bc4fcb52351156688088c8b1697c29ee38764ab6ebe1685`.
Eleven fixture-only cases pass natively and on the actual AArch64 executable.
The original executable/package were not overwritten. Next: a single controlled
read-only diagnostic invocation by the operator, not reprogramming or launching.

Cause is **not established**. Do not assume PLL lock delay or consult legacy
STATUS_PLL_LOCKED bits as if they were the modular CSR ABI. Lack of clocks/reset
release would ordinarily stall the AXI path rather than explain arbitrary
successful identity values; verify actual readings before changing RTL/clocks.

### Diagnostic identity values supplied by operator

The improved probe returned mask 15, error_code 2, transport_error 0,
uncertain false, outstanding false, worker 3757. Observed values:

| Offset | Observed | Expected |
| --- | --- | --- |
| 0x000 | 0x4d435301 | 0x4d435301 |
| 0x004 | 0 | 0x00010000 |
| 0x008 | 0 | 0x0000000f |
| 0x100 | 0x4c445231 | 0x4c445231 |

Both ID constants match, including the forwarded HLS CSR ID and the local RTL
loader ID. Do not bypass VERSION/CAPS validation to start execution.

The generated PS XCI configures HPM0 and HPC0 as **128-bit**. The generated
PS initialization source documents these static expected settings:

- FPD_SLCR `afi_fs`, physical 0xfd615000: HPM slave0 width selection bits
  [9:8] = 2 (128-bit; 0=32-bit, 1=64-bit).
- AFIFM0 RDCTRL at 0xfd360000 and WRCTRL at 0xfd360014: bits [1:0] = 0
  (128-bit; 1=64-bit, 2=32-bit).

Reference: generated PS initialization under the modular platform's generated
PS IP, `AFIFM INTERFACE WIDTH` section. Loading a
PL BIN does not execute that generated PS initialization. The boot firmware's
actual configuration is not yet measured. A boot/PL lane-width mismatch is a
testable hypothesis, **not a confirmed root cause**. SmartConnect's intentional
width conversion is not itself a bug. Next diagnostic: operator read-only
capture of these three PS registers; never write static width registers on a
live system to attempt a fix. BusyBox with the devmem applet is installed.

### Measured PS width discrepancy and corrected platform build

Operator read-only capture:

```text
FPD_SLCR_AFI_FS  0x00000000
AFIFM0_RDCTRL    0x000003b0
AFIFM0_WRCTRL    0x000003b0
```

Thus HPM0 width bits [9:8] are 0 (**32-bit**), not the original PL's 128-bit
contract. HPC0 read/write low bits are 0 (**128-bit**), matching that interface.
This establishes a real PS/PL configuration discrepancy consistent with the
observed lane-dependent zero values, but physical recovery is not yet verified.
No static PS register was written. The platform builder now explicitly selects
`PSU__MAXIGP0__DATA_WIDTH=32` and `PSU__SAXIGP0__DATA_WIDTH=128`, checks the
inferred interface widths after BD validation and records them in the summary.

Original local platform and package were preserved under
`build/archive_hpm128_20261017`. The corrected platform was rebuilt from staged
inputs with `-test-control -implement`: boundary test passed (13 reads, seven
writes, actual generated HLS); all 13,351 routable nets routed; WNS 3.585 ns,
WHS 0.011 ns; DRC zero findings/errors. BIT/BIN packaging and `--check` pass.
New routed checkpoint SHA-256:
`751e610416de279b7b63f3017dcb0c11d44c3b4190d4fd99aef08f6320535abf`.

Corrected BIN SHA-256:
`a720a3207fe7309ac3edad71895accf3277147ce9a0343328ce6ef5c06e188d4`.
Staged separately on the Kria under
`/home/ubuntu/modular_predeploy/2026-10-17-hpm32`, with manifest/summary and
the diagnostic probe; both BIN/probe hashes checked remotely. The original
remote directory is unchanged. **Corrected image not yet loaded.** The next
operator step is full loading this new BIN, followed by one CSR discovery;
do not alter the live PS widths or bypass VERSION/CAPS checks. No kernel or
DDR operation has been authorized by an identity success alone.

### Corrected image physical discovery PASS; DDR runner staged

Operator reports corrected BIN loaded successfully (135 ms) and probe returned
`CSR_IDENTITY_MATCH`: ID 0x4d435301, VERSION 0x00010000, CAPS 15,
loader 0x4c445231; status/pending/ACK/loader status/entry/words all zero;
worker 5422, uncertainty/outstanding false. Correcting HPM0 to the measured
32-bit firmware configuration resolved the observed identity-read failure.
This establishes physical CSR ABI behavior, not DDR/core execution or full
bitstream provenance.

The [controlled sentinel runner](../software/modular_board_sentinel.md) is now
integrated: fresh-idle discovery, two-word poison/readback, exact compiled
seven-word image load, one START, bounded polling, retired-count snapshot,
then final two-word verification. No automatic reset/retry; wait timeout
explicitly preserves possible running GPU state. Sequential supervisors avoid
inheriting another live supervisor's socket. DDR descriptor requires O_SYNC;
that flag alone is not proof of cache attributes or ownership.

Native runner regression: 18/18 entries PASS. New C++ fixtures: 192 cases,
13,462 checks and 107 injected failures, also PASS on the Kria's AArch64 CPU
with mocks only. Thirteen executable/JSON Python fixtures pass locally.
New runner and image staged in the HPM32 directory, hashes equal locally and
remotely:

- Runner: `3ca47a7f126a37d1ed55a0c6fe1f24350dc4b765b8b3783c1c7aea2ed1b24520`.
- HEX: `edb5b016845542b49afb115af1da01882fc268eef362c7429bfb90739bbc7d70`.

**Physical sentinel not yet run.** Next operator action opens UIO4 and /dev/mem
with O_RDWR (DDR additionally O_SYNC), passes inherited fds to the runner and
retains its single JSON. Only bytes 0x60000000..0x60000007 are written in DDR.
Expected memory words are both 0x1123 and retired count seven. A second run is
deliberately refused because terminal/image/event state is retained.

### First physical DDR sentinel PASS

The operator ran the staged runner once through root-opened UIO4 and O_SYNC
physical-memory descriptors and supplied its full JSON (SSH exit 0). The
[captured result](modular_sentinel_2026-10-17.json) preserves that output with
artifact hashes checked before invocation and explicit provenance limitations.

- `result=PASS`, phase complete; no runtime/transport error, no uncertainty,
  no reported outstanding transport work, GPU no longer possibly running.
- Fresh identity/idle discovery succeeded before poison and again before load.
- Both DDR poison words read back correctly: 0xdead and 0xbeef.
- One loaded seven-word compiled image completed with status 6
  (enabled + halted, not busy), pending DONE=1, two host polling iterations.
- Snapshot sequence 2, retired **7**; ACK 0x00020000.
- Final physical DDR words at 0x60000000 and 0x60000004 were both
  **0x00001123**, replacing distinct poison values. This covers PL store/load/
  store and CPU readback on the real board, not a behavioral DDR model.
- No automatic reset/retry, forwarded IRQ clear or reprogramming occurred in
  the runner. It leaves halted/image/event state intact. Do not rerun the
  fresh-idle runner as if the board were freshly reset.

The measured HPM0-width correction is physically validated for CSR discovery
and this sentinel. This is a **modular experimental single-core baseline PASS**,
not a fix proven for the separate legacy hang, an overlapped multiwarp core,
ISA completeness, performance measurement, cache coherence, IRQ qualification,
or general deployment approval. Poll count is not execution time or throughput.
Further validation should add controlled re-arm/relaunch and lane-distinct
memory tests before multi-core or benchmark claims.

## Controlled relaunch preparation — 2026-10-18

Added a [separate relaunch runner](../software/modular_board_relaunch.md) that
requires the exact prior terminal tuple before any write: status6, pending9
(DONE + SNAPSHOT), ACK sequence2, enabled1, retained seven-word image,
snapshot sequence2/count7 and both old DDR words0x1123. It rechecks control,
then performs one explicit idle SOFTRESET sequence3, validates disabled idle,
re-poisons two words, reloads, START sequence4, waits, SNAPSHOT sequence5 and
checks retired7 and both DDR results0x1123. No automatic recovery after failure.
No claimed observation of epoch, which is not exposed by this host ABI.

Native regression **19/19 PASS**. Relaunch fixtures: 675 cases, 50,520 checks,
151 injected operation failures, passing both locally and on the Kria's CPU
using mocks only. Fourteen CLI/JSON tests pass locally. Static AArch64 runner
staged in the existing HPM32 directory; SHA-256 checked on both hosts:
`01603545afff7129758b66bd68d5e28b2b3109807866e563a87d3866fdfd6b7a`.
**Physical relaunch not yet performed.** Operator must preserve the existing
board state: do not reload/reset or rerun the first fresh-idle sentinel.

### Controlled physical relaunch PASS — 2026-10-18

The operator supplied [the complete relaunch JSON](modular_relaunch_2026-10-18.json),
SSH exit 0: PASS, no uncertainty/outstanding work and GPU no longer possibly
running. Before any write the exact prior terminal state, snapshot2/count7 and
both old DDR results were verified. SOFTRESET sequence3 produced disabled idle
status0/pending0/ACK0x00030000 while retaining loader metadata1/0/7.
Distinct DDR poison 0xdeadc0de/0xcafebabe read back correctly; reloaded image
then completed START sequence4 and SNAPSHOT sequence5, retired7. Both final
DDR words were again 0x1123, with clean completion status6/pending1.

This validates one explicit idle soft-reset/reload/relaunch on the same running
FPGA image, without reboot or reprogramming. The epoch remains unobserved.
No claim of busy-reset cancellation, repeated stress qualification, per-lane
isolation, IRQ delivery or legacy hang resolution follows from this result.
Current retained state is halted/enabled, pending DONE+SNAPSHOT (9), ACK sequence5,
snapshot sequence5/count7, loader valid/entry0/words7, both DDR words0x1123.
The previous two runners intentionally do not accept this new boundary.

### Mask-only follow-up staged — 2026-10-18

Inspection found no lane-ID register exposed by the current system. The
[new runner](../software/modular_board_lane.md) therefore tests seven masks
1,2,4,8,5,10,15 with a shared-address SW/LW/ADDI/SW vector, not per-lane
address/data isolation. It explicitly reports `lane_distinct_proven: false`.
Strict initial boundary is the physical relaunch PASS: ACK/snapshot sequence5,
retired7, status6/pending9 and old DDR words0x1123. Each run resets only a
validated idle terminal, checks poison/guards/results, requires retired8 and
stops on any failure without retry or recovery reset. No new bitstream required.

Verified native and AArch64 mock fixtures: 2,502 cases, 3,726,900 checks,
1,389 injected operation failures; nine CLI and eight vector-verifier tests.
Actual HLS system C++ test: seven masks, 3,583 checks, 36 memory requests with
correct active-lane tags and no inactive-lane requests. This additional packet
visibility is simulation evidence, not physical per-lane observability.

Runner staged/hash-checked in the existing HPM32 directory:
`6a39e8e584673da0935bea6307c61ca04c04b938f71374f72b61c97a014cfdff`.
Only mock tests executed on the board in this increment. Physical mask test
pending operator invocation; preserve current FPGA state until then.

### Physical seven-mask test PASS — 2026-10-18

Operator supplied a complete successful JSON, exit0. A
[normalized evidence summary](modular_masks_2026-10-18.json) preserves the
actual 14-word arrays for every run; it is explicitly not verbatim stdout.
Masks1,2,4,8,5,10,15 each completed status6/pending1, retired8, snapshots
8,11,14,17,20,23,26. All result/guard arrays matched expected values: shared
0x60000100 became0x321 and 0x60000140 became0x322; old sentinel words remained
0x1123 and all four guards/six unused target slots retained their poison.
All 30 sessions reported no uncertainty or outstanding work. Seven explicit
idle reset/reload/launch cycles completed without reprogramming the FPGA.

Top-level inherited `completion_valid:false` and `retired:0` are unused fields
in this runner; the seven `runs[]` completion/snapshot records are authoritative,
as specified by its contract. Polls2 per run is not a physical latency measure.
No physical lane-distinct or packet-count proof follows from shared-address
results, and the JSON correctly states `lane_distinct_proven:false`.

Retained boundary: status6/pending9, ACK0x001a0000 (sequence26), snapshot26/count8,
loader valid/entry0/words8; last-run poison and results remain in DDR. None of the
earlier strict-boundary runners can be repeated from this state. Next validation
requires a newly specified boundary/program, not relaxed guards or blind resets.