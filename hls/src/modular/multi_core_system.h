#ifndef RISCV_GPGPU_MODULAR_MULTI_CORE_SYSTEM_H
#define RISCV_GPGPU_MODULAR_MULTI_CORE_SYSTEM_H
#include "rv_core.h"
#include "response_router.h"

namespace riscv_gpgpu_hls {
namespace modular {

constexpr unsigned MULTI_CORE_CUS = 4;
constexpr unsigned MULTI_CORE_LANES = 4;

template<unsigned CUS = MULTI_CORE_CUS>
struct MultiCoreSystemState {
    static_assert(CUS == 4, "HLS-051 first slice requires exactly 4 CUs");
    CoreState<MULTI_CORE_LANES> cores[CUS];
    ResponseRouterState router;
    ap_uint<16> launch_epoch[CUS] = {};
    ap_uint<4> cu_active = 0;
    ap_uint<4> barrier_arrivals = 0;
    ap_uint<32> barrier_generation = 0;
    ap_uint<32> barrier_id[CUS] = {};
    ap_uint<3> rr_ptr = 0;
    ap_uint<64> rr_served[CUS] = {};
};

template<unsigned CUS = MULTI_CORE_CUS>
struct MultiCoreSystemInputs {
    bool hard_reset = false;
    ap_uint<CUS> launch_valid = 0;
    ap_uint<CUS * 32> launch_pcs = 0;
    ap_uint<CUS * 4> launch_masks = 0;
    ap_uint<CUS> config_valid = 0;
    ap_uint<CUS * 8> config_lane = 0;
    ap_uint<CUS * 5> config_register = 0;
    ap_uint<CUS * 32> config_data = 0;
    ap_uint<CUS> instruction_valid = 0;
    ap_uint<CUS> instruction_fault = 0;
    ap_uint<CUS * 32> instruction = 0;
    bool memory_ready = false;
    bool response_valid = false;
    ResponseBits response = 0;
    ap_uint<CUS> barrier_valid = 0;
    ap_uint<CUS * 32> barrier_id = 0;
    bool csr_valid = false, csr_write = false;
    ap_uint<8> csr_cu = 0;
    ap_uint<32> csr_address = 0, csr_data = 0;
};

template<unsigned CUS = MULTI_CORE_CUS>
struct MultiCoreSystemOutputs {
    ap_uint<CUS> fetch_valid = 0;
    ap_uint<CUS * 32> fetch_address = 0;
    ap_uint<CUS> memory_valid = 0;
    RequestBits memory_request = 0;
    ap_uint<CUS> response_ready = 0;
    ap_uint<CUS * 128> status = 0;
    ap_uint<CUS * 64> retired = 0;
    ap_uint<CUS> done = 0;
    ap_uint<CUS> fault = 0;
    ap_uint<CUS> irq = 0;
    ap_uint<35> csr_response = 0;
    ap_uint<CUS * 128> router_data = 0;
    ap_uint<CUS> router_valid = 0;
    ap_uint<32> barrier_generation = 0;
    ap_uint<4> barrier_arrivals = 0;
    ap_uint<3> rr_ptr = 0;
};

// Native bounded 4-CU composition.  One request is selected by a stateful
// round-robin pointer; exactly the selected CoreState sees memory_ready.
// Responses are admitted to the existing exact-CU router and then delivered
// only to the matching core.  No streams, wait loops, modulo, or warp scheduler.
template<unsigned CUS = MULTI_CORE_CUS>
inline MultiCoreSystemOutputs<CUS> multiCoreSystemTick(
    MultiCoreSystemState<CUS>& state, const MultiCoreSystemInputs<CUS>& in) {
#pragma HLS INLINE
    static_assert(CUS == 4, "HLS-051 first slice requires exactly 4 CUs");
    MultiCoreSystemOutputs<CUS> out;
    if (in.hard_reset) {
        state = MultiCoreSystemState<CUS>();
        out.barrier_generation = state.barrier_generation;
        out.rr_ptr = state.rr_ptr;
        return out;
    }

    CoreInputs<MULTI_CORE_LANES> core_in[CUS];
    CoreOutputs core_out[CUS];
    CoreState<MULTI_CORE_LANES> next[CUS];

    for (unsigned cu = 0; cu < CUS; ++cu) {
#pragma HLS UNROLL
        core_in[cu].cu = cu;
        core_in[cu].start = in.launch_valid[cu];
        core_in[cu].start_pc = in.launch_pcs.range(cu * 32 + 31, cu * 32);
        core_in[cu].active_mask = in.launch_masks.range(cu * 4 + 3, cu * 4);
        core_in[cu].config_valid = in.config_valid[cu];
        core_in[cu].config_lane = in.config_lane.range(cu * 8 + 7, cu * 8);
        core_in[cu].config_register = in.config_register.range(cu * 5 + 4, cu * 5);
        core_in[cu].config_data = in.config_data.range(cu * 32 + 31, cu * 32);
        core_in[cu].instruction_valid = in.instruction_valid[cu];
        core_in[cu].instruction_fault = in.instruction_fault[cu];
        core_in[cu].instruction = in.instruction.range(cu * 32 + 31, cu * 32);
        core_in[cu].epoch = state.launch_epoch[cu];
        if (in.launch_valid[cu]) {
            if (state.launch_epoch[cu] != 65535)
                state.launch_epoch[cu] = state.launch_epoch[cu] + 1;
        }
        core_in[cu].memory_ready = false;
        core_in[cu].response_valid = false;
    }

    // Round-robin request selection.  Fixed scan with no modulo/truncated CU tag.
    unsigned selected = CUS;
    for (unsigned offset = 0; offset < CUS; ++offset) {
#pragma HLS UNROLL
        unsigned pos = state.rr_ptr.to_uint() + offset;
        if (pos >= CUS) pos -= CUS;
        if (selected == CUS) {
            CoreOutputs tmp = coreTick(state.cores[pos], next[pos], core_in[pos]);
            core_out[pos] = tmp;
            if (tmp.memory_valid) selected = pos;
        }
    }
    for (unsigned cu = 0; cu < CUS; ++cu) {
#pragma HLS UNROLL
        if (unsigned(cu) != selected) core_out[cu] = coreTick(state.cores[cu], next[cu], core_in[cu]);
    }
    if (selected < CUS) {
        core_in[selected].memory_ready = in.memory_ready;
        core_out[selected] = coreTick(state.cores[selected], next[selected], core_in[selected]);
        if (in.memory_ready) {
            state.rr_ptr = (selected == CUS - 1) ? ap_uint<3>(0) : ap_uint<3>(selected + 1);
            state.rr_served[selected] = state.rr_served[selected] + 1;
        }
    }

    ap_uint<CUS> ready_bus = 0;
    ap_uint<CUS * 128> data_bus = 0;
    for (unsigned cu = 0; cu < CUS; ++cu) {
#pragma HLS UNROLL
        if (core_out[cu].response_ready) ready_bus[cu] = 1;
    }

    ResponseRouterInputs router_in;
    router_in.input_valid = in.response_valid;
    router_in.input_data = in.response;
    router_in.ready_bus = ready_bus;
    ResponseRouterState router_next;
    const ResponseRouterOutputs router_out = responseRouterTick(state.router, router_next, router_in);
    state.router = router_next;
    out.router_valid = router_out.valid_bus;
    out.router_data = router_out.data_bus;

    // Feed routed responses to cores on a second bounded composition pass.
    for (unsigned cu = 0; cu < CUS; ++cu) {
#pragma HLS UNROLL
        core_in[cu].response_valid = router_out.valid_bus[cu];
        core_in[cu].response = router_out.data_bus.range(cu * 128 + 127, cu * 128);
        // Preserve memory_ready only for the selected request.
        core_in[cu].memory_ready = (cu == selected) ? in.memory_ready : false;
        core_out[cu] = coreTick(state.cores[cu], next[cu], core_in[cu]);
        state.cores[cu] = next[cu];
        out.status.range(cu * 128 + 127, cu * 128) = coreStatus(next[cu]);
        out.retired.range(cu * 64 + 63, cu * 64) = next[cu].retired;
        out.done[cu] = next[cu].halted;
        out.fault[cu] = next[cu].running == false && next[cu].fault != CORE_OK;
        out.fetch_valid[cu] = core_out[cu].fetch_valid;
        out.fetch_address.range(cu * 32 + 31, cu * 32) = core_out[cu].fetch_address;
        out.memory_valid[cu] = core_out[cu].memory_valid;
        out.response_ready[cu] = core_out[cu].response_ready;
        if (cu == selected) out.memory_request = core_out[cu].memory_request;
    }

    // Per-CU launch and independent launch mask state.
    for (unsigned cu = 0; cu < CUS; ++cu) {
#pragma HLS UNROLL
        if (in.launch_valid[cu]) {
            state.cu_active[cu] = 1;
        }
    }

    // First-slice barrier: exact generation+CU arrivals, release only once
    // every currently active CU has arrived.  No global modulo or warp scheduler.
    bool released = false;
    for (unsigned cu = 0; cu < CUS; ++cu) {
#pragma HLS UNROLL
        if (in.barrier_valid[cu]) {
            const ap_uint<32> gen = state.barrier_generation;
            if (in.barrier_id.range(cu * 32 + 31, cu * 32) == gen)
                state.barrier_arrivals[cu] = 1;
        }
    }
    ap_uint<4> combined = state.cu_active & state.barrier_arrivals;
    if (state.cu_active != 0 && combined == state.cu_active) {
        state.barrier_generation = state.barrier_generation + 1;
        state.barrier_arrivals = 0;
        released = true;
    }

    out.irq = out.done;
    out.barrier_generation = state.barrier_generation;
    out.barrier_arrivals = state.barrier_arrivals;
    out.rr_ptr = state.rr_ptr;

    unsigned csr_cu = in.csr_cu.to_uint();
    if (csr_cu >= CUS) csr_cu = 0;
    ap_uint<32> csr_data = 0;
    if (in.csr_valid) {
        if (in.csr_address == 0) csr_data = coreStatus(state.cores[csr_cu]).range(31, 0);
        else if (in.csr_address == 4) csr_data = state.cores[csr_cu].pc;
        else if (in.csr_address == 8) csr_data = state.cores[csr_cu].retired.range(31, 0);
        else if (in.csr_address == 12) csr_data = state.cores[csr_cu].retired.range(63, 32);
        else if (in.csr_address == 16) csr_data = state.cores[csr_cu].halted;
        else if (in.csr_address == 20) csr_data = state.barrier_generation;
    }
    out.csr_response.range(33, 32) = in.csr_valid ? ap_uint<2>(1) : ap_uint<2>(0);
    out.csr_response[34] = in.csr_valid;
    out.csr_response.range(31, 0) = csr_data;
    return out;
}
} // namespace modular
} // namespace riscv_gpgpu_hls
#endif
