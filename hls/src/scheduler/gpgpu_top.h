// gpgpu_top.h - HLS-synthesizable top-level orchestration: the on-chip
// scheduler (schedulerCore) plus the real merged top-level "compute" IP
// (gpgpu_scheduler)
//
// Golden reference: GPGPUTop::simulationProcess()'s per-round structure
// (models/systemc/src/top/top.cpp) - "for cu_id in 0..NUM_CUS: dispatch one
// warp" each round, then check the barrier - ported here as schedulerCore(),
// driven by real on-chip state (cu_dispatch_unit.h's free functions +
// barrier_arbiter.h's free functions) instead of software.
//
// docs/hls/interfaces.md SS16.6: this file used to hold a GpgpuTop class
// (wrapping CuDispatchUnit/BarrierArbiter instances as members, reached via
// a persistent `top` object) plus schedulerStep()/schedulerLoop() operating
// on it. That shape failed real Vitis HLS DATAFLOW legality checking
// against gpgpu_scheduler in every one of 10 real csynth attempts
// (SS16.1-16.5). Redesigned around schedulerCore() below: ONE free-running
// process (matching compute_pipeline/mem_arbiter's already-proven shape
// exactly) that owns its own warp-slot and barrier state as genuinely
// local variables - nothing else in the program can reach them, by
// construction. CuDispatchUnit (now regs_/program_ only, cu_dispatch_unit.h)
// is still shared between schedulerCore (which calls loadProgram()) and
// compute_pipeline (which reads/writes regs_/program_ through its own
// ports) - that specific sharing pattern was never flagged in any attempt
// and is unchanged here.

#ifndef RISCV_GPGPU_HLS_GPGPU_TOP_H
#define RISCV_GPGPU_HLS_GPGPU_TOP_H

#include <hls_stream.h>
#include "../common/hls_config.h"
#include "../common/hls_types.h"
#include "cu_dispatch_unit.h"
#include "barrier_arbiter.h"
#include "mem_arbiter.h"
#include "../compute_unit/compute_pipeline.h"

