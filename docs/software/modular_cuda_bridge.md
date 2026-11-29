# Modular CUDA bridge: first real frontend checkpoint

## Scope and evidence

Verified locally on 2026-11-29 with Ubuntu Clang 21.1.8 (6ubuntu1), installed
as `/usr/bin/clang-21` (not `/usr/bin/clang21`). Its backend list contains both
`nvptx` and `nvptx64`; `nvcc` is absent. This is **genuine freestanding CUDA
device compilation**, not CUDA annotations erased before compiling serial C++.
It needs neither NVIDIA headers nor NVIDIA runtime libraries. It is not full
CUDA SDK compatibility, GPU execution, or FPGA execution.

New standalone files, independent of the legacy compiler/emitter and core:

- [vector_add.cu](../../tests/compiler/modular_cuda/vector_add.cu): an
  `extern "C" __global__` kernel with unsigned32 A/B/C elements and unsigned32 n.
  One CUDA thread computes one element; there is no C serial loop.
- [minimal_cuda.h](../../tests/compiler/modular_cuda/minimal_cuda.h):
  `__global__` expands to `__attribute__((global))`, never an empty macro.
  CUDA device declarations expose `threadIdx.x`, `blockIdx.x`, and `blockDim.x`
  using Clang property getters calling actual `__nvvm_read_ptx_sreg_*` builtins.
  These lower to special-register reads, not ordinary host variables or
  fabricated launch indices. Only x is exposed; object construction, copying,
  assignment and address-taking are disabled. Ordinary C++ compilation fails
  the explicit CUDA-device header guard.
- [build_modular_cuda.py](../../scripts/build_modular_cuda.py): explicit
  compiler invocation, allowlisted subprocess environment, compilation into a
  temporary directory, fail-closed structural PTX inspection before publishing,
  and JSON metadata. Records compiler path/version/binary SHA256, exact executed
  argument list, source/header SHA256, PTX SHA256 and instruction inventory.
  The recorded command's temporary output path is removed after publication;
  output artifacts are copied unchanged to the selected output directory.
- [vector_add_fixture.ptx](../../tests/compiler/modular_cuda/vector_add_fixture.ptx)
  and [test_build_modular_cuda.py](../../tests/test_build_modular_cuda.py):
  hermetic structural/mutation tests plus real installed-tool compilation tests.

No existing emitter, core, CMake, task, board, or package files were edited.

## Commands actually run

From the repository root, these invocation forms passed:

1. `env -u LD_LIBRARY_PATH -u LD_PRELOAD /usr/bin/python3 -I scripts/build_modular_cuda.py`
2. `env -u LD_LIBRARY_PATH -u LD_PRELOAD /usr/bin/python3 -I scripts/build_modular_cuda.py --pointer-bits 32 --output-dir build/modular_cuda_32`
3. `env -u LD_LIBRARY_PATH -u LD_PRELOAD /usr/bin/python3 -I -m unittest discover -s tests -p test_build_modular_cuda.py -v`

The actual compiler argument prefix was
`/usr/bin/clang-21 --cuda-device-only -x cuda -nocudainc -nocudalib --cuda-gpu-arch=sm_70 -m64 -std=c++17 -fdeclspec -O2 -S`,
followed by the absolute kernel source path and `-o` temporary PTX path.
The 32-bit experiment uses the same command with `-m32` instead of `-m64`.
**Both compiled and passed inspection**; there is no silent target fallback.
Subprocess environment is exactly `PATH=/usr/bin:/bin`, `LC_ALL=C`, `LANG=C`;
CUDA/Vivado include, preload, and library search injections are not inherited.
Python itself is launched isolated, with loader injections removed.

Published artifacts:

- [64-bit PTX](../../build/modular_cuda/vector_add.ptx) and
  [metadata](../../build/modular_cuda/vector_add.meta.json).
- [32-bit PTX](../../build/modular_cuda_32/vector_add.ptx) and
  [metadata](../../build/modular_cuda_32/vector_add.meta.json).

