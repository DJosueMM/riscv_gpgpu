# Architecture Docs

This directory contains architecture contracts and design references.

Scope:
- interface definitions between software, model, and FPGA control plane
- ISA and execution-semantics reference docs

## Files

| File | Purpose |
|---|---|
| [../spec_book/README.md](../spec_book/README.md) | **Master 6-Chapter Specification Book Index** for the Open RISC-V 4-CU GPGPU (`MCS1` v1.4) |
| [../spec_book/RISCV_4CU_GPGPU_Complete_Specification.pdf](../spec_book/RISCV_4CU_GPGPU_Complete_Specification.pdf) | **Complete Typeset PDF Specification Book** (`61` pages, generated via `scripts/build_spec_pdf.py`) |
| [../spec_book/RISCV_4CU_GPGPU_Complete_Specification.md](../spec_book/RISCV_4CU_GPGPU_Complete_Specification.md) | **Unified Master Markdown Specification** combining all 6 chapters (`2,385` lines) |
| `HAS_MODULAR_4CU_GPGPU.md` | **Hardware Architecture Specification (HAS)** for the physically verified 4-CU (16-thread) RISC-V GPGPU (`MCS1` v1.4) on Kria KV260 and prioritized HW/SW enablement roadmap |
| `ARCHITECTURE.md` | High-level architecture narrative |
| `platform_strategy.md` | Portable core, Kria/U55C roles, gates, and T093-T128 roadmap |
| `performance_strategy.md` | Performance questions, analytical ceilings, experiments, and stop conditions |
| `decisions/` | Architecture decision records and proposed decisions |
| `interfaces.md` | Cross-component interface contracts |
| `isa.md` | ISA and execution model notes |
| `axi_interface.md` | AXI4-Lite register map and AXI4 DMA contract for Kria deployment |

## Ownership Rules

- Register/DMA interface changes must be mirrored in code constants
	(`driver/src/fpga_regs.h`).
- Cross-platform decisions belong in ADRs; proposed ADRs are not implementation claims.
- The platform strategy owns target roles and evidence gates, not register-level details.
- Detailed implementation behavior belongs in component source trees, not here.
