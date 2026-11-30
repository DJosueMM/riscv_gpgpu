# Modular KV260 offline package preflight

[The checker](../../scripts/check_modular_board_contract.py) is a conservative,
read-only **captured package consistency check**, not a deployment tool or a board
safety test. It does not contact a board, launch SSH or other processes, inspect
live memory maps, map registers, reset hardware, load an FPGA image, or change the
system. There is no implicit input path and no raw-live-entry mode.

## Invocation and results

Run Python 3 with the checker and these explicit arguments:

```text
python3 -B scripts/check_modular_board_contract.py \
  --iomem CAPTURED_IOMEM \
  --reserved-memory-json CAPTURED_NORMALIZED_DT_JSON \
  --platform-summary CAPTURED_PLATFORM_SUMMARY \
  --runtime-contract-json SELF_REPORTED_RUNTIME_JSON \
  --bitstream CAPTURED_BITSTREAM
```

The first four arguments are required by the CLI. `--bitstream` is syntactically
optional so missing deployment artifacts can be reported as contract blockers;
it is required for a consistent result. `--help` does not read inputs.

* Exit **0**, `OFFLINE_CONTRACT_CONSISTENT`: the supplied package is internally
  consistent under the rules below. **Board operation is not approved.**
* Exit **1**, `BLOCKED`: one or more input/contract/artifact blockers. Independent
  input checks are collected into the JSON `blockers` array.
* Exit **2**: CLI usage error, including missing required arguments.

Every report has `hardware_validation_required: true` and
`board_operation_approved: false`. Runtime assertions are explicitly described as
**self-reported, not observed or independently verified; never proof**. Neither
status is `READY`.

Only explicit regular files are accepted. Symlinks in any path component,
directories, FIFOs, and paths under `/proc`, `/sys`, or `/dev` are rejected. Live
pseudo-paths are rejected before filesystem inspection. Text captures must be
UTF-8 and at most 1 MiB each. Artifact bytes are hashed in read-only chunks;
filenames from JSON or summaries are never followed. Inputs should be stable,
trusted local captures, not attacker-controlled paths or concurrently replaced
files. This is not a race-proof filesystem sandbox, does not detect arbitrary
bind mounts/hard-link aliases, and is not intended for hostile mount namespaces.
Ordinary reads may update filesystem access times; there are no intentional
file writes or generated reports on disk (JSON goes to stdout).

## Captured iomem rules

Supply a previously captured text map with hexadecimal inclusive ranges and
space indentation indicating parents and children, for example:

```text
40000000-7fffffff : System RAM
  60000000-63ffffff : Reserved
```

The entire `0x60000000..0x63ffffff` window must be inside **one explicit
enclosing `Reserved` node** (label case-insensitive). A `System RAM` ancestor is
allowed only because this explicit nested reservation exists. System RAM alone
is insufficient. A root reservation is also accepted. The enclosing iomem
reservation may be larger than the window, but the normalized DT reservation
below must be exact.

Split/disjoint coverage is not merged. Overlapping siblings, duplicate/alias
ranges, reversed or overflowing ranges, children outside their parents,
indented roots, tabs, malformed lines and redacted `00000000-00000000` entries
block. Unrelated ranges may exceed 32 bits (up to unsigned 64-bit inclusive).
Only `System RAM` or `Reserved` ancestors of the selected node may intersect
the target. **Any other intersecting node**, including a nested consumer or
another nested reservation, blocks. Children wholly outside the target do not
block. An empty or redacted map cannot establish a reservation.

## Normalized reserved-memory JSON, schema 1

This is an explicitly supplied normalization of captured device-tree evidence,
not a DTB parser and not an automatic observation of the running DT. The exact
top-level keys are `schema_version` and `ranges`:

```json
{
  "schema_version": 1,
  "ranges": [
    {
      "base": "0x60000000",
      "size": "0x04000000",
      "no_map": true,
      "owner": "modular_gpgpu"
    }
  ]
}
```

Exactly one range may intersect the target. It must match the **full exact
64 MiB window**, have `no_map` boolean `true`, and owner exactly
`modular_gpgpu`. Shared ownership, a larger encompassing reservation, split
reservations, aliases/duplicates and all other overlapping ranges block.
Nonoverlapping ranges are allowed but still must be well-formed, nonzero and
nonoverflowing. Each range has exactly the four keys shown.

