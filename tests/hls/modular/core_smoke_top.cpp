#include "core_smoke_top.h"
using namespace riscv_gpgpu_hls::modular;
void modular_core_tick(ap_uint<256> control, bool instruction_valid,
    ap_uint<32> instruction, bool instruction_fault, bool memory_ready,
    bool response_valid, ResponseBits response, bool& fetch_valid,
    ap_uint<32>& fetch_address, bool& memory_valid, RequestBits& memory_request,
    bool& response_ready, ap_uint<128>& status, ap_uint<32>& register_data,
    ap_uint<32>& events, ap_uint<512>& snapshot) {
#pragma HLS INTERFACE ap_ctrl_hs port=return
    static CoreState<4> state;
    CoreState<4> next;
    CoreInputs<4> in;
    in.soft_reset = control[0]; in.start = control[1];
    in.config_valid = control[2]; in.snapshot_request = control[3];
    in.start_pc = control.range(63, 32); in.active_mask = control.range(95, 64);
    in.epoch = control.range(111, 96); in.cu = control.range(119, 112);
    in.warp = control.range(135, 120); in.config_lane = control.range(143, 136);
    in.config_register = control.range(148, 144); in.config_data = control.range(191, 160);
    in.snapshot_sequence = control.range(207, 192);
    in.instruction_valid = instruction_valid; in.instruction = instruction;
    in.instruction_fault = instruction_fault; in.memory_ready = memory_ready;
    in.response_valid = response_valid; in.response = response;
    const CoreOutputs out = coreTick(state, next, in);
    state = next;
    fetch_valid = out.fetch_valid; fetch_address = out.fetch_address;
    memory_valid = out.memory_valid; memory_request = out.memory_request;
    response_ready = out.response_ready; status = out.status;
    register_data = out.register_data; events = out.events; snapshot = out.snapshot;
}
