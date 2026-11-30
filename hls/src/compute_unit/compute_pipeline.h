// compute_pipeline.h - HLS-synthesizable top-level kernel
//
// Golden reference: models/systemc/src/compute_unit/compute_unit.{h,cpp}
// (ComputeUnit::executeWarp() and its executeALU/executeVector/executeMemOp/
// executeBranch/executeJoin helpers) + simt_controller for branch/join.
//
// Rewritten per docs/hls/interfaces.md SS2.5.3 (the on-chip-scheduler
// design) from T022's original per-invocation ap_ctrl_hs shape to a
// free-running, stream-dispatched one - see compute_pipeline.cpp's file
// header for exactly what changed and what was kept unchanged (per user
// direction: reuse as much of the already-tested T022 code as possible).
//
// Only the top-level function is declared here - executeALU/executeVector/
// executeMemOp/executeBranch/executeJoin/executeOneWarp are `static` in
// compute_pipeline.cpp, matching ComputeUnit's private-method encapsulation.

#ifndef RISCV_GPGPU_HLS_COMPUTE_PIPELINE_H
#define RISCV_GPGPU_HLS_COMPUTE_PIPELINE_H

#include <hls_stream.h>
#include "../common/hls_config.h"
#include "../common/hls_types.h"

namespace riscv_gpgpu_hls {

void compute_pipeline(
    cu_id_t          cu_id,

    hls::stream<warp_dispatch_t>& dispatch_in,

    hls::stream<instr_word_t>& program_in,        // axis - program words from
                                                   // programLoader (SS10.8), drained
                                                   // once into a private local array
                                                   // before any dispatch is processed.
                                                   // NOT an ap_memory array shared with
                                                   // programLoader: that shape synthesizes
                                                   // as a PIPO whose swap token only fires
                                                   // on the writer's ap_done, which never
                                                   // pulses for a free-running while(true)
                                                   // producer like programLoader - this
                                                   // permanently deadlocked ap_start for
                                                   // every compute_pipeline instance.
    uint32_t     program_len,                     // s_axilite, set once at launch

    reg_t regs[MAX_WARPS_PER_CU][MAX_THREADS_PER_WARP][NUM_REGS_PER_THREAD],
                                                   // ap_memory - must be a
                                                   // separately-named variable per
                                                   // DATAFLOW instance (declared as
                                                   // cu_regs_0..N in gpgpu_top.cpp)
                                                   // to prevent HLS from aliasing
                                                   // instances via a shared array.

    hls::stream<reg_seed_t>& reg_seed_in,         // axis - initial register values
                                                   // from programLoader; drained before
                                                   // the first dispatch arrives.

    hls::stream<mem_req_t>&  mem_req_out,         // axis, via MemArbiter now
    hls::stream<mem_resp_t>& mem_resp_in,         // axis, via MemArbiter now

    hls::stream<warp_status_t>& status_out,       // axis, to this CU's CuDispatchUnit

    // TEMPORARY DIAGNOSTIC (see barrier_arbiter.h's barrierCoreN comment):
    // 3 = dispatch_in.read() returned; 4 = about to call executeOneWarp
    // (resume_pc < program_len); 5 = status_out.write() returned; 10 = first
    // executeMemOp mem_req_out.write() returned (round 8, DDR round-trip
    // investigation); 11 = first executeMemOp mem_resp_in.read() returned.
    // Removed once the busy-forever investigation concludes.
    hls::stream<ap_uint<4> >& stage_debug_out
);

}  // namespace riscv_gpgpu_hls

#endif  // RISCV_GPGPU_HLS_COMPUTE_PIPELINE_H
