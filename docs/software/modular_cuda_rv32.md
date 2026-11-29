# Independent PTX32 → RV32I core-only bridge

## Scope and files

- [scripts/build_modular_cuda_rv32.py](../../scripts/build_modular_cuda_rv32.py):
  independent lexer, strict parser, instruction-by-instruction lowering,
  register allocation, dedicated linker script, ELF32 and machine-word checks.
  Does not import the legacy PTX emitter, frontend checker, runtime or sentinel builder.
- [tests/test_build_modular_cuda_rv32.py](../../tests/test_build_modular_cuda_rv32.py):
  malformed/unsupported PTX, generic ALU oracle, actual ELF truncation and
  mutation, machine ISA validation, hashes, liveness and injection tests.
- [tests/hls/modular/cuda_ptx_core_tb.cpp](../../tests/hls/modular/cuda_ptx_core_tb.cpp):
  native vendor `ap_int` model, calling actual `coreTick<4>`.
- [scripts/run_modular_cuda_rv32.sh](../../scripts/run_modular_cuda_rv32.sh):
  isolated native build/test runner, without CMake or environment setup changes.

Existing emitter/runtime/core/CMake/frontend files remain unchanged. No FPGA
tools, physical devices, SSH, board programming or hardware seeding were used.

## Input and artifacts

The default input is the actual preceding Clang frontend output,
[build/modular_cuda_32/vector_add.ptx](../../build/modular_cuda_32/vector_add.ptx),
not a hand-replaced C body or canned machine program. The command-line script
accepts a positional PTX path and `--output-dir`, `--compiler`, `--linker`.
The output directory must resolve inside this workspace. Compiler/linker
arguments are subprocess argument lists (never shell commands). Output symlinks
are rejected; failed builds invalidate prior success metadata. Temporary build
files are also inside the output directory.

Default generated files:

- [build/modular_cuda_rv32/vector_add.S](../../build/modular_cuda_rv32/vector_add.S)
- [build/modular_cuda_rv32/vector_add.ld](../../build/modular_cuda_rv32/vector_add.ld)
- [build/modular_cuda_rv32/vector_add.elf](../../build/modular_cuda_rv32/vector_add.elf)
- [build/modular_cuda_rv32/vector_add.hex](../../build/modular_cuda_rv32/vector_add.hex)
- [build/modular_cuda_rv32/vector_add.meta.json](../../build/modular_cuda_rv32/vector_add.meta.json)
- Native model executable and captured log are produced by the runner.

Metadata records input PTX, translator, assembly, linker-script, ELF and hex
SHA-256 hashes; tool paths/versions; commands; launch constraints; exact word
inventory; and words emitted per PTX instruction. Counts in generic metadata
are conditional: full retirement if the guard is not taken, and retirement
before the branch if it faults. They are not a claim that every accepted
integer program implements vector addition. Kernel, parameter and label names
may change without changing the machine code. An unrelated integer program
with multiplier 8 is assembled and executed by a separate word oracle in tests.

## Strict supported language

One `.version 6.0`, `.target sm_70`, `.address_size 32` entry, optionally
`.visible`. Exactly four distinct `.param .u32` parameters: three
`.ptr .align 1` declarations followed by scalar n. Declared `.b32`/`.u32`/`.s32`
registers and `.pred` predicates only. Register arrays are bounded to 128
declarations, PTX instruction count to 128, and input to 64 KiB. Every input
character is lexed; trailing content or unrecognized directives are errors.

| PTX opcode | Lowering / restriction |
|---|---|
| `ld.param.b32`, `ld.param.u32` | LW from parameter position × 4 |
| `mov.u32` | Register/literal copy; `%tid.x`, `%ctaid.x`, `%ntid.x` |
| `cvta.to.global.u32` | Identity in this explicit flat 32-bit global ABI |
| `shl.b32` | SLLI; literal shift 0..31 only |
| `add.s32`, `add.u32` | ADD modulo 32 bits |
| `mad.lo.s32` | Shift/add only if one multiplier is proved zero or a positive unsigned power of two; otherwise reject |
| `setp.ge.u32` then immediate `@predicate bra` | Fused unsigned BGEU to final exit only |
| `ld.global.b32`, `ld.global.u32` | LW from `[declared register]` |
| `st.global.b32`, `st.global.u32` | SW to `[declared register]` |
| Final `ret` | Exact custom HALT `0x0000302b` |

One optional guard to one final exit label; no loops, backward branches,
unconditional branches, arbitrary predication, early returns, joins with
register reads, or reconvergence. The remainder is straight-line code. The
predicate must be declared and feed the immediately following branch. Labels
are validated and replaced by a fixed internal assembler label, never pasted
into assembler text. Undefined registers, duplicate declarations, malformed
operands/addresses and exhaustion of 18 live registers fail closed.

