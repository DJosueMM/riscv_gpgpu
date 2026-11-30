# Modular KV260: staged artifacts and privileged handoff

## 4-CU (16-Thread) Multi-Core & CUDA Kria KV260 Handoff — 2026-11-30

The 4-Compute-Unit (4 RISC-V cores $\times$ 4 SIMD lanes = 16 parallel threads)
routed design (`modular_multi_system_wrapper`, HPM0 32-bit / HPC0 128-bit,
100 MHz, `WNS = +3.343 ns`, `WHS = +0.010 ns`, `0` DRC errors) has been
packaged into an FPGA Manager bitstream and staged with its dedicated static
AArch64 runner to `/home/ubuntu/modular_predeploy/2026-11-30-multi4cu` on the
Kria KV260:

| Artifact | SHA-256 |
| --- | --- |
| `modular_multi_kv260.bit.bin` | `ebe62ab1362bd7146641bf58dbee306aa5c2b1bb293c54b935a48b98aa5a90f0` |
| `modular_board_multi_cu_aarch64` | `768fd0300d6b033952766762b6582c1b7fe6e93af7cb24454eac846ffcc33558` |
| `test_modular_board_multi_cu_aarch64` | `9028471ef6b3fcfa5b4f175ee526fd1df7590a3df638055f4b18f1868c55cb82` |

To program the 4-CU bitstream and execute both the **16-Thread Parallel
Sentinel Store** (across all 4 CUs $\times$ 4 lanes) and the **16-Thread
Compiled CUDA `vector_add` Kernel** (`C[0..15] = A[0..15] + B[0..15]` across all
4 CUs $\times$ 4 lanes) on the Kria KV260, run in your interactive Kria terminal:

```sh
cd /home/ubuntu/modular_predeploy/2026-11-30-multi4cu
printf '%s\n' \
  'ebe62ab1362bd7146641bf58dbee306aa5c2b1bb293c54b935a48b98aa5a90f0  modular_multi_kv260.bit.bin' \
  '768fd0300d6b033952766762b6582c1b7fe6e93af7cb24454eac846ffcc33558  modular_board_multi_cu_aarch64' \
  | sha256sum -c - && sudo fpgautil -b "$PWD/modular_multi_kv260.bit.bin" -f Full
```

Then run the 4-CU physical test suite with borrowed `/dev/uio4` and `O_SYNC`
`/dev/mem` descriptors:

```sh
sudo python3 -c '
import os
c = os.open("/dev/uio4", os.O_RDWR)
d = os.open("/dev/mem", os.O_RDWR | os.O_SYNC)
os.set_inheritable(c, True)
os.set_inheritable(d, True)
os.execl("./modular_board_multi_cu_aarch64", "modular_board_multi_cu_aarch64",
         "--control-fd", str(c), "--ddr-fd", str(d),
         "--timeout-ms", "500", "--poll-budget", "100000")
'
```

---

## Superseding HPM0 width correction

The initial package below produced matching core/loader IDs but zero version
and capabilities in physical CSR discovery. Operator PS register reads proved
boot HPM0 uses 32 bits whereas that package expected 128. HPC0 is 128-bit.
The builder now explicitly matches those measured widths, without modifying PS
registers. See the [physical diagnostic and rebuild evidence](../verification/modular_board_predeploy_2026-10-17.md).

Use the newly staged directory `/home/ubuntu/modular_predeploy/2026-10-17-hpm32`
for the next controlled operator load, **not** the original directory below.
Corrected BIN SHA-256:
`a720a3207fe7309ac3edad71895accf3277147ce9a0343328ce6ef5c06e188d4`.
Use `modular_csr_probe_diag_aarch64` (SHA-256
`29088ef9f4b265308bc4fcb52351156688088c8b1697c29ee38764ab6ebe1685`)
for the next CSR read. Loading and recovery are still privileged operator actions;
corrected physical behavior is not yet verified. All uncertainty/no-retry rules
below still apply. Original artifacts are retained as historical evidence,
not endorsed as recovery images.

## State on 2026-10-17

Artifacts are staged under `/home/ubuntu/modular_predeploy/2026-10-17` on the
Kria. This directory is separate from legacy deployment files. Nothing has been
programmed and no device descriptor has been opened by this increment.

| Artifact | SHA-256 |
| --- | --- |
| FPGA Manager BIN | `dc65de9a9795eaeb8b0775c63ee4913cc77c27f9542d747831f08602b0e36d44` |
| Static AArch64 CSR probe | `71f1cd25eb76c55e70d39b1309336afaf56f186fa5006f840627d626fd459dc3` |

