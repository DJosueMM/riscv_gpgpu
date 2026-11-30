# Chapter 5: Host CUDA-to-RV32I/RV32IM Compiler, ABI & Runtime Software Stack

## 5.1 End-to-End Compilation Pipeline Architecture

The 4-Compute-Unit (16-thread) RISC-V GPGPU software stack provides a freestanding, deterministic host compilation pipeline (`scripts/compile_cuda_to_rv32.py`) that compiles standard CUDA C++17 device kernels (`.cu`) or 32-bit NVIDIA PTX modules (`.ptx`) directly into executable RV32I or RV32IM machine code images (`.elf`, `.hex`, and `.json` metadata manifests) without requiring the proprietary NVIDIA `nvcc` driver or runtime libraries.

```mermaid
flowchart LR
    CU["Freestanding CUDA C++17\n(.cu)"] -->|"Clang 21 CUDA Frontend\n--cuda-device-only -m32\n--cuda-gpu-arch=sm_70 -O2"| PTX["32-Bit PTX Module\n(.ptx, .address_size 32)"]
    PTX -->|"PTX Lexer & Parser\nextract_entries_from_ptx()\nparse_kernel_entry()"| IR["Structured PTX IR\n(ParsedKernel, KernelParam,\nPtxStmt Tuple)"]
    IR -->|"Liveness & Back-Edge Analysis\nallocate_registers()\nPool: x5..x30 (26 Regs)"| RA["Virtual-to-Physical\nRegister Map\n(%r*, %p* -> x5..x30)"]
    RA -->|"Target Code Generator\nlower_kernel_to_rv32_asm()\nRV32I / RV32IM Idioms"| ASM["RISC-V Assembly\n(.s, .option norvc/norelax)"]
    ASM -->|"Clang 21 RISC-V Assembler\n--target=riscv32-unknown-elf\n-march=rv32i|rv32im -mabi=ilp32"| OBJ["ELF32 Relocatable\nObject (kernel.o)"]
    OBJ -->|"LLD 21 Linker\nld.lld -m elf32lriscv\n-T kernel.ld (vaddr 0x0)"| ELF["Executable ELF32\n(.elf) + Word Hex (.hex)\n+ Manifest (.json)"]
```

### 5.1.1 Stage 1: Freestanding Clang 21 CUDA-to-PTX32 Frontend

When given a `.cu` translation unit, `compile_cuda_or_ptx_to_rv32()` resolves `clang-21` and invokes the native LLVM/Clang CUDA device frontend in freestanding 32-bit mode:

```bash
/usr/bin/clang-21 \
  --cuda-device-only \
  -x cuda \
  -nocudainc \
  -nocudalib \
  --cuda-gpu-arch=sm_70 \
  -m32 \
  -std=c++17 \
  -fdeclspec \
  -O2 \
  -Itests/compiler/modular_cuda \
  -S <input.cu> \
  -o <output_dir>/<stem>.ptx
```

| Compiler Flag | Architectural Purpose |
| :--- | :--- |
| `--cuda-device-only -x cuda` | Compiles only `__global__` and `__device__` functions, omitting host-side launch stubs. |
| `-nocudainc -nocudalib` | Eliminates dependencies on proprietary CUDA SDK headers and `libdevice` bitcode. |
| `--cuda-gpu-arch=sm_70` | Targets Volta PTX ISA semantics (`selp`, `mad.lo`, `setp`, uniform branches `bra.uni`). |
| `-m32` | Forces `.address_size 32` across all pointers, parameter descriptors, and global address calculations (`cvta.to.global.u32`), matching the 32-bit RV32 AXI4 memory bus (`0x6000_0000`). |
| `-O2` | Enables LLVM loop strength reduction, SSA promotion, common subexpression elimination, `#pragma unroll`, and ternary-to-`selp` if-conversion before PTX emission. |
| `-Itests/compiler/modular_cuda` | Provides `minimal_cuda.h` defining `__global__`, `__device__`, and inline PTX intrinsic readers (`threadIdx.x`, `blockIdx.x`, `blockDim.x`). |

### 5.1.2 Stage 2: PTX32 Lexing, Entry Extraction, and Structured AST/IR

The PTX parser enforces `.address_size 32` and decomposes multi-kernel `.ptx` files into strongly typed Python dataclasses:

1. **Comment Stripping & Entry Discovery (`extract_entries_from_ptx`)**: Strips nested/multi-line `/* ... */` block comments and `//` line comments while preserving 1-based source line numbers (`line_no`). Matches `(?:\.visible\s+)?\.entry\s+([A-Za-z_.$][\w.$]*)\s*\(` to isolate each kernel's parameter declaration block and brace-delimited `{ ... }` body.
2. **Parameter Table Construction (`KernelParam`)**: Each `.param .(u8|s8|b8|u16|s16|b16|u32|b32|s32) [.ptr] [.align N] <name>` declaration is assigned a sequential `index` ($k \in \{0, 1, \dots\}$) and a fixed 32-bit word slot offset `offset_bytes = 4 * k`.
3. **Statement IR (`ParsedKernel` & `PtxStmt`)**:
   - Virtual register bank declarations (`.reg .(pred|b8|u8|s8|b16|u16|s16|b32|u32|s32) %<prefix><count>;`) are recorded in `reg_decls`.
   - Labels (`$L__BB0_1:`) are emitted as standalone `PtxStmt(line_no, raw, label=...)` nodes, even when sharing a source line with an instruction.
   - Predicated guards (`@%p1` or `@!%p1`) are parsed into `pred: Optional[str]` and `pred_neg: bool`.
   - Directives `.loc` and `.pragma` are ignored; any malformed or unterminated statement raises a deterministic `LoweringError`.

