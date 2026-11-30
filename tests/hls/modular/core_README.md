# Explicit-stage SIMT core prototype

## Owned sources

- [Core state and bounded transition](../../../hls/src/modular/rv_core.h)
- [Packed top declaration](core_smoke_top.h)
- [Four-lane HLS adapter](core_smoke_top.cpp)
- [Independent raw-instruction testbench](core_smoke_tb.cpp)

No shared runner, CMake target, task document, legacy core, board IP, or ABI is
changed by this increment. The following commands run from the repository root.

## Build and validation

```sh
g++ -std=c++14 -O1 -Wno-unknown-pragmas \
  -I/mnt/vivado/2026.1/Vitis/include -Ihls/src \
  tests/hls/modular/core_smoke_top.cpp tests/hls/modular/core_smoke_tb.cpp \
  -o /tmp/modular_core_smoke
timeout 120s /tmp/modular_core_smoke
```

Verified 2026-10-17 with Vitis HLS 2026.1:

| Gate | Result |
| --- | --- |
| Native g++ C++14 | PASS, 5,520 assertions, 1,899 top calls |
| Vitis C simulation | PASS, 5,519 assertions, 1,899 top calls |
| C synthesis, K26, target 10 ns | PASS |
| Verilog/XSim C/RTL co-simulation | PASS, 1,899 top calls, 505,275 execution clocks |
| Native 32-lane template | Full-mask HALT only; not 32-lane RTL validation |

The one-assertion difference is the native-only 32-lane instantiation. For HLS,
add only the adapter as a design file and the testbench as a testbench file;
use `-std=c++14 -DCORE_SMOKE_COSIM -I<root>/hls/src
-I<root>/tests/hls/modular` for both, top `modular_core_tick`, Vivado flow target,
part `xck26-sfvc784-2LV-c`, clock 10 ns. Run `csim_design`, `csynth_design`, then
`cosim_design -rtl verilog -tool xsim -trace_level all` in an isolated project.
The validation Tcl, project, log, reports, RTL, and wave database for this run
are temporary artifacts under `/tmp/riscv_modular_core_validation.tcl`,
`/tmp/riscv_modular_core_validation.log`, and `/tmp/riscv_modular_core_hls`.
They are not checked-in reproducibility artifacts and may be removed by the OS.

An additional full native UBSan run stopped inside the vendor `ap_private.h`
implementation on a negative left shift. It is **not** a clean full-UBSan result;
the ordinary native and generated-RTL results above passed. Vendor headers were
not changed. HLS also reports power-on initialized state, an array-index
performance warning, and deprecated project-flow commands. System integration
must explicitly establish the reset/epoch policy rather than assuming HLS
power-on initialization is equivalent to draining a live external bus.

HLS estimates: 9,692 LUTs, 7,803 FFs, four BRAM18s, zero DSPs, estimated clock
4.779 ns (not routed timing). Estimated call latency 271--350 clocks; observed
co-simulation latency 263--326 clocks. Whole-state next-state copying currently
duplicates the register RAM and adds substantial tick overhead. These figures
are not evidence of full-system timing closure or throughput.

## Exact verification top

```cpp
void modular_core_tick(ap_uint<256> control, bool instruction_valid,
    ap_uint<32> instruction, bool instruction_fault, bool memory_ready,
    bool response_valid, ResponseBits response, bool& fetch_valid,
    ap_uint<32>& fetch_address, bool& memory_valid, RequestBits& memory_request,
    bool& response_ready, ap_uint<128>& status, ap_uint<32>& register_data,
    ap_uint<32>& events, ap_uint<512>& snapshot);
```

`RequestBits` is the existing explicit 160-bit internal request format;
`ResponseBits` is its 128-bit tagged response. `ap_ctrl_hs` wraps a **logical
tick**, not an autonomous core clock. Inputs are one invocation's samples;
outputs describe its **pre-transition** state. Consume output-reference valid
signals/ap_done according to the generated HLS interface. The external testbench
advances logical handshakes once per completed invocation. These ports are not
claimed to implement a production continuously clocked ready/valid or AXI bus.

### Control packet

| Bits | Meaning |
| --- | --- |
| 0 / 1 / 2 / 3 | soft reset / start / configure register / snapshot request |
| 63:32 | starting byte PC |
| 95:64 | active mask (four low bits used by this top) |
| 111:96 / 119:112 / 135:120 | epoch / CU / warp identity |
| 143:136 / 148:144 / 191:160 | configuration lane / register / data |
| 207:192 | snapshot sequence |

Other control bits are ignored; this is an experimental test ABI, not a CSR map.
Configuration is accepted only while stopped and without simultaneous start;
x0 writes are acknowledged but ignored. Configuration selectors also select the
old-state combinational register readback. Invalid lanes read zero.

