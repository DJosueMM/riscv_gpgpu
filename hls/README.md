# HLS

This directory is the HLS implementation workspace for mapping the validated
SystemC behavior into synthesizable hardware blocks.

Scope of this README:
- what belongs in `hls/`
- expected structure and tool assumptions

Out of scope:
- functional-model behavior details (`models/systemc/`)
- board deployment scripts (`fpga/`, `scripts/deploy_kria.sh`)

## Directory Scope

| Path | Scope |
|---|---|
| `hls/src/` | Synthesizable HLS source files |
| `hls/config/` | Tool configuration and synthesis settings |
| `hls/pragma/` | Shared pragma/header definitions |

## Design Contract

- Keep software-visible register/DMA contract aligned with
    `docs/architecture/axi_interface.md`.
- Keep behavior aligned with validated SystemC semantics.
- Keep HLS-specific constraints local to this directory.

## Tooling Baseline

- Current synthesis/debug baseline: Vitis HLS 2026.1
- Target device family: Kria K26 class
- Clock and constraints are finalized in FPGA handoff stages

## Current Status

- Synthesizable compute, scheduler, arbitration and memory implementations
    exist under `src/`; this is not just a scaffold.
- The current `compute_pipeline` executes instructions sequentially. It does
    **not** implement explicit IF/ID/EX/MEM/WB pipeline stages.
- Hardware memory-path debugging remains open; a successful export/build is
    not evidence that a memory-touching kernel completes.
- The next architecture target is specified in
    [Modular HLS microarchitecture](../docs/hls/modular_microarchitecture.md):
    explicit per-CU pipeline state, independently testable modules, host-neutral
    AXI shell, versioned CSRs and live debug/performance snapshots.
- That target is a proposed migration, not an already implemented core or ABI.
    Keep the current design available while the module-level verification gates
    are established.
- The first [modular unit smoke tests](../tests/hls/modular/README.md) cover
    explicit-state pipeline buffering, round-robin arbitration and a single-lane
    nonblocking LSU in native C++ and generated RTL using Vivado XSim, without
    rebuilding a board bitstream. See the [task backlog](../docs/hls/tasks.md)
    for implementation dependencies, smoke-test gates and measured completion.