Known integer constants propagate through supported ALU operations. In the
actual kernel, block dimension 4 makes `ctaid * ntid` a shift by 2 followed by
the thread-ID add. It is **not** a general multiply, RV32M instruction, or
replacement of the whole PTX body. Signed low multiplication and unsigned
low multiplication have the same low 32 bits. Shifts ≥32 are rejected rather
than silently using RV32 shift masking. No wide types, floats, local/shared
memory, barriers, atomics, calls, intrinsics, or unlisted opcodes are accepted.

## Explicit test ABI — not integrated hardware ABI

Fixed launch: grid `(1,1,1)`, block `(4,1,1)`, active mask `0xF`, n=4.
`%ctaid.x` is therefore zero and `%ntid.x` four. `x3`/gp is read as lane ID.
The test configures each lane's gp via existing direct `CoreInputs` before
start. The translator does not overwrite gp. No hardware seed was added.

Uniform parameters are loaded from `0x60000300`:

| Offset | Value |
|---|---|
| 0 | A pointer `0x60000400` |
| 4 | B pointer `0x60000500` |
| 8 | C pointer `0x60000600` |
| 12 | n=4 (n=3 only for the negative fault test) |

The prologue materializes this base in `x30`; `x31`/t6 is separate scratch,
with `x29` and `x28` for additional operands. The 18-register pool is `x5..x22`.
`x0`, ra, sp, gp, base and scratch registers are not allocated to PTX registers.
There is no spill, stack or return ABI. Arguments are genuinely fetched through
memory, not preseeded into reserved parameter registers.

ELF validation requires RV32 little-endian ET_EXEC, entry/text at zero, flags
zero, one RX PT_LOAD, no data/BSS/relocation sections and text strictly under
256 words. Header/section/string/symbol bounds and payload overlaps are checked.
Standard zero-valued file/mapping metadata symbols are allowed; arbitrary
reserved-index/absolute symbols are not. Every loaded machine word is checked
for the emitted RV32I subset (plus exact HALT), including shift function bits,
no multiply/compressed/system opcode, valid forward BGEU target, allocator/ABI
register restrictions and defined machine-register reads. This checks actual
machine words, not just assembly spelling or ELF ISA flags.

## Native verification, 2026-11-29

Runner: bash invocation of [scripts/run_modular_cuda_rv32.sh](../../scripts/run_modular_cuda_rv32.sh).
`XILINX_HLS_INCLUDE` can override the native vendor header directory; verified
with `/mnt/vivado/2026.1/Vitis/include`, native g++, Clang 21 and ld.lld.

- 18 Python tests PASS, including every truncation of the actual generated ELF.
- Actual 22-instruction PTX → **24 machine words**, entry zero, 96 text bytes.
- n=4: **24 retired**, 16 parameter reads + 12 global requests = **28**
  acknowledged transactions, 410 logical ticks, all lanes mask F.
- Each lane issues exactly two global loads and one global store; lane tags
  bind addresses A/B/C + `4*lane`. Transaction/epoch/CU/warp/lane identities,
  byte enables, reserved bits, backpressure stability and ACK retirement are checked.
- A=`[0,1,0xffffffff,0x80000000]`, B=`[7,100,1,0x80000000]` produces
  **C=`[7,101,0,0]`** modulo 32 bits at four independently addressed words.
- n=3: **CORE_DIVERGENCE**, 14 retired, 16 argument reads, **zero global
  requests/stores**, 237 ticks. The guard branch does not retire.
- Zero-gp negative control: all lanes address element zero; C1..C3 retain their
  sentinels. This demonstrates that lane-distinct correctness depends on the
  explicit test-only lane input, not just four active lanes.
- Native model: **2485 checks PASS** across three cases, with delayed fetch,
  request backpressure and delayed load/store ACKs.

These are logical `coreTick` invocations, not physical clock/timing results.
The backing `ap_uint` storage for x0 is not an architectural register: the core
hardwires x0 reads to zero; the test checks the architectural read interface.

## Next missing boundary

`singleCoreSystemTick` and the production shell do not expose this lane seed
as a validated launch ABI. The next step is a specified, independently tested
system/hardware mechanism for lane IDs and block/grid launch state, plus loader
and uniform-parameter transport binding. Only then can this become an
integrated-system ABI test. This work proves **core-only model integration**,
not hardware execution, CUDA runtime support, general PTX support, physical
DDR correctness, or a board-ready kernel.