```python
@dataclass(frozen=True)
class KernelParam:
    index: int          # 0-based parameter ordinal k
    name: str           # PTX symbol name (e.g., "vector_add_param_0")
    ptype: str          # PTX scalar/pointer base type ("u32", "s32", "b32", "u8", ...)
    is_ptr: bool        # True if declared with .ptr qualifier
    offset_bytes: int   # 4 * index relative to param_base (0x60000300)

@dataclass(frozen=True)
class PtxStmt:
    line_no: int
    raw: str
    label: Optional[str] = None
    pred: Optional[str] = None
    pred_neg: bool = False
    op: Optional[str] = None
    operands: Tuple[str, ...] = ()

@dataclass(frozen=True)
class ParsedKernel:
    name: str
    params: Tuple[KernelParam, ...]
    reg_decls: Dict[str, Tuple[str, int]]
    stmts: Tuple[PtxStmt, ...]
```

### 5.1.3 Stage 3: RISC-V Assembly Generation, LLD Linking, and Image Extraction

The lowered assembly file (`.s`) explicitly disables compressed instructions (`.option norvc`) and linker relaxation (`.option norelax`) to guarantee that every emitted instruction is an exact 32-bit word aligned on a 4-byte boundary. `assemble_and_extract_words()` invokes `clang-21` as a cross-assembler and `ld.lld-21` with a custom freestanding linker script:

```bash
# 1. Assemble to ELF32 object
/usr/bin/clang-21 \
  --target=riscv32-unknown-elf \
  -march=rv32i \
  -mabi=ilp32 \
  -mno-relax \
  -x assembler \
  -c <kernel.s> \
  -o <kernel.o>

# 2. Link at virtual address 0x00000000 into a single PT_LOAD code segment
/usr/bin/ld.lld-21 \
  -m elf32lriscv \
  --no-relax \
  "--build-id=none" \
  -T <kernel.ld> \
  <kernel.o> \
  -o <kernel.elf>
```

Where `<kernel.ld>` is the deterministic freestanding linker script:

```ld
OUTPUT_ARCH(riscv)
ENTRY(_start)
PHDRS { code PT_LOAD FLAGS(5); }
SECTIONS {
 . = 0;
 .text : { *(.text) *(.text.*) } :code
 .symtab 0 : { *(.symtab) } :NONE
 .shstrtab 0 : { *(.shstrtab) } :NONE
 .strtab 0 : { *(.strtab) } :NONE
 /DISCARD/ : { *(.riscv.attributes) *(.comment) }
}
```

After linking, `assemble_and_extract_words()` parses the ELF32 header (`e_phoff` at byte 28, `e_phnum` at byte 44), locates the executable `PT_LOAD` (`p_type == 1`) program header at `p_vaddr == 0`, unpacks the little-endian 32-bit instruction words (`<I`), and validates three hardware invariants before writing `<kernel>.hex` and `<kernel>.json`:
1. The image contains at least 1 word and `len(code_bytes) % 4 == 0`.
2. Total instruction count does not exceed `MAX_PROGRAM_WORDS = 1024` (the 4 KiB shared program store capacity).
3. The final instruction word is the architectural GPGPU `HALT` instruction (`0x0000302b`, custom-0 opcode `0x2b`, `funct3 = 0x3`).

---

## 5.2 Hardware ABI & Parameter Passing Convention

Because the 4-CU SIMT processor executes freestanding compute kernels without an operating system or stack frame, the compiler and hardware enforce a register-seeded, memory-mapped Application Binary Interface (ABI).

### 5.2.1 DDR4 Parameter Block Layout (`0x6000_0300`)

All kernel arguments—both 32-bit device pointers (`const int*`, `unsigned*`) and scalar values (`int`, `unsigned`, `uint16_t`, `uint8_t`)—are staged by the host runtime into a contiguous 32-bit word array in physical DDR4 starting at `DEFAULT_PARAM_BASE = 0x6000_0300`:

$$\text{Address}(\text{param}[k]) = \text{0x6000\_0300} + 4 \times k, \quad k \in \{0, 1, \dots, N_{\text{params}}-1\}$$

If a kernel contains at least one `ld.param.*` instruction (`uses_params == True`), the compiler emits a 2-instruction prologue at `_start:` to materialize `0x6000_0300` into `x4 (tp)`:

```riscv
_start:
<kernel_name>:
  lui  x4, 0x60000
  addi x4, x4, 768        # x4 = 0x60000300 (DEFAULT_PARAM_BASE)
```

Every subsequent `ld.param.<type> %dst, [param_k]` lowers to a single base+displacement load `lw <dst_rv>, <4*k>(x4)` (plus optional sub-word sign/zero extension).

### 5.2.2 Hardware Thread Identification (`x3` / `gp` and `CFG_AUTOSEED`)

Each of the 4 Compute Units (`cu` $\in \{0, 1, 2, 3\}$) contains 4 lockstep SIMD lanes (`lane` $\in \{0, 1, 2, 3\}$), yielding 16 concurrent hardware threads per block. Prior to asserting `CMD_START`, the host runtime writes the block's starting thread index (`base_tid`) to the hardware `CFG_AUTOSEED` register at MMIO offset `0x50` (`0xA000_0050`).

The RTL shell (`modular_multi_core_adapter`) executes a 16-cycle hardware seeding FSM that writes each lane's `x3 (gp)` register with its globally unique thread ID:

$$\text{x3}_{\text{cu}, \text{lane}} = \text{base\_tid} + 4 \times \text{cu} + \text{lane}$$

- **Single-Block Grid-Stride Launch (`THREAD_BASES = 0`)**: `base_tid = 0` seeds `x3` with `0..15` across the 16 hardware threads (`CU0: 0..3`, `CU1: 4..7`, `CU2: 8..11`, `CU3: 12..15`). Kernels iterate over arbitrary problem sizes $N$ using a `for (unsigned i = tid; i < n; i += 16)` grid-stride loop.
- **Multi-Block Grid Launch (`THREAD_BASES = 0, 16, 32, 48`)**: For kernels written in one-element-per-thread form (`unsigned i = blockIdx.x * blockDim.x + threadIdx.x;`), the host runtime dispatches multiple 16-thread blocks sequentially, seeding `CFG_AUTOSEED` with `0`, `16`, `32`, `48`, etc., so `x3` directly supplies the global thread index across the entire grid.