namespace riscv_gpgpu_hls {

// The on-chip scheduler, one free-running instance per CU (docs/hls/
// interfaces.md SS16.37 - NUM_CUS>1 support), called once per CU from
// gpgpu_scheduler's DATAFLOW region exactly like compute_pipeline/
// mem_arbiter are. Real gap found while first building this (pre-redesign,
// still true here): a slot can only ever be "dispatched, awaiting result"
// implicitly - nextReadySlot() would return the same slot twice if asked
// again before its result comes back, so this tracks one `busy_cu` flag
// itself (SS10.7's decoupling: that bookkeeping belongs at this
// orchestration layer, not inside the slot-bookkeeping free functions).
//
// `cu_id` identifies which CU this instance is - no longer hardcoded
// (SS16.37), each of the NUM_CUS real call sites in gpgpu_scheduler passes
// its own. `slots` is NOT a parameter - declared inside this function's
// own body, matching compute_pipeline's own RegFile/DivergenceStack shape
// exactly. (No longer takes a `CuDispatchUnit&` - it was never actually
// read/written here; passing it anyway was an unnecessary extra reference
// to the same program_/regs_ storage compute_pipeline binds, later found
// to matter once program_'s sharing was root-caused, see programLoader's
// parameter comment below.)
//
// SS16.37: `busy`/`done`/`fault` moved OUT to barrierCore
// (barrier_arbiter.h) - they were never really per-CU concepts (a kernel
// is "done" only once every CU's warps are, not just this one's), so
// duplicating them here for NUM_CUS>1 would be wrong the same way
// duplicating BarrierState itself would be. This CU's own completion
// events are still generated here (from status_in) but forwarded to
// barrierCore via `barrier_events_out`, and this CU learns "release my
// stalled slots" / "whole kernel done, go idle" via `barrier_signal_in` -
// see barrierCore's own header comment for the full design.
//
// `start` is `bool&`, not `bool` (SS16.6, found while testing this on its
// own std::thread): a plain by-value bool can never change for the life
// of one call, so once the kernel completes the loop immediately re-enters
// IDLE, sees the same fixed `start==true`, and relaunches forever - a
// permanently hot-spinning thread, confirmed to deterministically crash
// the whole test binary (SIGSEGV, 10/10 runs) once static destructors run
// at process exit while it's still actively touching its captured static
// objects. A reference lets a caller clear `start` once `busy` (now
// barrierCore's) is observed - matching the real host-clears-start-once-
// device-is-busy protocol (docs/hls/interfaces.md SS2.5.6) more faithfully
// than a fixed value ever could. gpgpu_scheduler's own `start` stays a
// plain `bool` parameter (its real, s_axilite-mapped hardware port shape,
// unaffected - schedulerCore is never itself `set_top`, only called from
// within gpgpu_scheduler, so this is purely an internal-helper signature
// choice).
// Loads program words from DRAM and seeds all CU register files via per-CU
// reg_seed streams, then signals each schedulerCore once its CU is ready.
// Owning initial_regs_ptr0/1 here (not in compute_pipeline) means exactly ONE
// DATAFLOW process accesses each AXI port regardless of NUM_CUS, fixing the
// multi-process port sharing that caused HLS to merge compute_pipeline instances.
inline void programLoader(
    instr_word_t* program_ptr,
    reg_t*        initial_regs_ptr0,
    reg_t*        initial_regs_ptr1,
    uint32_t      program_len,
    warp_id_t     total_warps,
    warp_id_t     warp_id_offset,
    bool&         start,
    // Explicit, uniquely-named per-CU stream channels (NOT a shared
    // ap_memory array, and NOT a CuDispatchUnit[NUM_CUS] array-of-objects
    // either). History: a plain array (or array-of-objects) indexed by a
    // loop variable made every element look like the same storage to
    // HLS's pre-UNROLL DATAFLOW aliasing analysis (WARNING 214-475,
    // "Merging processes 'compute_pipeline' x4 due to reads on
    // 'cu_program_s'") - fixed by switching to named per-CU arrays
    // (cu_program_0..3). That fix compiled clean but a SECOND, deeper bug
    // remained: a plain array shared between two DATAFLOW processes
    // synthesizes as a PIPO ping-pong buffer, and Vitis HLS only fires the
    // PIPO's swap token when the WRITER's ap_done pulses - which requires
    // the writer function to actually return. programLoader never returns
    // (while(true), by design), so that token never fired and every
    // compute_pipeline instance's ap_start was permanently gated low -
    // confirmed directly in the generated RTL (cu_program_0_t_empty_n
    // never asserted). Streams don't have this problem: two free-running
    // DATAFLOW processes already exchange data this way via reg_seed_t/
    // loaded_out below with no such deadlock. compute_pipeline now drains
    // its stream once into its own private local array (see
    // compute_pipeline.cpp) instead of reading program[] as a shared port.
    hls::stream<instr_word_t>& program_stream_0
#if RISCV_GPGPU_NUM_CUS >= 2
  , hls::stream<instr_word_t>& program_stream_1
#endif
#if RISCV_GPGPU_NUM_CUS >= 3
  , hls::stream<instr_word_t>& program_stream_2
#endif
#if RISCV_GPGPU_NUM_CUS >= 4
  , hls::stream<instr_word_t>& program_stream_3
#endif
  ,
    hls::stream<reg_seed_t> (&seed_out)[NUM_CUS],
    hls::stream<bool>       (&loaded_out)[NUM_CUS],
    // TEMPORARY DIAGNOSTIC (see barrier_arbiter.h's barrierCoreN comment):
    // 1 = Phase 1 (program word load) complete; 2 = CU0 fully seeded
    // (loaded_out[0] just written); bit31 set = seed-loop progress update
    // ([3:0]=seed_c, [7:4]=seed_slot, [19:8]=seed_i), written BEFORE the
    // per-iteration m_axi read so a frozen read is visible externally as
    // the exact (seed_c, seed_slot, seed_i) it froze at. Removed once the
    // busy-forever investigation concludes.
    hls::stream<ap_uint<32> >& phase_debug_out
) {
    bool     loaded    = false;
    uint32_t load_idx  = 0;
    bool     regs_done = false;
    uint8_t  seed_c    = 0;
    uint8_t  seed_slot = 0;
    uint32_t seed_i    = 0;

    while (true) {
#pragma HLS PIPELINE off

        if (!start) {
            loaded    = false;
            load_idx  = 0;
            regs_done = false;
            seed_c    = 0;
            seed_slot = 0;
            seed_i    = 0;
            continue;
        }

        if (!loaded) {
            // Phase 1: broadcast program words to all CUs.
            // Explicit per-CU statements (no loop, no shared array) - see
            // this function's parameter list comment for why.
            if (load_idx < MAX_PROGRAM_LEN) {
                if (load_idx < program_len) {
                    instr_word_t instr = program_ptr[load_idx];
                    program_stream_0.write(instr);
#if RISCV_GPGPU_NUM_CUS >= 2
                    program_stream_1.write(instr);
#endif
#if RISCV_GPGPU_NUM_CUS >= 3
                    program_stream_2.write(instr);
#endif
#if RISCV_GPGPU_NUM_CUS >= 4
                    program_stream_3.write(instr);
#endif
                }
                ++load_idx;
            } else {
                loaded = true;
                phase_debug_out.write(ap_uint<32>(1));
            }
        } else if (!regs_done) {
            // Phase 2: seed register files one word per iteration.
            // Iterates (seed_c, seed_slot, seed_i) in order; sends loaded_out[c]
            // immediately after the last word for CU c, so schedulerCore[c] can
            // start dispatching while later CUs are still being seeded.
            if (seed_c < NUM_CUS) {
                ap_uint<32> progress = 0;
                progress[31]    = 1;
                progress(3, 0)  = ap_uint<4>(seed_c);
                progress(7, 4)  = ap_uint<4>(seed_slot);
                progress(19, 8) = ap_uint<12>(seed_i);
                phase_debug_out.write(progress);

                warp_id_t local_w  = warp_id_t(seed_c) + warp_id_t(seed_slot) * warp_id_t(NUM_CUS);
                if (local_w < total_warps) {
                    warp_id_t global_w = warp_id_offset + local_w;
                    uint64_t  base     = uint64_t(global_w) * MAX_THREADS_PER_WARP * NUM_REGS_PER_THREAD;
                    reg_t*    ptr      = ((global_w & 1) == 0) ? initial_regs_ptr0 : initial_regs_ptr1;
                    reg_seed_t s;
                    s.slot_id = slot_id_t(seed_slot);
                    s.flat_i  = ap_uint<10>(seed_i);
                    s.value   = ptr[base + seed_i];
                    seed_out[seed_c].write(s);
                }
                // Advance state.
                ++seed_i;
                if (seed_i >= uint32_t(MAX_THREADS_PER_WARP * NUM_REGS_PER_THREAD)) {
                    seed_i = 0;
                    ++seed_slot;
                    if (seed_slot >= uint8_t(MAX_WARPS_PER_CU)) {
                        seed_slot = 0;
                        // All slots for this CU seeded — unblock its schedulerCore.
                        loaded_out[seed_c].write(true);
                        if (seed_c == 0) phase_debug_out.write(ap_uint<32>(2));
                        ++seed_c;
                    }
                }
            } else {
                regs_done = true;
                seed_c = 0; seed_slot = 0; seed_i = 0;
            }
        }
        // else: fully loaded until start goes low again
    }
}

#if RISCV_GPGPU_NUM_CUS >= 13
// Hierarchical variant: loads program into two equal-size cluster arrays.
inline void programLoaderHier(
    instr_word_t* program_ptr,
    uint32_t      program_len,
    bool&         start,
    CuDispatchUnit (&cu_a)[CLUSTER_SIZE],
    CuDispatchUnit (&cu_b)[CLUSTER_SIZE]
) {
    bool     loaded   = false;
    uint32_t load_idx = 0;

    while (true) {
#pragma HLS PIPELINE off

        if (!start) {
            loaded   = false;
            load_idx = 0;
            continue;
        }

        if (!loaded) {
            if (load_idx < MAX_PROGRAM_LEN) {
                if (load_idx < program_len) {
                    instr_word_t instr = program_ptr[load_idx];
LOAD_WORDS_HIER:
                    for (int c = 0; c < CLUSTER_SIZE; ++c) {
#pragma HLS UNROLL
                        cu_a[c].programArray()[load_idx] = instr;
                        cu_b[c].programArray()[load_idx] = instr;
                    }
                }
                ++load_idx;
            } else {
                loaded = true;
            }
        }
    }
}
#endif  // RISCV_GPGPU_NUM_CUS >= 13
inline void schedulerCore(
    cu_id_t         cu_id,
    uint32_t        program_len,
    warp_id_t       total_warps,
    bool&           start,
    hls::stream<warp_dispatch_t>& dispatch_out,
    hls::stream<warp_status_t>&   status_in,
    hls::stream<WarpStatusCode>&   barrier_events_out,
    hls::stream<barrier_signal_t>& barrier_signal_in,
    warp_id_t       warp_id_offset,
    hls::stream<bool>& loaded_in,  // from programLoader: consumed once per kernel launch
    // TEMPORARY DIAGNOSTIC (see barrier_arbiter.h's barrierCoreN comment):
    // 1 = read loaded_in/launchSlots called; 2 = dispatch_out.write()
    // returned; 6 = status_in.read() returned; 7 = barrier_events_out.write()
    // returned. Removed once the busy-forever investigation concludes.
    hls::stream<ap_uint<4> >& stage_debug_out
) {
    WarpSlot      slots[MAX_WARPS_PER_CU];
    bool          busy_cu_scheduler = false;   // this CU's own IDLE/RUNNING
    bool          busy_cu           = false;   // waiting for a dispatched warp's result

    while (true) {
#pragma HLS PIPELINE off
        if (!busy_cu_scheduler) {
            // IDLE. Same open synthesis-semantics caveat T024's other
            // scalar-port pragmas already carry (SS8): a free-running
            // kernel reading a scalar s_axilite port on every iteration is
            // provisional until checked against real vitis_hls, not
            // assumed correct here.
            if (!start) continue;
            // Matches barrierCore's own barrierLaunchFault() decision
            // exactly (SS16.37's header comment) - a pure, stateless
            // function of total_warps every CU independently recomputes
            // the same way, so a faulted launch never causes this CU to
            // dispatch warps barrierCore itself refused to accept.
            if (total_warps > warp_id_t(NUM_CUS * MAX_WARPS_PER_CU)) continue;
            // Wait until programLoader has seeded all register files for this CU
            // and written the loaded_in token. Guarantees reg_seed_in is fully
            // drained in compute_pipeline before the first dispatch arrives.
            if (loaded_in.empty()) continue;
            loaded_in.read();

            launchSlots(slots, cu_id, total_warps, warp_id_offset);
            busy_cu = false;

            busy_cu_scheduler = true;
            stage_debug_out.write(ap_uint<4>(1));
        } else {
            // RUNNING: one scheduling round per pass.
            if (!busy_cu) {
                slot_id_t slot = nextReadySlot(slots);
                if (slot != INVALID_SLOT) {
                    dispatch_out.write(buildDispatch(slots, slot));
                    busy_cu = true;
                    stage_debug_out.write(ap_uint<4>(2));
                }
            }
            if (!status_in.empty()) {
                warp_status_t st = status_in.read();
                stage_debug_out.write(ap_uint<4>(6));
                recordResult(slots, st.slot_id, st);
                barrier_events_out.write(st.code);
                stage_debug_out.write(ap_uint<4>(7));
                busy_cu = false;
            }

            if (!barrier_signal_in.empty()) {
                barrier_signal_t sig = barrier_signal_in.read();
                if (sig.release)     releaseBarrierSlots(slots);
                if (sig.kernel_done) busy_cu_scheduler = false;
            }
        }
    }
}

// The one real top-level "compute" IP (SS15/SS16.6): schedulerCore +
// compute_pipeline + mem_arbiter, merged into a single DATAFLOW region -
// all three are now the same shape (one free-running process, own local
// state, streams for everything crossing a process boundary).
//
// Declared here, DEFINED in gpgpu_top.cpp (not `inline` in this header,
// unlike schedulerCore above) - an `inline` header-only function is only
// emitted if something ODR-uses it, and nothing does (this IS the top -
// nothing calls it). `set_top` needs a real, always-emitted symbol, same
// reason compute_pipeline/memory_pipeline have always been declared in a
// .h and defined in a .cpp rather than header-only.
//
// ── T076 Multi-device support via warp_id_offset ─────────────────────────────
// `gpgpu_scheduler` is a SINGLE-DEVICE HLS IP. It orchestrates up to
// NUM_CUS compute units within one FPGA device (KV260 target). The
// `warp_id_offset` s_axilite parameter enables host-side multi-device
// composition: device d is configured with warp_id_offset = sum of warps
// assigned to devices 0..d-1, so global warp IDs are non-overlapping
// across devices. `total_warps` is device-local (warps assigned to THIS
// device only). See hls/src/system_top/system_top.h for SystemTopHLS,
// the C++ coordinator that implements the warp split algorithm and
// mirrors models/systemc/src/system_top/system_top.h API.
//
// `initial_regs_ptr` is still global-warp-id-indexed (SS16): the host
// allocates a single buffer covering all global warps; each device reads
// only its own subset (identified by warp_id including offset).
// See docs/hls/interfaces.md §17.1 for the complete scope contract.
// ─────────────────────────────────────────────────────────────────────────────
// NOTE (CSR AXI-Lite write-decode workaround - see
// /memories/session/bit3_swap_experiment.md and
// /memories/repo/csr_status_notes.md for the full investigation):
//
// A confirmed hardware defect (root cause is downstream of this HLS source -
// the generated `control_s_axi` RTL is textually correct; most likely the
// `smartconnect_control` interconnect's data-width adaptation between the PS
// AXI master and this 32-bit AXI-Lite slave) silently DISCARDS any register
// write whose byte offset is NOT a multiple of 16 (equivalently: any offset
// with AWADDR[3] or AWADDR[2] set). Vitis HLS normally packs s_axilite
// scalars at a tight 8-byte stride (0x10, 0x18, 0x20, 0x28, ...), so exactly
// half of them would silently fail to latch on real hardware.
//
// Workaround: `_reserved0.._reserved3` are UNUSED dummy scalars interleaved
// between the 4 real registers below, forcing each real register onto its
// own mod-16 offset (0x10, 0x20, 0x30, 0x40) while the dummies absorb the
// broken in-between offsets (0x18, 0x28, 0x38, 0x48) where nothing is ever
// read or written. Do not remove these without re-verifying the CSR bug is
// actually fixed upstream (Vitis HLS erratum / interconnect fix).
//
// SAME defect, SEPARATE auto-generated `control_r` bundle (the s_axilite
// base-address registers Vitis creates automatically for the 3 `offset=slave`
// m_axi pointers below, since none of them originally had an explicit
// s_axilite pragma). Confirmed on real hardware (2026-09-04): with no
// padding, Vitis packs each 64-bit pointer's {DATA_0, DATA_1, CTRL} at a
// tight 12-byte stride (program_ptr @0x10/0x14/0x18, initial_regs_ptr0
// @0x1c/0x20/0x24, initial_regs_ptr1 @0x28/0x2c/0x30) - landing
// initial_regs_ptr0/1's DATA_0 (the actually-meaningful low word of each
// pointer) on offsets 0x1c/0x28, both non-mod-16, so both silently fail to
// latch and stay stuck at 0. program_ptr's own DATA_0 happens to already
// sit at 0x10 (mod-16) and is unaffected.
//
// Tried interleaving `_reserved_ptrN` dummy scalars first (the same trick
// used for the `control` bundle above) - did NOT work here. A dummy scalar
// explicitly bundled into `control_r` alongside pointers also gets an
// auto CTRL companion register in this bundle (8 bytes: DATA_0+CTRL, not
// 4), while a pointer block is 12 bytes (DATA_0+DATA_1+CTRL); 12 and 8
// share no combination that sums to a multiple of 16, so no number of
// interleaved dummies can bridge a pointer block to the next mod-16
// boundary. (Also: giving the dummy an explicit `bundle=control_r` while
// the pointers only had an IMPLICIT bundle assignment doesn't even merge
// them into one bundle - Vitis silently creates a second bundle
// `control_r_r` instead, leaving the real pointers at their original,
// unpadded, broken offsets.)
//
// ACTUAL FIX: give each pointer an explicit `s_axilite ... offset=` pragma,
// pinning program_ptr/initial_regs_ptr0/initial_regs_ptr1's own DATA_0 at
// 0x10/0x20/0x30 directly - bypassing the tool's automatic sequential
// packing entirely instead of fighting its block-size arithmetic.
void gpgpu_scheduler(
    instr_word_t* program_ptr,

    reg_t* initial_regs_ptr0,
    reg_t* initial_regs_ptr1,

    warp_id_t     total_warps,
    uint32_t      _reserved0,
    uint32_t      program_len,
    uint32_t      _reserved1,
    bool          start,
    uint32_t      _reserved2,
    warp_id_t     warp_id_offset,
    uint32_t      _reserved3,
    hls::stream<scheduler_status_t>& status_out,
    hls::stream<mem_req_t>&  mem_req_out,
    hls::stream<mem_resp_t>& mem_resp_in
);

}  // namespace riscv_gpgpu_hls

#endif  // RISCV_GPGPU_HLS_GPGPU_TOP_H
