#include "multi_core_smoke_top.h"

using namespace riscv_gpgpu_hls::modular;

void modular_multi_core_tick(
    bool hard_reset,
    ap_uint<4> soft_reset,
    ap_uint<4> launch_valid,
    ap_uint<128> launch_pcs,
    ap_uint<16> launch_masks,
    ap_uint<4> config_valid,
    ap_uint<32> config_lane,
    ap_uint<20> config_register,
    ap_uint<128> config_data,
    ap_uint<4> instruction_valid,
    ap_uint<128> instruction,
    ap_uint<4> instruction_fault,
    bool memory_ready,
    bool response_valid,
    ResponseBits response,
    ap_uint<4> barrier_valid,
    ap_uint<128> barrier_id,
    ap_uint<4>& done,
    ap_uint<4>& fault,
    bool& memory_valid,
    RequestBits& memory_request,
    bool& response_ready,
    ap_uint<4>& fetch_valid,
    ap_uint<128>& fetch_address,
    ap_uint<512>& status,
    ap_uint<32>& barrier_generation,
    ap_uint<4>& barrier_arrivals,
    ap_uint<3>& rr_ptr) {
#pragma HLS INTERFACE ap_ctrl_hs port=return

    static VerifiedMultiCoreState state;
    VerifiedMultiCoreInputs in;
    in.hard_reset = hard_reset;
    in.soft_reset = soft_reset;
    in.launch_valid = launch_valid;
    in.launch_pcs = launch_pcs;
    in.launch_masks = launch_masks;
    in.config_valid = config_valid;
    for (unsigned cu = 0; cu < 4; ++cu) {
        in.config_lane.range(cu * 8 + 7, cu * 8) = config_lane.range(cu * 8 + 7, cu * 8);
        in.config_register.range(cu * 5 + 4, cu * 5) = config_register.range(cu * 5 + 4, cu * 5);
        in.config_data.range(cu * 32 + 31, cu * 32) = config_data.range(cu * 32 + 31, cu * 32);
    }
    in.instruction_valid = instruction_valid;
    in.instruction = instruction;
    in.instruction_fault = instruction_fault;
    in.memory_ready = memory_ready;
    in.response_valid = response_valid;
    in.response = response;
    in.barrier_valid = barrier_valid;
    in.barrier_id = barrier_id;

    const VerifiedMultiCoreOutputs out = verifiedMultiCoreTick(state, in);
    done = out.done;
    fault = out.fault;
    memory_valid = out.request_valid;
    memory_request = out.memory_request;
    response_ready = out.response_ready;
    fetch_valid = out.fetch_valid;
    fetch_address = out.fetch_address;
    status = out.status;
    barrier_generation = out.barrier_generation;
    barrier_arrivals = out.barrier_arrivals;
    rr_ptr = out.rr_ptr;
}