### 5.2.3 Complete RV32I/RV32IM Register Convention Table

Each SIMD lane in each Compute Unit maintains an independent 32-entry $\times$ 32-bit register file (`x0..x31`). The compiler partitions the 32 architectural registers as follows:

| RV32 Register | ABI Alias | Compiler Role | Mutability | Lifecycle & Hardware / Software Contract |
| :--- | :--- | :--- | :--- | :--- |
| `x0` | `zero` | Hardwired Zero Constant | Read-Only (`0`) | Hardware-enforced `0x0000_0000`; used as zero source for moves, negations, comparisons, and unconditional `jal x0, label`. |
| `x1` | `ra` | Reserved (Unused by PTX) | Reserved | Available for manual assembly tests (`JAL`/`JALR` link verification); excluded from PTX allocator pool. |
| `x2` | `sp` | Reserved (Unused by PTX) | Reserved | Freestanding SIMT kernels are stackless; excluded from PTX allocator pool. |
| `x3` | `gp` | Hardware Thread ID (`%tid.x`) | Read-Only by convention | Pre-seeded by hardware `CFG_AUTOSEED (0x50)` to `base_tid + cu*4 + lane` before kernel launch. Read by `mov.u32 %r, %tid.x`. |
| `x4` | `tp` | Parameter Block Base Pointer | Prologue-Initialized | Initialized to `0x6000_0300` at kernel entry if `uses_params` is true; base register for all `lw %dst, 4*k(x4)` parameter loads. |
| `x5` .. `x30` | `t0..t5`, `s0..s11`, `a0..a7` | General Allocatable Pool (26 Registers) | Read / Write | Unified linear-scan allocation pool for both 32-bit PTX virtual registers (`%r*`, `%rd*`, `%rs*`) and 1-bit PTX predicate registers (`%p*` stored as `0` or `1`). |
| `x31` | `t6` | Compiler Scratch Register | Ephemeral (Per-Stmt) | Reserved exclusively by the code generator to materialize 32-bit constants (`emit_li`), shift-add intermediate products (`emit_const_mul`), branchless `selp`/`min`/`max`/`abs` masks (`0xFFFF_FFFF` / `0x0000_0000`), and large memory offsets. Never live across PTX statement boundaries. |

---

## 5.3 Liveness Analysis & Loop-Aware Linear-Scan Register Allocator

LLVM's PTX backend emits Static Single Assignment (SSA)-like virtual registers where loop unrolling (such as the 4-round unrolled `xorshift32_grid_stride` kernel or the 2-parent bottom-up BFS kernel `rodinia_bfs_pull_2parent`) declares 49 or more virtual registers (`.reg .b32 %r<50>; .reg .pred %p<8>;`). Because each hardware lane has 26 allocatable registers (`x5..x30`) and no stack spilling is permitted, `allocate_registers()` implements a loop-aware linear-scan register allocator that reclaims dead virtual registers immediately after their last use.

### 5.3.1 Statement Def/Use Extraction (`stmt_defs_uses`)

For each statement $S_i$ at index $i \in \{0, \dots, N_{\text{stmts}}-1\}$:
- **Labels and `ret`**: Define $\emptyset$, use $\emptyset$.
- **Branches (`bra`, `bra.uni`)**: Define $\emptyset$; if predicated (`@%p` or `@!%p`), `uses = {stmt.pred}`.
- **Global Stores (`st.global.*`)**: Define $\emptyset$; all `%`-prefixed tokens extracted via regex `VREG_TOKEN_RE = r"%[A-Za-z_]\w*"` from both the `[%base+offset]` address operand and the value operand are added to `uses`.
- **All Other Instructions**: If `operands[0]` starts with `%`, `defs = {operands[0]}`. All `%`-prefixed tokens in `operands[1:]` (excluding special registers `%tid`, `%ctaid`, `%ntid`) plus `stmt.pred` (if any) are added to `uses`.

From these sets, an initial forward pass computes the raw definition and use bounds for every virtual register $v$:

$$\text{first\_def}[v] = \min \{ i \mid v \in \text{defs}(S_i) \cup \text{uses}(S_i) \}$$

$$\text{last\_use}[v] = \max \{ i \mid v \in \text{defs}(S_i) \cup \text{uses}(S_i) \}$$

### 5.3.2 Backward-Branch Live-Range Extension Across Loop Back-Edges

In a straight-line basic block, a virtual register $v$ is live over the closed interval $[\text{first\_def}[v], \text{last\_use}[v]]$. However, in a loop formed by a backward branch at statement index $\text{idx}$ targeting a label at index $t_{\text{idx}} \le \text{idx}$, a naïve interval would prematurely expire loop-invariant pointers, stride constants, or loop-carried induction variables after their last lexical appearance inside the loop body, allowing a subsequent instruction in the loop body to overwrite their physical register before the next iteration!

Crucially, registers defined *inside* the loop body ($\text{first\_def}[v] \ge t_{\text{idx}}$) are freshly recomputed on every iteration and do **not** carry state across the back-edge unless used after the branch. Only virtual registers defined **strictly before** the loop header ($\text{first\_def}[v] < t_{\text{idx}}$) and referenced inside the loop ($\text{last\_use}[v] \ge t_{\text{idx}}$) are live across the backward branch at $\text{idx}$.

`allocate_registers()` runs a fixed-point propagation loop until convergence:

```python
changed = True
while changed:
    changed = False
    for idx, st in enumerate(kernel.stmts):
        if st.op in ("bra", "bra.uni") and st.operands:
            target_lbl = st.operands[0]
            t_idx = label_idx[target_lbl]
            if t_idx <= idx:
                for v in list(first_def.keys()):
                    if first_def[v] < t_idx and last_use[v] >= t_idx and last_use[v] < idx:
                        last_use[v] = idx
                        changed = True
```