JSON addresses and sizes accept unsigned 32-bit integers or `0x`-prefixed hex
strings; decimal strings, booleans, floats, negative values and overflows are
rejected. A range whose inclusive end overflows 32 bits blocks. `no_map` must
have boolean type and `owner` string type even in unrelated ranges.

## Self-reported runtime contract, schema 1

All keys shown below are required and no unknown/alias keys are accepted.
Replace the example digest with the actual SHA-256 of the supplied artifact.

```json
{
  "schema_version": 1,
  "platform": "kv260_modular",
  "experimental_abi": true,
  "expected_ids": {"id": 1296257793, "version": 65536, "caps": 31},
  "control_base": "0xA0000000",
  "data_base": "0x60000000",
  "data_limit": "0x63ffffff",
  "exclusive_owner_confirmed": true,
  "boot_ps_configuration_verified": true,
  "fpga_image_identity_verified": true,
  "cpu_mapping": "uncached",
  "mapping_policy_verified": true,
  "reset_policy": "startup_or_drained_only",
  "transport_calls_bounded": true,
  "bitstream_sha256": "0000000000000000000000000000000000000000000000000000000000000000"
}
```

The expected identities are pinned to the experimental modular CSR
[schema](../../hls/config/modular_csr.json), not the legacy ABI. These are
**expected** values, not register reads. Address syntax is the same as above.
Schema version must be integer `1` (not `true` or `1.0`). All six true-valued
runtime fields must be literal JSON booleans, never truthy strings or numbers.
Only `cpu_mapping: "uncached"` is supported: `kernel_sync`, cached mappings and
`devmem` claims block. In particular, using a devmem utility does **not** prove
that CPU accesses are uncached. No flush/synchronization fallback is inferred.

All JSON objects at every depth reject duplicate keys, including duplicates
with identical values. Nonstandard NaN/Infinity constants are rejected.

## Platform summary and artifact gate

The supplied captured summary uses the current builder's `key=value` format.
Blank lines are allowed; malformed lines and duplicate keys block. Extra build
metadata is allowed. Required values are:

```text
result=PASS_IMPLEMENTED
implementation=PASS_ROUTED
bitstream=GENERATED
part=xck26-sfvc784-2LV-c
control_base=0xA0000000
memory_base=0x60000000
memory_limit=0x63ffffff
bitstream_sha256=<64 hexadecimal SHA-256 digits>
```

`--bitstream` must refer to a nonempty regular file. Its computed SHA-256 must
match **both** the supplied summary and runtime-contract digests (hex case is
ignored). Missing files, empty artifacts, corruption or mismatched digests block.
No artifact manifest, implicit path lookup, builder modification, or bitstream
generation is performed.

The current [platform summary](../../build/modular_kv260/summary.txt) reports
`result=PASS_IMPLEMENTED`, `implementation=PASS_ROUTED`, and
`bitstream=NOT_REQUESTED`. That is deliberately **blocked** with:

> No bitstream generated; platform build not deployable

It is not necessary or appropriate to generate an image just to make this
checker green. The existing builder does not supply the hypothetical generated
artifact digest contract above. Do not relabel an ungenerated build or invent
a digest. A future captured generated-image package must supply that evidence.

**Hash agreement is consistency, not authenticated provenance.** The checker
does not parse `.bit` headers, establish that bytes are valid for this FPGA,
revalidate route/timing results, authenticate the producer or capture source,
or establish that the supplied bytes are the image loaded on the board.
Self-reported image identity cannot close any of those gaps.

## Validation and remaining hardware requirements

[The isolated tests](../../tests/test_check_modular_board_contract.py) use only
temporary synthetic captures and synthetic artifact bytes, never a board or the
real build directory. Run them with Python's unittest discovery, selecting
`test_check_modular_board_contract.py` under `tests` and using `-B` to avoid
bytecode writes. The checker itself uses only the Python standard library.

Separate hardware validation must establish actual exclusive reservation and
ownership, boot PS/DDR/clock/reset configuration, loaded image and register
identity, real uncached mapping attributes, transport timeout behavior, and
startup/drained reset correctness. No IRQ, cache-coherence, data-correctness,
sentinel-execution, or safe-deployment claim follows from this offline check.