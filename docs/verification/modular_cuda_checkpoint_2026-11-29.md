# CUDA bridge checkpoint — 2026-11-29

## Implemented and freshly verified

- Genuine freestanding Clang CUDA device compilation of
  [vector_add](../../tests/compiler/modular_cuda/vector_add.cu), preserving
  the global kernel attribute and NVVM-backed thread/block intrinsics.
  No `__global__` stripping or serial C-loop substitute. Clang 21.1.8 has
  NVPTX support; nvcc is not installed. This is not NVIDIA runtime compatibility.
- Explicit PTX32 lowering via [the new translator](../../scripts/build_modular_cuda_rv32.py),
  leaving the legacy PTX emitter unchanged. Supported integer subset, fixed
  one-block/four-thread contract, parameter block, bounds and RV32I machine-word
  validation; unsupported instructions reject rather than become no-ops.
- Actual CUDA-produced PTX: 22 instructions, translated to 24 RV32I/custom-HALT
  words (96 bytes), entry zero. Source/compiler/PTX/ELF hashes are recorded in
  generated metadata. See [frontend contract](../software/modular_cuda_bridge.md)
  and [lowering contract](../software/modular_cuda_rv32.md).
- Fresh validation: ten frontend tests, eighteen lowering/ELF tests and
  2,485 native checks calling the actual HLS `coreTick<4>` with vendor ap_int.
- With n=4 and explicit **test-configured** lane IDs in x3, results are
  [7,101,0,0], including unsigned overflow. Each lane issues distinct-address
  global load/load/store requests; 16 parameter reads plus 12 global accesses,
  28 acknowledged memory transactions; 24 retired warp instructions.
- n=3 produces the expected divergence fault before global accesses, with
  14 retired instructions. A zero-lane-seed negative control demonstrates that
  independent addressing depends on the launch ABI, not source syntax alone.

## Explicitly not completed

This is **core-only native model execution**, not integrated system C/RTL or
FPGA CUDA execution. Lane IDs are supplied through the existing direct core
test configuration inputs. The modular system does not expose them yet.
No RTL/HLS hardware behavior, legacy ABI, existing bitstream or board state
was changed in this increment. No board contacted or programmed.

Next gate: specify and implement a versioned modular launch ABI carrying lane
identity and parameters, verify it through the system and actual generated RTL,
then rebuild the HPM32 platform and prepare a controlled physical CUDA-origin
test. Do not reuse October strict-boundary runners after the long interruption
without observing current board state. General CUDA (divergence/reconvergence,
multi-block scheduling, floating point, barriers) remains out of scope here.

## Repository continuity

The October physical evidence remains valid historical evidence; it does not
represent a current board-state observation. Git inspection found many existing
modified/untracked files and the latest commit dated September 5. No automatic
commit or discard was performed; a reviewed checkpoint is still needed.