Both hashes were checked after transfer. The actual static AArch64 executable
passed **11 fixture-only tests on the Kria**, using anonymous ordinary files,
including identity/capability mismatch, invalid arguments, busy reporting,
unchanged register bytes and SIGBUS uncertainty. This validates software
execution on AArch64, **not hardware access**. Native CTest also passes 17/17
entries. The 11 probe cases are additional to the prior 99 Python cases.

The [probe source](../../driver/src/modular_csr_probe.cpp) takes **all five**
options explicitly: `--fd`, `--offset`, `--bytes`, `--base`, `--timeout-ms`.
It opens no paths and calls only `Runtime::discover()`. An additional read-only
transport wrapper refuses every write without forwarding it to MMIO. The
underlying library still requires a read/write mapping descriptor; this is a
read-only application, not a kernel-enforced read-only mapping.

Success emits JSON `CSR_IDENTITY_MATCH`, with `runtime_approval: false`, CSR and
loader identity, status, pending, ACK and loader metadata. The readings are
sequential, not an atomic snapshot. Busy/pending are reported, never cleared.
Exit 2 means invalid CLI, 3 discovery failure, 4 construction failure. An
uncertain failure also emits `may_have_outstanding` and worker PID. **Do not
retry, reset, reprogram, or reclaim ownership after uncertainty.** A parent
deadline cannot cancel a hardware read or guarantee system-wide recovery.

## Before programming: operator checks, not inferred approvals

The user-supplied privileged iomem capture confirms the separate 64 MiB
reservation. Sysfs identifies root-only UIO4 map0 at 0xa0000000/64 KiB; UIO0..3
are performance monitors. See the [inspection record](../verification/modular_board_predeploy_2026-10-17.md).

An operator must still establish:

1. Exclusive FPGA ownership and no remaining legacy transactions. An empty
   process-name search or no open descriptor does **not** prove bus drainage.
   Do not program over the unresolved legacy busy/store hang.
2. Correct PS firmware, clocks/reset and Device-memory attributes for UIO4.
   Device-tree metadata and a matching aperture alone are not these proofs.
3. A known compatible recovery image **and its restoration procedure**. Read-only
   inspection found these candidates, but neither was loaded/tested for recovery:
   - Starter-kit BIN SHA-256:
     `f9dfe95d14881a2768b2c0e6a36fc363635e8ae7882ecad9725d270490395d3e`.
   - Existing legacy wrapper BIN SHA-256:
     `eb929560617a93afad0dc8f8cf5bfb63d229f50caafd64731c47e0bd64af424f`.
   Their presence does not identify the active image or qualify either as safe
   rollback. Applied configfs overlays are `k26-starter-kits_image_1` and `pynq`;
   do not remove/replace overlays or boot firmware speculatively.

If privileged inspection is needed, the user runs it in their own terminal;
passwords must stay there. For example, on the Kria, `sudo fuser -v /dev/uio4
/dev/mem` can help identify descriptor owners, but does not establish ownership
of all masters or drained AXI transactions. Do not kill processes as cancellation.

## Conditional manual programming and CSR identification

**These are operator instructions, not steps already executed. Stop if any
prerequisite above is unresolved.** Installed fpgautil help confirms full-image
loading via sysfs with `-b` and `-f Full`. No DT overlay replacement is requested.

Once prerequisites are established, enter the board interactively with the
existing SSH alias, then run these commands directly in the operator terminal:

```sh
cd /home/ubuntu/modular_predeploy/2026-10-17
printf '%s\n' \
  'dc65de9a9795eaeb8b0775c63ee4913cc77c27f9542d747831f08602b0e36d44  modular_kv260.bit.bin' \
  '71f1cd25eb76c55e70d39b1309336afaf56f186fa5006f840627d626fd459dc3  modular_csr_probe_aarch64' \
  | sha256sum -c - && sudo fpgautil -b "$PWD/modular_kv260.bit.bin" -f Full
```

Do not proceed after a programming error. After successful programming, verify
FPGA Manager is `operating`, clocks/reset have settled according to the actual
platform, and **recheck** UIO4's sysfs name/driver/map metadata (indices are not
stable across driver or overlay changes). Only when still correct:

```sh
sudo sh -c 'exec 3<>/dev/uio4; exec ./modular_csr_probe_aarch64 --fd 3 --offset 0 --bytes 0x10000 --base 0xa0000000 --timeout-ms 1000'
```

This uses map0 **file offset zero**, not physical offset 0xa0000000. The logical
bus base is separately specified. The probe does not validate mapping attributes,
loaded bitstream hash or reservation ownership. Do not run it speculatively
against an unidentified current image. A matching CSR identity establishes the
ABI, not bitstream provenance or arbitrary memory correctness.

Retain both command outputs and JSON before continuing. No sentinel/DDR test
is part of this handoff; that needs the additional exclusive reserved-memory
ownership/cache policy, a separate controlled runner and result validation.
This procedure does not change permissions or grant persistent root access.