Each has `.version 6.0`, `.target sm_70`, one `.visible .entry vector_add`,
and **22 static instructions**. Parameter widths are `[64,64,64,32]` by
default and `[32,32,32,32]` for the explicit 32-bit experiment. PTX `.ptr .align 1`
annotations describe the emitted parameter ABI; they are not a device buffer
allocation or proof of hardware alignment handling.

### Actual opcode inventory (counts, not executed instruction counts)

| Opcode | 64-bit PTX | 32-bit PTX |
|---|---:|---:|
| `ld.param.b64` | 3 | 0 |
| `ld.param.b32` | 1 | 4 |
| `cvta.to.global.u64` | 3 | 0 |
| `cvta.to.global.u32` | 0 | 3 |
| `mov.u32` | 3 | 3 |
| `mad.lo.s32` | 1 | 1 |
| `setp.ge.u32` | 1 | 1 |
| `bra` (predicated) | 1 | 1 |
| `mul.wide.u32` | 1 | 0 |
| `shl.b32` | 0 | 1 |
| `add.s64` | 3 | 0 |
| `add.s32` | 1 | 4 |
| `ld.global.b32` | 2 | 2 |
| `st.global.b32` | 1 | 1 |
| `ret` | 1 | 1 |

The three `mov.u32` instructions read `%ctaid.x`, `%ntid.x`, `%tid.x`.
PTX bitwise `b32` load/store spelling is valid for unsigned32 kernel elements;
the element sum is `add.s32` with modulo-32-bit behavior.

Tests: **10 passed, zero skips** on this installed NVPTX backend, including both
real ABI compilations and rejection of ordinary C++ compilation. Fixture tests
reject missing/renamed entries, wrong target/address size/parameter ABI,
missing special-register reads, comment-only evidence, missing guard or memory
operations, duplicated entries, and a third global load. The checker is a
bounded structural checkpoint, **not** a full PTX parser, semantic equivalence
proof, signature verifier, or hardware-supported-opcode allowlist. Metadata
hashes are provenance checksums, not attestation. Failure does not publish new
artifacts; any earlier successful artifacts in the same directory remain old
evidence, never evidence for the failed invocation.

## First bridge contract and remaining work

The proposed first execution test accepts **only n = 4, grid = (1,1,1),
block = (4,1,1)**, aligned valid nonoverlapping A/B/C buffers holding four
unsigned32 elements. This is a recorded future bridge contract, not an
implemented launch API or restriction enforced by the compiled CUDA kernel.
The kernel retains its real `i < n` guard; under this exact launch every lane
takes the same path. Other n/launch shapes require divergence and bounds
handling and are outside this checkpoint. No output values were executed or
compared here.

Compatibility gaps / next work:

1. Define an independent PTX-to-modular lowering contract for entry parameters,
   pointer address spaces and the above actual opcodes. Prefer the successfully
   compiled 32-bit artifact for an initial RV32 bridge; the default 64-bit PTX
   still needs explicit pointer bounds/narrowing and wide arithmetic lowering.
2. Implement real per-lane `tid.x` and launch `ctaid.x`/`ntid.x` delivery. The
   current modular core/system does not expose a lane-ID launch ABI; do not
   substitute shared-address serial work and label it CUDA execution.
3. Lower `mad.lo.s32` (multiply/add), global address conversions, parameter
   loads, predicates/branch and `ret` with a documented return/termination ABI.
   Restricting n=4 avoids divergent paths, but does not itself implement SIMT
   predicate semantics or prove these opcodes supported by hardware.
4. Execute a lane-distinct four-element vector against an independent reference
   in a bounded native/model test before RTL or any board attempt; check wrapping
   addition, memory boundaries, launch rejection and unsupported PTX rejection.
5. Only after those gates, plan hardware validation separately. No NVIDIA host
   runtime, CUDA launch syntax, libdevice math, barriers, atomics, shared memory,
   arbitrary kernels, native GPU binaries, or FPGA execution is provided here.