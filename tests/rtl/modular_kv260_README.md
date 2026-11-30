# Isolated modular-only KV260 platform

[Builder](../../fpga/scripts/build_modular_kv260.tcl) and
[board boundary](../../fpga/rtl/modular_kv260_wrapper.v) are independent of all
legacy project/build scripts. The reusable
[shell](../../fpga/rtl/modular_single_core_top.v) is unchanged. Actual generated
`modular_system_tick` RTL is required; there is no stub or packaged legacy HLS IP.

## Invocation and artifacts

With the repository Vivado environment loaded, invoke Vivado batch with
`-source fpga/scripts/build_modular_kv260.tcl`, using an external **900-second**
timeout. Default behavior is manifest check, input staging, project/BD creation,
actual `validate_bd_design`, output-product generation and HDL wrapper creation.
Optional `-tclargs -implement` also synthesizes and routes, with utilization,
timing, clocks, route-status and DRC reports. It requires nonnegative routed
WNS/WHS and no DRC errors/black boxes. There is intentionally **no bitstream
option, hardware export, board connection, SSH or deployment**.

Optional `-tclargs -test-control` runs a generated XSim testbench against the
actual staged wrapper/shell/HLS RTL after BD generation. It performs 13 reads and
7 writes: absolute loader ID/staging access, invalid low/high window aliases,
window-end/undefined/misaligned offsets, invalid writes without staging mutation,
both AW-before-W and W-before-AW, byte strobes, and held B/R responses. It also
rejects any unexpected DDR request without a launch. It does not simulate the
PS, SmartConnect or PLLs and does not execute a kernel. Flags can be combined.

All project/output artifacts are under `build/modular_kv260`; the project is
recreated with `-force`. Fresh `summary.txt`, `BD.PASS` and optional
`IMPLEMENT.PASS` distinguish phases; a BD pass is not timing/board qualification.
Staged Verilog and HLS initialization data are added to the project, with data
also copied to the working directory for relative `$readmemh` paths.
`inputs.sha256` records exact staged bytes, wrapper and builder. The existing
[manifest checker](../../scripts/modular_rtl_manifest.py) runs with isolated host
Python and sanitized library environment before/after staging. It is a byte
snapshot, not tool attestation; stop concurrent source/HLS writers first.

## Platform contract

- Part `xck26-sfvc784-2LV-c`; PS automation **without board preset**. Like the
  existing shell, this relies on boot firmware for physical PS/DDR setup; it is
  not an independently bootable PS configuration or deployable image.
- PS `M_AXI_HPM0_FPD` → one 1:1 SmartConnect → wrapper `S_AXI`.
- Wrapper `M_AXI` → a separate 1:1 SmartConnect → PS `S_AXI_HPC0_FPD`.
- Wrapper explicitly annotates AXI4-Lite slave (32-bit address/data), AXI4
  master (32-bit address/data, one-bit IDs, single beat, one outstanding per
  direction), clock/reset associations and level-high IRQ. Builder asserts
  actual interface inference, inferred slave segment and master address space.
- PS `pl_clk0` (~96.968727 MHz) → two clock-wizard **PLLs**, ratios 11/8 then
  9/12, → nominal 100 MHz (actual metadata **99,998,999 Hz**, ~10 ppm low) for
  shell, both SmartConnects, reset controller and both PS AXI interface clocks.
  A single K26 integer PLL cannot achieve 33/32 (feedback multiplier limit 21).
  The legacy script's 100 MHz request actually generates a 1:1 PLL at 96.97 MHz;
  merely copying its request does not validate. Explicit legal divider overrides
  and truthful wrapper clock metadata avoid hiding that issue. Both references
  use `No_buffer`: no external IBUFs or independent input `create_clock`
  constraints are appropriate on these internal nets; clocks derive from PS.
  First PLL lock
  releases the second PLL's active-low reset; final lock drives `dcm_locked`.
  PS `pl_resetn0` drives `ext_reset_in`; source/sink `ACTIVE_LOW` polarity
  and derived `C_EXT_RESET_HIGH=0` are explicitly asserted after validation
  (both input polarity and derived parameter are read-only in Vivado 2026.1);
  auxiliary/debug resets tied inactive.
  SmartConnect uses interconnect reset; shell uses peripheral active-low reset.
- `irq` → eight-input concat → `pl_ps_irq0[0]`; bits 7:1 zero. No Linux IRQ
  driver/GIC operation has been qualified. Internal status/protocol/ticks outputs
  are intentionally unused; software has CSRs. No external PL pins are created.

## Addresses: absolute PS control versus local backend

PS control mapping is exactly **0xA0000000–0xA000FFFF (64 KiB)**. SmartConnect
does not imply address subtraction. The board wrapper separately checks AW and
AR high 16 bits for `0xA000`; only on a match does it forward the low 16 bits,
zero extended. All other inputs become `0xFFFFxxxx`, which the existing exact
backend decoder rejects with AXI DECERR, including a raw local-looking address
such as `0x00000100`. Merely preserving invalid input would incorrectly accept
that alias. Valid-window undefined/misaligned offsets retain backend DECERR.
AW/W independence, byte strobes and response/backpressure behavior are unchanged.
Examples: `0xA0000100` reads loader ID `0x4C445231`;
`0xA0010100`, `0x00000100`, `0xFFFFFFFF` must not alias loader/CSR registers.