### 5.3.3 Linear-Scan Interval Expiration Algorithm

Once fixed-point live intervals $[\text{first\_def}[v], \text{last\_use}[v]]$ are finalized:

1. **Interval Sorting**: All virtual registers $v$ are sorted in ascending lexicographical order of $(\text{first\_def}[v], \text{last\_use}[v], v)$.
2. **Free Pool Initialization**: `free_regs` is initialized as a LIFO stack containing `reversed(ALLOCATABLE_RV_REGS)` so `free_regs.pop()` allocates `x5`, `x6`, `x7`, $\dots$ in ascending architectural order.
3. **Active Set Expiration & Assignment**: For each virtual register $v$ with interval $[\text{start}, \text{end}]$:
   - Every active tuple `(a_end, a_v, a_rv)` in `active` with `a_end < start` is expired, returning `a_rv` to `free_regs`.
   - Note the strict inequality `a_end < start`: if a statement at index `start` uses `a_v` for the last time (`a_end == start`) and defines `v`, `a_rv` remains in `active` during step `start` so `v` receives a distinct register (preventing read-after-write hazards within multi-instruction macro expansions), and `a_rv` is freed at `start + 1`.
   - If `free_regs` is empty, a `LoweringError` reports that register pressure exceeded 26 registers.

**Case Study — Unrolled 4-Round `xorshift32_grid_stride`**:
When Clang 21 compiles `xorshift32_grid_stride` with `#pragma unroll`, the PTX body declares **49 virtual registers** (`%r<45>` and `%p<4>`). Only 6 registers (the base pointers `In`, `Out`, scalar `key`, bound `n`, loop counter `i`, and stride constant) have $\text{first\_def}[v] < t_{\text{idx}}$ and are extended across the backward loop branch `bra.uni $L__BB0_2`. The remaining 43 SSA temporaries representing intermediate shifts (`x << 13`, `x >> 17`, `x << 5`) and XORs within the loop body have short non-overlapping lifetimes of 1–2 PTX statements. The linear-scan allocator recycles `x11..x14` across all 4 unrolled rounds, fitting all 49 virtual registers into **10 physical RV32I registers (`x5..x14`)** with zero register spills.

---

## 5.4 Complete PTX32-to-RV32I/RV32IM Instruction Lowering Rules

### 5.4.1 Constant Materialization Helper (`emit_li`)

Any 32-bit integer literal `val` is normalized to unsigned 32-bit `val32 = val & 0xFFFFFFFF` and signed 32-bit `sval32`:
- **Small Immediate ($-2048 \le \text{sval32} \le 2047$)**: Emits a single instruction:
  ```riscv
  addi <reg>, x0, <sval32>
  ```
- **Large Immediate ($|\text{sval32}| > 2047$)**: Computes sign-compensated upper 20 bits `upper = ((val32 + 0x800) >> 12) & 0xFFFFF` and signed 12-bit remainder `lower = val32 - (upper << 12)`:
  ```riscv
  lui  <reg>, 0x<upper:x>
  addi <reg>, <reg>, <lower>   # Omitted if lower == 0
  ```

### 5.4.2 Parameter Loads, Special Registers & Type Conversions (`cvt.*`, `mov.*`, `cvta.*`)

| PTX32 Instruction Pattern | Emitted RV32I Instruction Sequence | Notes & Origin Tracking |
| :--- | :--- | :--- |
| `ld.param.{b32,u32,s32} %d, [param_k]` | `lw rd, (4*k)(x4)` | Loads 32-bit parameter $k$ from `0x60000300 + 4*k`. |
| `ld.param.{u8,b8} %d, [param_k]` | `lw rd, (4*k)(x4)`<br>`andi rd, rd, 255` | Zero-extends 8-bit parameter to 32 bits. |
| `ld.param.s8 %d, [param_k]` | `lw rd, (4*k)(x4)`<br>`slli rd, rd, 24`<br>`srai rd, rd, 24` | Sign-extends 8-bit parameter to 32 bits. |
| `ld.param.{u16,b16} %d, [param_k]` | `lw rd, (4*k)(x4)`<br>`slli rd, rd, 16`<br>`srli rd, rd, 16` | Zero-extends 16-bit parameter to 32 bits. |
| `ld.param.s16 %d, [param_k]` | `lw rd, (4*k)(x4)`<br>`slli rd, rd, 16`<br>`srai rd, rd, 16` | Sign-extends 16-bit parameter to 32 bits. |
| `cvta.to.global.u32 %d, %s`<br>`mov.{u32,b32,s32,u16,b16,s16} %d, %s` | `addi rd, rs, 0` *(elided if `rd == rs`)* | Flat 32-bit global address space requires no segment translation. |
| `mov.u32 %d, %tid.x` | `addi rd, x3, 0` | Records `special_const_origin[%d] = "tid.x"`. |
| `mov.u32 %d, %ctaid.x` | `emit_li(rd, grid_block_id)` | Records `special_const_origin[%d] = "ctaid.x"` (default `0`). |
| `mov.u32 %d, %ntid.x` | `emit_li(rd, block_dim_x)` | Records `special_const_origin[%d] = "ntid.x"` (default `16`). |
| `mov.u32 %d, {%tid.y, %tid.z, %ctaid.y, %ctaid.z}` | `addi rd, x0, 0` | 2D/3D thread/block offsets default to `0` in 1D grid mode. |
| `mov.u32 %d, {%ntid.y, %ntid.z, %nctaid.*}` | `addi rd, x0, 1` | 2D/3D dimensions default to `1`. |
| `cvt.{u32,s32}.{u8,b8} %d, %s` | `andi rd, rs, 255` | 8-bit unsigned truncation/zero-extension. |
| `cvt.{u32,s32}.s8 %d, %s` | `slli rd, rs, 24`<br>`srai rd, rd, 24` | 8-bit signed truncation/sign-extension. |
| `cvt.{u32,s32}.{u16,b16} %d, %s` | `slli rd, rs, 16`<br>`srli rd, rd, 16` | 16-bit unsigned truncation/zero-extension. |
| `cvt.{u32,s32}.s16 %d, %s` | `slli rd, rs, 16`<br>`srai rd, rd, 16` | 16-bit signed truncation/sign-extension. |

