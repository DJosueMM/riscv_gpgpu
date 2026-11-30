# Local modular KV260 package (no board)

The new [Tcl flow](../../fpga/scripts/package_modular_kv260.tcl) packages the
completed `impl_1` routed checkpoint. It does **not** synthesize, place, route,
export an XSA, open hardware manager, SSH, deploy, or change the existing builder.
The [Python CLI](../../scripts/package_modular_kv260.py) uses only the standard
library. [Unit tests](../../tests/test_package_modular_kv260.py) run without tools
or a board; temporary fixtures are explicitly synthetic, not hardware evidence.

## Invocation

Stop all source, HLS and Vivado build writers. Source the installed Vivado
2026.1 settings in the same shell as Vivado, then invoke batch mode with this
Tcl script. On this host the settings are under /mnt/vivado/2026.1/Vivado.
Keep the journal and log in the package output directory. The flow uses
`env -u LD_LIBRARY_PATH -u LD_PRELOAD -u PYTHONPATH -u PYTHONHOME` and
`/usr/bin/python3 -B -I` for each Python invocation. The CLI also disables
bytecode writes internally, including dynamically imported HLS validation.

The output directory is build/modular_package. A new preparation requires a
fresh output directory: snapshots and published metadata are exclusive-create,
never silently refreshed. After a tool failure, archive the failed output and
use a fresh directory at that location before retrying. Do not edit the snapshot
to accommodate changed inputs. The three Python CLI modes are `--prepare`,
`--finalize` and read-only `--check`; `--root` is available for fixture testing.

## Evidence and fail-closed checks

* Check the current HLS manifest with the existing validator, without rewriting it.
* Parse every recorded input hash, including the `repo:` builder entry. Reject
  malformed/duplicate entries, missing/extra staged files, unsafe paths and
  symlinks. Require current source = staged bytes = recorded SHA-256, including
  the board wrapper, physical RTL, generated HLS RTL and initialization data.
* Require `PASS_IMPLEMENTED`, `PASS_ROUTED`, correct part/address contract,
  nonnegative finite WNS/WHS and zero build DRC errors. Inspect the actual project
  and `impl_1`, source references, completion markers and timestamp ordering.
* Snapshot all project files (including generated source stage, BD, run scripts,
  synthesis/OOC/routed checkpoints and run evidence), existing implementation
  reports, HLS source/artifacts, package implementation and DDR sentinel inputs.
  Verify sentinel metadata hashes against ELF, hex, C source and linker script.
* Capture the **actual routed DCP SHA-256 at prepare**. Missing or changed route
  binding blocks finalization/checking. Open that DCP directly with
  `open_checkpoint`; never use a run command that might rebuild it.
* Recheck actual checkpoint part/top, finite WNS/WHS >= 0, complete routing,
  zero routing/DRC errors, no black boxes and all twelve timing-coverage categories
  zero (including pulse-width coverage, in every reported section). Save fresh
  timing, coverage, route, DRC, utilization and clock reports.
* Write the bitstream only after gates pass. Use a generated BIF with
  `[destination_device=pl]` and Bootgen `-arch zynqmp -process_bitstream bin -w -o`.
  No boot image is substituted for the raw FPGA-manager payload.
* Parse the tagged Xilinx bit header, part/top, payload size and configuration
  sync. Require the BIN to equal the complete configuration payload with each
  32-bit word byte-reversed, not merely a nonempty file or plausible prefix.
* Finalize only if the entire prepared snapshot is unchanged. Manifest checking
  reconstructs expected inventories rather than opening manifest-provided paths.
  It detects missing files, malformed metadata, changed sources/reports/DCP/bit/
  BIN/sentinel and path traversal. It performs no writes.

## Outputs and offline checker compatibility

The package contains the generated bitstream and its `.bit.bin` payload, BIF,
immutable input snapshot, package manifest, gate evidence, six reports and a
package summary. All paths in JSON are canonical repository-relative paths.
The package manifest has schema 1, `result=PASS_PACKAGED`, part/top, memory/control
contract, route binding, report/source/artifact hashes and runtime approval false.

The existing [offline checker](../../scripts/check_modular_board_contract.py)
requires `result=PASS_IMPLEMENTED` and `implementation=PASS_ROUTED`. Therefore the
package summary retains those exact fields and adds `package_result=PASS_PACKAGED`
and `bitstream=GENERATED`. Its `bitstream_sha256` is the **BIN** hash, not the bit
container hash. The manifest records both. The original implementation summary
is never rewritten. No invented runtime contract or captured board memory map
is supplied: the complete offline board contract remains blocked without them.

## Provenance and safety limits

The existing builder did **not** record a routed artifact hash. A present-day
snapshot cannot prove the old routed run used the currently staged bytes.
Project references, timestamps and saved run evidence are corroboration only.
`historical_route_source_attested=false` is mandatory; the route binding says
`captured_at_prepare_not_at_build`. Missing current route binding fails, but
this flow deliberately does not represent that binding as historical attestation.
If historical source-to-route proof is required, this package is insufficient:
a separately authorized fresh builder flow with build-time bindings is needed.

Hashes are unsigned and do not protect against deliberate rewriting of all
metadata, malicious tool executables, concurrent writers or source changes
that are reverted between observations. Freeze inputs while packaging.
This is not a self-contained toolchain archive, encrypted/authenticated image,
XSA/DT overlay, PS initialization, board qualification or deployment approval.
No proof of reserved DDR, ownership, coherency, loaded-image identity, interrupts,
clock/PS boot compatibility or runtime success is established.
`runtime_approval=false` and `board_operation_approved=false` remain unconditional.