The BD maps master DDR to **0x00000000–0x7FFFFFFF**. Independently, the shell's
memory adapter restricts actual transactions to **0x60000000–0x63FFFFFF**
(64 MiB, legacy reserved-userspace contract). DDR addresses stay **absolute**;
there is no memory translation. The build does not reserve Linux memory:
firmware/device-tree/OS ownership and cache/coherency handling remain deployment
prerequisites. AXI cache attributes remain those of the existing uncached adapter.

The default compiled sentinel accesses **0x1000** and is intentionally blocked
by this board memory window. The builder now also supports a separate image
with `--data-base 0x60000000`, retaining instruction entry zero in the loaded
program store. The [DDR-addressed simulation](modular_kv260_sentinel_README.md)
verifies that image and absolute host controls through the actual wrapper.
It does not prove real PS/DDR runtime. No board-run claim.

## Verification status

Verified **2026-10-17, Vivado 2026.1**, K26 part above:

| Gate | Actual result |
| --- | --- |
| Default bounded build | PASS: BD validated, output products generated, HDL wrapper added |
| AXI inference | `S_AXI` AXI4-Lite slave, 32/32; `M_AXI` AXI4 master, 32/32, ID1, burst length 1 |
| Inferred address objects | `/accelerator/S_AXI/reg0`, `/accelerator/M_AXI` |
| Address apertures | Control 0xA0000000/64K; DDR 0x00000000/2G, assertions passed |
| Control boundary XSim | PASS: 13 reads / 7 writes, real staged shell + HLS |
| Routed nets | 13,724 / 13,724 fully routed; zero routing errors |
| Routed WNS / WHS | **+3.512 ns / +0.013 ns** |
| Timing coverage | Zero no-clock, unconstrained internal endpoints, missing I/O delays or multiple-clock register checks |
| Clock ancestry | One PS primary `clk_pl_0`; both PLL clocks generated from it |
| DRC | **Zero findings**, zero errors; no black boxes |
| Resources | 7,694 CLB LUTs, 8,671 registers, 2 BRAM tiles, 0 DSP, 2 PLL, 0 bonded I/O |
| Bitstream / board access | **Neither performed** |

The final combined `-test-control -implement` execution completed synchronously
in approximately **225 seconds**, within its 900-second external bound. The
earlier default-only execution also passed within its bound. Evidence:
[summary](../../build/modular_kv260/summary.txt),
[final Vivado log](../../build/modular_kv260_verified.log),
[control simulation](../../build/modular_kv260/control_simulation.log),
[routed timing](../../build/modular_kv260/routed_timing.rpt),
[timing coverage](../../build/modular_kv260/routed_check_timing.rpt),
[DRC](../../build/modular_kv260/routed_drc.rpt),
[route status](../../build/modular_kv260/routed_route_status.rpt), and
[utilization](../../build/modular_kv260/routed_utilization.rpt).
These generated artifacts are local, ignored build outputs, not committed inputs.

### Remaining warnings and limits

- No final Vivado **ERROR** or **CRITICAL WARNING**. Nonfatal BD warnings say
  SmartConnect cannot automatically configure endpoints attached on both sides;
  this builder manually configures and checks the wrapper contracts instead.
- PS HPC AWUSER/ARUSER width warnings remain (PS width 1, memory fabric width 0).
  Inspected generated BD HDL explicitly ties PS `saxigp0_awuser/aruser` to zero.
  SmartConnect omits unused PS response IDs for this single-outstanding path;
  the wrapper's actual ID-aware AXI interface is inferred and connected. This
  is not a runtime/coherency or PS-memory-model simulation claim.
- Other nonfatal warnings concern unused IP/template ports, unused reset
  outputs, a SmartConnect-generated empty CDC waiver, the simulation compiler
  environment, intentionally omitted testbench master outputs, and module
  references in the exported BD Tcl. They are not suppressed or reclassified.
- PS-generated XDC rounds the reference period to **10.312 ns**, so routed
  reports display a derived clock near **100.005 MHz**, while BD metadata is
  **99.998999 MHz**. Both are nominal 100 MHz, not a precision-clock guarantee;
  timing uses the slightly faster, stricter PS-generated constraint. Input
  clocks are not overwritten with fictitious independent 100 MHz constraints.
- Control translation was tested at the physical wrapper boundary, **not**
  through a simulated ARM/SmartConnect system. DDR transactions, IRQ delivery,
  boot firmware, reserved memory/cache policy and board operation remain
  untested. A separately compiled 0x60000000 sentinel passes the wrapper-boundary
  memory simulation; the default 0x1000 image remains unsuitable for this window.