### 5.4.3 Constant Shift-Add Synthesis (`emit_const_mul`) & `mad.lo` Idioms

To execute integer scaling and address calculations on pure `RV32I` hardware (`0` DSP slices) as well as `RV32IM`, `emit_const_mul(dst_rv, src_rv, imm)` synthesizes multiplication by any constant $C = \pm 2^k$ or $C = \pm (2^a \pm 2^b)$ in at most 4 instructions:

| Multiplier Constant $C$ (`s_imm`) | Synthesized RV32I Sequence (`emit_const_mul`) | Example Constants |
| :--- | :--- | :--- |
| $C = 0$ | `addi rd, x0, 0` | `0` |
| $C = +1$ | `addi rd, rs, 0` *(elided if `rd == rs`)* | `1` |
| $C = -1$ | `sub rd, x0, rs` | `-1` |
| $C = \pm 2^k$ | `slli rd, rs, k`<br>`[sub rd, x0, rd]` *(if $C < 0$)* | `2, 4, 8, 16, -4, -16, ...` |
| $C = \pm(2^a + 1)$ | `slli x31, rs, a`<br>`add rd, x31, rs`<br>`[sub rd, x0, rd]` *(if $C < 0$)* | `3, 5, 9, 17, 33, -3, -5, ...` |
| $C = \pm(2^a + 2^b),\; b > 0$ | `slli x31, rs, a`<br>`slli rd, rs, b`<br>`add rd, x31, rd`<br>`[sub rd, x0, rd]` *(if $C < 0$)* | `6, 10, 12, 18, 20, 24, ...` |
| $C = \pm(2^{a+1} - 1)$ | `slli x31, rs, a+1`<br>`sub rd, x31, rs`<br>`[sub rd, x0, rd]` *(if $C < 0$)* | `7, 15, 31, 63, -7, -15, ...` |
| $C = \pm(2^{a+1} - 2^b),\; b > 0$ | `slli x31, rs, a+1`<br>`slli rd, rs, b`<br>`sub rd, x31, rd`<br>`[sub rd, x0, rd]` *(if $C < 0$)* | `14, 28, 30, 56, 60, 62, ...` |

For `mad.lo.{s32,u32} %d, %a, %b, %c`, the compiler matches three ordered idioms:
1. **Idiom A — CUDA Global Thread ID (`{%a, %b}` originated from `{"ctaid.x", "ntid.x"}`)**: Since `CFG_AUTOSEED` already seeds `x3` (`%c`) with `block_base + tid` when `grid_block_id == 0`, this folds to `addi rd, rc, 0` (or adds `grid_block_id * block_dim_x` if statically non-zero).
2. **Idiom B — Constant Scale Multiply-Accumulate (`%a * imm + %c`)**: Calls `emit_const_mul("x31", ra, imm)` followed by `add rd, rc, x31` (used heavily by pointer indexing `&arr[i]` where `imm = 4`, and by Gaussian/LUD/LavaMD kernels where `imm = 3` or `5`). If `emit_const_mul` returns `None` and `--march rv32im` is active, emits `emit_li("x31", imm); mul x31, ra, x31; add rd, rc, x31`.
3. **Idiom C — General Register Multiply-Accumulate (`%a * %b + %c` on `RV32IM`)**: Emits `mul x31, ra, rb; add rd, x31, rc`.

### 5.4.4 Native `RV32M` Multiply, Divide, and Remainder Lowering (`--march rv32im`)

When `--march rv32im` is enabled, arbitrary non-power-of-two multiplies, high-half 64-bit products, divisions, and remainders lower directly to hardware `RV32M` instructions (`opcode = 0x33, funct7 = 0x01`):

| PTX32 Instruction | RV32M Lowering (`%b` is register `rb`) | RV32M Lowering (`b` is immediate `imm`) |
| :--- | :--- | :--- |
| `mul.lo.{s32,u32} %d, %a, %b`<br>`mul.wide.{s32,u32} %d, %a, %b` | `mul rd, ra, rb` | `emit_const_mul` if matches; else `emit_li("x31", imm); mul rd, ra, x31` |
| `mul.hi.s32 %d, %a, %b` | `mulh rd, ra, rb` | `emit_li("x31", imm); mulh rd, ra, x31` |
| `mul.hi.u32 %d, %a, %b` | `mulhu rd, ra, rb` | `emit_li("x31", imm); mulhu rd, ra, x31` |
| `div.s32 %d, %a, %b` | `div rd, ra, rb` | `emit_li("x31", imm); div rd, ra, x31` |
| `div.u32 %d, %a, %b` | `divu rd, ra, rb` | `emit_li("x31", imm); divu rd, ra, x31` |
| `rem.s32 %d, %a, %b` | `rem rd, ra, rb` | `emit_li("x31", imm); rem rd, ra, x31` |
| `rem.u32 %d, %a, %b` | `remu rd, ra, rb` | `emit_li("x31", imm); remu rd, ra, x31` |

### 5.4.5 ALU, Bitwise, Shifts, Unary Ops, Branchless `abs`/`min`/`max`, and `selp`

Because the 4-lane SIMD pipeline faults on intra-warp branch divergence (`CORE_DIVERGENCE`), all per-thread conditional assignments in CUDA kernels are lowered to branchless dataflow instructions using full-word bitmasks (`0xFFFF_FFFF` or `0x0000_0000`) synthesized in `x31`:

| PTX32 Instruction | Emitted RV32I Instruction Sequence | Mathematical Identity |
| :--- | :--- | :--- |
| `add.{s32,u32,b32} %d, %a, %b` | `add rd, ra, rb` (or `addi rd, ra, imm` if $\text{imm} \in [-2048, 2047]$) | $\text{rd} = (\text{ra} + \text{rb}) \bmod 2^{32}$ |
| `sub.{s32,u32,b32} %d, %a, %b` | `sub rd, ra, rb` (or `addi rd, ra, -imm` if $-\text{imm} \in [-2048, 2047]$) | $\text{rd} = (\text{ra} - \text{rb}) \bmod 2^{32}$ |
| `shl.b32 %d, %a, %b` | `sll rd, ra, rb` (or `slli rd, ra, imm` for $\text{imm} \in [0, 31]$) | Logical left shift |
| `shr.{u32,b32} %d, %a, %b` | `srl rd, ra, rb` (or `srli rd, ra, imm` for $\text{imm} \in [0, 31]$) | Logical right shift |
| `shr.s32 %d, %a, %b` | `sra rd, ra, rb` (or `srai rd, ra, imm` for $\text{imm} \in [0, 31]$) | Arithmetic right shift |
| `and.{b32,pred} %d, %a, %b`<br>`or.{b32,pred} %d, %a, %b`<br>`xor.{b32,pred} %d, %a, %b` | `and` / `or` / `xor rd, ra, rb`<br>(or `andi` / `ori` / `xori` if signed 32-bit $\text{imm} \in [-2048, 2047]$) | Predicate registers `%p*` are stored as `0` or `1` in standard GPRs. |
| `not.b32 %d, %s` | `xori rd, rs, -1` | Bitwise one's complement `~rs` |
| `not.pred %d, %p` | `xori rd, rp, 1` | Boolean negation `!rp` (`0 <-> 1`) |
| `neg.s32 %d, %s` | `sub rd, x0, rs` | Two's complement negation `-rs` |
| `abs.s32 %d, %s` | `srai x31, rs, 31`<br>`xor rd, rs, x31`<br>`sub rd, rd, x31` | Branchless absolute value: $\text{mask} = \text{rs} \gg_s 31 \in \{0, -1\}$; $(\text{rs} \oplus \text{mask}) - \text{mask}$ |
| `min.{s32,u32} %d, %a, %b` | `slt[u] x31, ra, rb`<br>`sub x31, x0, x31`<br>`xor rd, ra, rb`<br>`and rd, rd, x31`<br>`xor rd, rd, rb` | $\text{x31} = (\text{ra} < \text{rb}) \text{ ? } \text{-1} : 0$;<br>$\text{rd} = \text{rb} \oplus ((\text{ra} \oplus \text{rb}) \ \& \ \text{x31})$ |
| `max.{s32,u32} %d, %a, %b` | `slt[u] x31, rb, ra`<br>`sub x31, x0, x31`<br>`xor rd, ra, rb`<br>`and rd, rd, x31`<br>`xor rd, rd, rb` | $\text{x31} = (\text{rb} < \text{ra}) \text{ ? } \text{-1} : 0$;<br>$\text{rd} = \text{rb} \oplus ((\text{ra} \oplus \text{rb}) \ \& \ \text{x31})$ |
| `selp.{b32,u32,s32} %d, 1, 0, %p` | `addi rd, rp, 0` *(elided if `rd == rp`)* | Boolean-to-integer promotion |
| `selp.{b32,u32,s32} %d, 0, 1, %p` | `xori rd, rp, 1` | Inverted boolean-to-integer promotion |
| `selp.{b32,u32,s32} %d, %a, %b, %p` | `sub x31, x0, rp`<br>`xor rd, ra, rb`<br>`and rd, rd, x31`<br>`xor rd, rd, rb` | $\text{x31} = -\text{rp} \in \{\text{0xFFFFFFFF}, 0\}$;<br>$\text{rd} = \text{rb} \oplus ((\text{ra} \oplus \text{rb}) \ \& \ \text{x31})$ |
| `selp.{b32,u32,s32} %d, %a, 0, %p` | `sub x31, x0, rp`<br>`and rd, ra, x31` | 2-instruction fast path when false operand is `0` |
| `selp.{b32,u32,s32} %d, 0, %b, %p` | `sub x31, x0, rp`<br>`xori x31, x31, -1`<br>`and rd, rb, x31` | 3-instruction fast path when true operand is `0` |

### 5.4.6 All 6 `setp` Predicate Comparisons (`setp.{lt,ge,gt,le,eq,ne}.{s32,u32,b32}`)

Every `setp.<cmp>.<type> %p, %a, %b` instruction produces an exact `0` or `1` integer value in the physical register `rp` mapped to `%p`. For `s32`, `slt`/`slti` are used; for `u32` and `b32`, `sltu`/`sltiu` are used:

| PTX32 Comparison | Register Operand `%b` (`rb`) | Immediate Operand `imm` ($\in [-2048, 2047]$ Fast Path) |
| :--- | :--- | :--- |
| `setp.lt.{s32,u32,b32}` | `slt[u] rp, ra, rb` | `slti[u] rp, ra, imm` |
| `setp.ge.{s32,u32,b32}` | `slt[u] rp, ra, rb`<br>`xori rp, rp, 1` | `slti[u] rp, ra, imm`<br>`xori rp, rp, 1` |
| `setp.gt.{s32,u32,b32}` | `slt[u] rp, rb, ra` | `emit_li("x31", imm)`<br>`slt[u] rp, x31, ra` |
| `setp.le.{s32,u32,b32}` | `slt[u] rp, rb, ra`<br>`xori rp, rp, 1` | `emit_li("x31", imm)`<br>`slt[u] rp, x31, ra`<br>`xori rp, rp, 1` |
| `setp.eq.{s32,u32,b32}` | `xor rp, ra, rb`<br>`sltiu rp, rp, 1` | `emit_li("x31", imm)`<br>`xor rp, ra, x31`<br>`sltiu rp, rp, 1` |
| `setp.ne.{s32,u32,b32}` | `xor rp, ra, rb`<br>`sltu rp, x0, rp` | `emit_li("x31", imm)`<br>`xor rp, ra, x31`<br>`sltu rp, x0, rp` |

