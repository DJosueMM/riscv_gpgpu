#ifndef RISCV_GPGPU_MODULAR_MULTI_CORE_SYSTEM_VERIFIED_H
#define RISCV_GPGPU_MODULAR_MULTI_CORE_SYSTEM_VERIFIED_H

#include "rv_core.h"
#include "response_router.h"

namespace riscv_gpgpu_hls {
namespace modular {

constexpr unsigned VERIFIED_MULTI_CUS = 4;

struct VerifiedMultiCoreState {
    CoreState<4> core[VERIFIED_MULTI_CUS];
    ResponseRouterState router;
    ap_uint<16> launch_epoch[VERIFIED_MULTI_CUS] = {};
    ap_uint<4> cu_active = 0;
    ap_uint<4> barrier_arrivals = 0;
    ap_uint<32> barrier_generation = 0;
    ap_uint<3> rr_ptr = 0;
    ap_uint<64> cycles = 0, requests = 0, responses = 0;
};

struct VerifiedMultiCoreInputs {
    bool hard_reset = false;
    ap_uint<VERIFIED_MULTI_CUS> soft_reset = 0;
    ap_uint<VERIFIED_MULTI_CUS> launch_valid = 0;
    ap_uint<VERIFIED_MULTI_CUS * 32> launch_pcs = 0;
    ap_uint<VERIFIED_MULTI_CUS * 4> launch_masks = 0;
    ap_uint<VERIFIED_MULTI_CUS> config_valid = 0;
    ap_uint<VERIFIED_MULTI_CUS * 8> config_lane = 0;
    ap_uint<VERIFIED_MULTI_CUS * 5> config_register = 0;
    ap_uint<VERIFIED_MULTI_CUS * 32> config_data = 0;
    ap_uint<VERIFIED_MULTI_CUS> instruction_valid = 0;
    ap_uint<VERIFIED_MULTI_CUS> instruction_fault = 0;
    ap_uint<VERIFIED_MULTI_CUS * 32> instruction = 0;
    bool memory_ready = false;
    bool response_valid = false;
    ResponseBits response = 0;
    ap_uint<VERIFIED_MULTI_CUS> barrier_valid = 0;
    ap_uint<VERIFIED_MULTI_CUS * 32> barrier_id = 0;
};

struct VerifiedMultiCoreOutputs {
    ap_uint<VERIFIED_MULTI_CUS> fetch_valid = 0;
    ap_uint<VERIFIED_MULTI_CUS * 32> fetch_address = 0;
    ap_uint<VERIFIED_MULTI_CUS> memory_valid = 0;
    bool request_valid = false;
    bool response_ready = false;
    RequestBits memory_request = 0;
    ap_uint<VERIFIED_MULTI_CUS * 160> memory_requests = 0;
    ap_uint<VERIFIED_MULTI_CUS> done = 0;
    ap_uint<VERIFIED_MULTI_CUS> fault = 0;
    ap_uint<VERIFIED_MULTI_CUS * 128> status = 0;
    ap_uint<VERIFIED_MULTI_CUS * 128> router_data = 0;
    ap_uint<VERIFIED_MULTI_CUS> router_valid = 0;
    ap_uint<32> barrier_generation = 0;
    ap_uint<4> barrier_arrivals = 0;
    ap_uint<3> rr_ptr = 0;
};

inline VerifiedMultiCoreOutputs verifiedMultiCoreTick(
    VerifiedMultiCoreState& state, const VerifiedMultiCoreInputs& in) {
#pragma HLS INLINE
    VerifiedMultiCoreOutputs out;
    if (in.hard_reset) {
        state = VerifiedMultiCoreState();
        out.barrier_generation = state.barrier_generation;
        out.rr_ptr = state.rr_ptr;
        return out;
    }
    state.cycles = state.cycles + 1;

    unsigned selected = VERIFIED_MULTI_CUS;
    for (unsigned offset = 0; offset < VERIFIED_MULTI_CUS; ++offset) {
#pragma HLS UNROLL
        unsigned pos = state.rr_ptr.to_uint() + offset;
        if (pos >= VERIFIED_MULTI_CUS) pos -= VERIFIED_MULTI_CUS;
        if (selected == VERIFIED_MULTI_CUS && state.core[pos].running &&
            state.core[pos].mem_stage.valid && state.core[pos].mem_stage.memory &&
            !state.core[pos].waiting_response)
            selected = pos;
    }

    ap_uint<VERIFIED_MULTI_CUS> ready_bus = 0;
    for (unsigned cu = 0; cu < VERIFIED_MULTI_CUS; ++cu) {
#pragma HLS UNROLL
        if (state.core[cu].running && state.core[cu].mem_stage.valid &&
            state.core[cu].mem_stage.memory && state.core[cu].waiting_response)
            ready_bus[cu] = 1;
    }

    ResponseRouterInputs router_in;
    router_in.input_valid = in.response_valid;
    router_in.input_data = in.response;
    router_in.ready_bus = ready_bus;
    ResponseRouterState router_next;
    ResponseRouterOutputs routed = responseRouterTick(state.router, router_next, router_in);
    state.router = router_next;
    out.response_ready = routed.input_ready;
    out.router_valid = routed.valid_bus;
    out.router_data = routed.data_bus;

    CoreInputs<4> ci[VERIFIED_MULTI_CUS];
    CoreOutputs committed[VERIFIED_MULTI_CUS];
    CoreState<4> next[VERIFIED_MULTI_CUS];
#pragma HLS ARRAY_PARTITION variable=ci complete dim=1
#pragma HLS ARRAY_PARTITION variable=committed complete dim=1
#pragma HLS ARRAY_PARTITION variable=next complete dim=1

    for (unsigned cu = 0; cu < VERIFIED_MULTI_CUS; ++cu) {
#pragma HLS UNROLL
        ci[cu].soft_reset = in.soft_reset[cu];
        ci[cu].start = in.launch_valid[cu];
        ci[cu].start_pc = in.launch_pcs.range(cu * 32 + 31, cu * 32);
        ci[cu].active_mask = in.launch_masks.range(cu * 4 + 3, cu * 4);
        ci[cu].cu = cu;
        ci[cu].warp = cu;
        ap_uint<16> next_epoch = state.launch_epoch[cu];
        if (in.launch_valid[cu] && !state.core[cu].running &&
            in.launch_masks.range(cu * 4 + 3, cu * 4) != 0 && next_epoch != 65535) {
            next_epoch = next_epoch + 1;
            state.launch_epoch[cu] = next_epoch;
            state.cu_active[cu] = 1;
        }
        if (in.soft_reset[cu] && !state.core[cu].running) {
            state.cu_active[cu] = 0;
            state.barrier_arrivals[cu] = 0;
        }
        ci[cu].epoch = next_epoch;
        ci[cu].config_valid = in.config_valid[cu];
        ci[cu].config_lane = in.config_lane.range(cu * 8 + 7, cu * 8);
        ci[cu].config_register = in.config_register.range(cu * 5 + 4, cu * 5);
        ci[cu].config_data = in.config_data.range(cu * 32 + 31, cu * 32);
        ci[cu].instruction_valid = in.instruction_valid[cu];
        ci[cu].instruction_fault = in.instruction_fault[cu];
        ci[cu].instruction = in.instruction.range(cu * 32 + 31, cu * 32);
        ci[cu].memory_ready = in.memory_ready && selected == cu;
        ci[cu].response_valid = routed.valid_bus[cu];
        ci[cu].response = routed.data_bus.range(cu * 128 + 127, cu * 128);
        committed[cu] = coreTick(state.core[cu], next[cu], ci[cu]);
        state.core[cu] = next[cu];
        out.fetch_valid[cu] = committed[cu].fetch_valid;
        out.fetch_address.range(cu * 32 + 31, cu * 32) = committed[cu].fetch_address;
        out.done[cu] = next[cu].halted;
        out.fault[cu] = !next[cu].running && next[cu].fault != CORE_OK;
        out.status.range(cu * 128 + 127, cu * 128) = coreStatus(next[cu]);
        if (cu == selected) {
            out.memory_valid[cu] = committed[cu].memory_valid;
            out.request_valid = committed[cu].memory_valid;
            out.memory_request = committed[cu].memory_request;
            out.memory_requests.range(cu * 160 + 159, cu * 160) = committed[cu].memory_request;
        }
        if (in.barrier_valid[cu] && in.barrier_id.range(cu * 32 + 31, cu * 32) == state.barrier_generation) {
            state.barrier_arrivals[cu] = 1;
        }
    }

    ap_uint<4> combined = state.cu_active & state.barrier_arrivals;
    if (state.cu_active != 0 && combined == state.cu_active) {
        state.barrier_generation = state.barrier_generation + 1;
        state.barrier_arrivals = 0;
    }

    if (selected < VERIFIED_MULTI_CUS && in.memory_ready) {
        state.rr_ptr = (selected == VERIFIED_MULTI_CUS - 1)
                     ? ap_uint<3>(0) : ap_uint<3>(selected + 1);
        state.requests = state.requests + 1;
    }
    if (in.response_valid && routed.input_ready) {
        state.responses = state.responses + 1;
    }

    out.barrier_generation = state.barrier_generation;
    out.barrier_arrivals = state.barrier_arrivals;
    out.rr_ptr = state.rr_ptr;
    return out;
}

} // namespace modular
} // namespace riscv_gpgpu_hls
#endif
