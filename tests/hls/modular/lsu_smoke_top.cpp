#include "lsu_smoke_top.h"
#include "modular/lsu.h"
using namespace riscv_gpgpu_hls::modular;
// Verification adapter: one bounded logical transition per ap_ctrl_hs call.
// Output references here are transaction outputs, NOT an implemented CSR bus.
void modular_lsu_tick(bool soft_reset, bool enable, bool command_valid,
    RequestBits command, bool memory_ready, bool response_valid,
    ResponseBits response, bool completion_ready, bool snapshot_request,
    ap_uint<16> snapshot_sequence, bool& command_ready, bool& memory_valid,
    RequestBits& memory_request, bool& response_ready, bool& completion_valid,
    ResponseBits& completion, bool& reset_ack, bool& reset_rejected,
    bool& snapshot_ack, ap_uint<16>& snapshot_sequence_out,
    ap_uint<512>& snapshot, ap_uint<64>& status) {
#pragma HLS INTERFACE ap_ctrl_hs port=return
    static LsuState state;
    LsuState next;
    LsuInputs in;
    in.soft_reset = soft_reset; in.enable = enable;
    in.command_valid = command_valid; in.command = command;
    in.memory_ready = memory_ready; in.response_valid = response_valid;
    in.response = response; in.completion_ready = completion_ready;
    in.snapshot_request = snapshot_request; in.snapshot_sequence = snapshot_sequence;
    const LsuOutputs out = lsuTick(state, next, in);
    state = next;
    command_ready = out.command_ready; memory_valid = out.memory_valid;
    memory_request = out.memory_request; response_ready = out.response_ready;
    completion_valid = out.completion_valid; completion = out.completion;
    reset_ack = out.reset_ack; reset_rejected = out.reset_rejected;
    snapshot_ack = out.snapshot_ack; snapshot_sequence_out = out.snapshot_sequence;
    snapshot = out.snapshot; status = out.status;
}