### 5.4.7 Global Memory Addressing (`ld.global` / `st.global`) & Control Flow

`parse_mem_operand()` parses PTX address expressions of the form `[%base]`, `[%base+offset]`, and Clang's negative displacement syntax `[%base+-offset]` (such as `[%r24+-8]` in `stencil_3tap_grid_stride`):

| PTX32 Memory / Branch Instruction | Condition / Offset Range | Emitted RV32I Instruction Sequence |
| :--- | :--- | :--- |
| `ld.global[.nc].{b32,u32,s32} %d, [%b+off]` | $-2048 \le \text{off} \le 2047$ | `lw rd, off(rb)` |
| `ld.global[.nc].{b32,u32,s32} %d, [%b+off]` | $|\text{off}| > 2047$ | `emit_li("x31", off)`<br>`add x31, rb, x31`<br>`lw rd, 0(x31)` |
| `st.global.{b32,u32,s32} [%b+off], %v` | $-2048 \le \text{off} \le 2047$ | `sw rv, off(rb)` *(if operand is `0`, `rv = x0`)* |
| `st.global.{b32,u32,s32} [%b+off], %v` | $|\text{off}| > 2047$ | `emit_li("x31", off)`<br>`add x31, rb, x31`<br>`sw rv, 0(x31)` |
| `@%p bra[.uni] $L_target` | Predicate true (`rp != 0`) | `bne rp, x0, .L_<kernel>_<target>` |
| `@!%p bra[.uni] $L_target` | Predicate negated (`rp == 0`) | `beq rp, x0, .L_<kernel>_<target>` |
| `bra[.uni] $L_target` | Unconditional branch | `jal x0, .L_<kernel>_<target>` |
| `ret` | Kernel termination | `.word 0x0000302b` (GPGPU `HALT`) |

---

## 5.5 Host Runtime Driver & Fail-Closed MMIO Sandbox (`modular_cuda_launch`)

On the physical Kria KV260 (`aarch64-linux-gnu`), direct user-space MMIO over `/dev/uio4` (`0xA000_0000`) or `/dev/mem` (`0x6000_0000`) carries a critical system-level risk: an unclocked PL domain, a width-mismatched AXI bridge, or an unclaimed AXI transaction can stall the Cortex-A53 CPU core indefinitely in an uninterruptible kernel state (`D` state). To prevent board lockups, the host runtime (`driver/src/modular_cuda_launch.h`, `driver/src/modular_cuda_launch_flow.cpp`, and `driver/src/modular_linux_transport.h`) implements a **fail-closed, process-isolated MMIO sandbox**.

### 5.5.1 Declarative Launch Specification Format (`.spec`)

`parseSpecFile()` parses a line-oriented, `#`-commented declarative launch specification file before touching any device file descriptors:

| Directive | Syntax | Validation Contract in `parseSpecFile()` |
| :--- | :--- | :--- |
| `KERNEL` | `KERNEL <name>` | Non-empty string identifying the compiled kernel in telemetry output. |
| `ACTIVE_MASK` | `ACTIVE_MASK <1..15>` | 4-bit per-CU lane mask (`15` = all 4 lanes active across all 4 CUs = 16 threads). |
| `PARAM_BASE` | `PARAM_BASE <addr>` | 32-bit aligned DDR address $\ge \text{0x6000\_0000}$ (default `0x6000_0300`). |
| `PARAMS` | `PARAMS <w0> <w1> ...` | 32-bit parameter words staged starting at `PARAM_BASE`. |
| `THREAD_BASES` | `THREAD_BASES <b0> <b1> ...` | One or more block thread-base offsets written to `CFG_AUTOSEED (0x50)` (default `0`). |
| `PROGRAM` | `PROGRAM <w0> ... <wN>` | 1 to 256 32-bit instruction words; **must** terminate with `0x0000302b` (`HALT`). |
| `WRITE` | `WRITE <addr> <w0> <w1> ...` | Input array words staged to DDR; range validated within `[0x6000_0000, 0x6010_0000)`. |
| `READ` | `READ <label> <addr> <count>` | Output region (`1..16384` words) zero-initialized before launch and read back after completion. |
| `EXPECT` | `EXPECT <label> <w0> ...` | Optional golden reference words matched 1-for-1 against `<label>` during `ddr_readback`. |

### 5.5.2 Forked Worker Process MMIO Isolation (`SupervisedTransport`)

The launcher binary (`modular_cuda_launch`) never calls `open()` on `/dev/uio*` or `/dev/mem`. Instead, an external supervisor opens `/dev/uio4` (`control_fd`) and `/dev/mem` (`ddr_fd`, requiring `O_RDWR | O_SYNC` verified via `fcntl(fd, F_GETFL)` and `fstat()`) and passes the borrowed file descriptors via command-line arguments:

```bash
modular_cuda_launch_aarch64 \
  --control-fd 3 \
  --ddr-fd 4 \
  --timeout-ms 500 \
  --poll-budget 100000 \
  --spec <path.spec>
```

Each execution phase (`discovery`, `ddr_stage`, `load_and_launch`, `ddr_readback`) constructs a scoped `PhysicalSession` backed by `modular_linux::SupervisedTransport`:
1. `SupervisedTransport` creates a `socketpair()` and `fork()`s a dedicated child worker process (`worker_pid`) that `mmap()`s either the 64 KiB control aperture (`0xA000_0000`) or the 1 MiB DDR aperture (`0x6000_0000 .. 0x600F_FFFF`).
2. Every 32-bit `read32()` or `write32()` request is serialized over the socket with a monotonically increasing `sequence_` number, while the parent process waits with a strict `poll()` deadline of `timeout_ms` (`1..1000 ms`).
3. If the worker fails to respond within `timeout_ms`, the parent immediately calls `poison()`, marks `uncertain_ = true` and `outstanding_ = true`, kills/retires the worker session, and aborts the flow with `Stop{"transport_failure"}` without ever issuing an unsafe retry or soft reset on a potentially wedged bus.