Event bits 0/1 are reset accepted/rejected, 2/3 start accepted/rejected,
4/5 configuration accepted/rejected, and 6 snapshot accepted. A stopped reset
takes precedence over start/configuration; those operations are not processed
on that invocation. Busy reset/start/configuration cannot abort accepted work.
Start with a zero mask is rejected; a misaligned starting PC is accepted then
faulted without fetching. Start preserves registers and counters (including the
transaction sequence), while reset clears them. Supply a fresh epoch whenever
external reset or finite transaction-tag wrap could otherwise alias stale data.

### Status and snapshot

Status: bit 0 running, 1 halted, 5:2 core fault, 6/7/8/9/10 IF/ID/EX/MEM/WB
valid, 11 waiting for memory response, 19:16 memory fault, 31:24 current memory
lane, 63:32 current architectural byte PC, 127:64 retired instruction count.
Fault codes are defined in the core header; faults stop without HALT or retiring
the faulting instruction. HALT `0x0000302b` retires at WB, advances PC by four,
and sets halted. One retirement represents the whole active warp instruction.

Snapshot is captured independently of memory progress from pre-transition
state, acknowledged immediately, and visible on the **next** invocation; it
persists until replaced/reset. Snapshot bits: 127:0 status, 191:128 logical
ticks, 255:192 requests, 319:256 matching responses, 383:320 bad-tag responses,
399:384 snapshot sequence, 431:400 active mask, 447:432 next transaction,
463:448 epoch, 479:464 warp, 487:480 CU, upper bits zero. The tick counter counts
invocations, not hardware clocks. Simultaneous reset and snapshot captures old
state, rather than a post-reset image.

## Execution and memory contracts

- One warp, compile-time `LANES` in 1..32, one instruction in flight. Explicit
  valid-register progression IF -> ID (source-register read) -> EX -> MEM -> WB.
  No scoreboard, bypass, instruction overlap, or speculative side effects.
- Read-only instruction bus: `fetch_valid` and the byte address remain asserted
  and stable until `instruction_valid`; supply the addressed word and optional
  fault. No instruction request queue, data request tag, or external ELF needed.
- Supported subset: LUI/AUIPC; ADDI/SLTI/SLTIU/ANDI/ORI/XORI/SLLI/SRLI/SRAI;
  ADD/SUB/AND/OR/XOR/SLT/SLTU/SLL/SRL/SRA; all six base conditional branches;
  JAL/JALR; aligned LW/SW; exact custom HALT. Unsupported encodings fault.
- Control-flow next PCs must agree across active lanes; divergence faults.
  There is no reconvergence stack or divergent-path scheduler. Inactive lanes
  neither issue memory nor commit registers. All register/memory data is 32-bit.
- EX prevalidates every active lane's memory address before the first request.
  MEM issues one aligned full-word request per active lane in ascending order,
  with one outstanding request. Request packet is stable until accepted.
  Ready is exposed only while waiting for its response, not on the issue tick;
  the producer must hold its response until a logical response handshake.
- Match transaction, epoch, CU, warp, and lane. Bad tags are consumed and counted,
  but the real outstanding request remains pending. After its matching response,
  terminate with protocol fault; never silently cancel accepted stores.
- Response reserved bits or unsupported fault codes fault. Bus errors fault.
  Loads write registers only after **all** active lane responses succeed; stores
  retire only after **all** acknowledgements. Stores to equal lane addresses are
  ordered lane-by-lane; this is not an atomic vector store.

## Coverage and remaining gates

Independent immediate encoders and fixed expected results cover dependent ALU,
x0, all supported ALU/branch operation classes, negative branch/memory offsets,
high/wrapping byte PC, JAL/JALR link and bit-zero clearing, shift masking,
full/sparse lane masks, per-lane sentinel writes, request/response stalls,
snapshot during memory wait, busy-control rejection, restart, fetch failure,
illegal encodings, instruction/data alignment, divergent next PC, all five
mismatched tags, response reserved/fault encodings, and a later-lane load error.
Each run is bounded by 6,000 logical calls, plus an external process timeout.

**Not deploy-ready and not an ISA-compliant RV32I implementation.** No AXI/CSR,
scheduler/arbiter, multi-warp/CU integration, board build, place-and-route,
physical timing, host deployment, or hardware test has been performed. No
interrupts, exceptions/traps, fence semantics, atomics, compressed ISA, byte or
halfword memory, or data/instruction coherence. A core waiting for a missing
real response intentionally waits indefinitely (each call still terminates).
Snapshot visibility is per call, not live during a call. Physical reset cannot
preserve an externally outstanding transaction. Store effects may already be
visible before a later lane/bus fault and cannot be rolled back. Sixteen-bit
transaction/epoch tags require an external lifetime and stale-response policy.
The next gates are a real clocked bus adapter, integration/resource scaling,
system reset/epoch ownership, broader verification, timing closure, and board
validation; these require changes outside the four-source ownership boundary.