### 5.5.3 Sequence-Checked 4-Phase Execution Protocol & Double-Read Polling

`modular_cuda_launch::run()` executes four strictly ordered MMIO sessions:

```mermaid
sequenceDiagram
    participant Host as Host Launcher (Guard)
    participant CSR as AXI-Lite Control (0xA000_0000)
    participant DDR as AXI4 DDR4 Window (0x6000_0000)

    Note over Host,CSR: Phase 1: discovery (Space::Control)
    Host->>CSR: Read ID(0x00), VERSION(0x04), CAPS(0x08), LOADER_ID(0x100)
    CSR-->>Host: Verify 0x4D435301, 0x00010004, 0x0004000F, 0x4C445231
    Host->>CSR: Read STATUS(0x0C), IRQ_PENDING(0x20), CMD_ACK(0x18)
    Host->>CSR: If dirty, write CMD_SOFTRESET (seq<<16 | 1) to 0x14 & verify ACK

    Note over Host,DDR: Phase 2: ddr_stage (Space::Ddr)
    Host->>DDR: Zero-fill all READ output regions (checkedWrite32)
    Host->>DDR: Stage all WRITE input blocks (checkedWrite32)
    Host->>DDR: Stage PARAMS array at PARAM_BASE 0x6000_0300 (checkedWrite32)

    Note over Host,CSR: Phase 3: load_and_launch (Space::Control)
    loop For each base_tid in THREAD_BASES
        Host->>CSR: Program Loader BEGIN(0x11C=0), WRITE words(0x110/0x114/0x11C=1), COMMIT(0x11C=2)
        Host->>CSR: Write base_tid to CFG_AUTOSEED(0x50), verify readback == 0
        Host->>CSR: Write PC=0(0x24/0x28), WORK_CFG(0x2C), IRQ_ENABLE=1(0x10)
        Host->>CSR: Issue CMD_START (seq<<16 | 2) to 0x14, verify CMD_ACK(0x18)
        Host->>CSR: waitCompletion() double-read STATUS(0x0C)==0xF06 & PENDING(0x20)&1
        Host->>CSR: Issue CMD_SNAPSHOT (seq<<16 | 4), read RETIRED(0x30/0x34) & CU_RETIRED(0x70..0x7C)
    end

    Note over Host,DDR: Phase 4: ddr_readback (Space::Ddr)
    Host->>DDR: Read all READ regions & compare against EXPECT golden vectors
```

Key hardware-software verification invariants enforced during Phase 3 (`load_and_launch`):
- **Checked Writes (`checkedWrite32`)**: Every configuration write to DDR or writable CSRs (`0x24`, `0x28`, `0x2c`, `0x10`, `0x110`, `0x114`, `0x118`) immediately reads back the target address and aborts with `Stop{"readback_mismatch"}` on any discrepancy.
- **Sequence-Checked Commands (`issueCommand`)**: Every command written to `0x14` packs a 16-bit sequence number `(seq << 16) | opcode` and verifies that `CMD_ACK (0x18)` echoes `(seq << 16)` with zero rejection bits.
- **Double-Read Status Stability Polling (`waitCompletion`)**: Within `poll_budget`, each poll iteration reads `s1 = read32(0x0c)`, `pending = read32(0x20)`, and `s2 = read32(0x0c)`. If `s1 != s2` (status was mid-transition), the sample is discarded. If `pending` asserts `MODULAR_CSR_IRQ_FAULT` or `MODULAR_CSR_IRQ_REJECTED`, or if any CU fault bit `(s2 & 0xF000u)` is non-zero, execution halts immediately with `Stop{"engine_fault_or_rejection"}`. Completion succeeds only when `(pending & MODULAR_CSR_IRQ_DONE) != 0` and `s2 == 0x00000f06u` (all 4 CUs halted cleanly).
- **Per-CU Retirement Cross-Check**: After issuing `CMD_SNAPSHOT`, the driver verifies that `SNAP_SEQ (0x38)` matches `snap_seq`, reads each Compute Unit's individual retirement counter `cu_retired[0..3]` at `0x70..0x7c`, verifies `cu_retired[cu] > 0`, and checks that $\sum_{c=0}^{3} \text{cu\_retired}[c] == \text{total\_retired}$.

### 5.5.4 Structured JSON Telemetry Output

Upon completion or preflight/runtime abort, `modular_cuda_launch::json()` serializes a complete diagnostic report to `stdout`:

```json
{
  "flow": "modular_cuda_launch_4cu",
  "kernel_name": "vector_add",
  "result": "PASS",
  "phase": "complete",
  "error": "none",
  "gpu_may_be_running": false,
  "program_word_count": 25,
  "total_retired_all_blocks": 400,
  "total_polls_all_blocks": 106,
  "observed_id": "0x4d435301",
  "observed_version": "0x10004",
  "observed_caps": "0x4000f",
  "observed_loader_id": "0x4c445231",
  "block_launches": [
    {
      "block_index": 0,
      "thread_base": 0,
      "status": "0xf06",
      "pending": "0x1",
      "polls": 27,
      "total_retired": 100,
      "cu_retired": [25, 25, 25, 25],
      "cu_status": ["0x2", "0x2", "0x2", "0x2"]
    }
  ],
  "readbacks": [
    {
      "label": "C",
      "address": "0x60000800",
      "word_count": 64,
      "verified": true,
      "match": true,
      "mismatch_count": 0,
      "actual_u32": [3000, 3010, 3020, 3030],
      "actual_hex": ["0x00000bb8", "0x00000bc2", "0x00000bcc", "0x00000bd6"]
    }
  ]
}
```
