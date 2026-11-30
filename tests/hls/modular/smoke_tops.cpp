#include "smoke_tops.h"
#include "modular/ready_valid.h"
using namespace riscv_gpgpu_hls::modular;

void modular_stage_tick(bool reset, bool enable, bool input_valid,
    ap_uint<64> input_data, bool output_ready, ap_uint<1>& input_ready,
    bool& output_valid, ap_uint<64>& output_data, ap_uint<32>& accepted,
    ap_uint<32>& delivered, ap_uint<32>& blocked) {
#pragma HLS INTERFACE ap_ctrl_hs port=return
    static ChannelState<64> state;
    ChannelState<64> next;
    const auto result = elasticTick(state, next, reset, enable, input_valid,
                                    input_data, output_ready);
    state = next;
    input_ready = result.ready;
    output_valid = result.valid;
    output_data = result.data;
    accepted = next.accepted;
    delivered = next.delivered;
    blocked = next.blocked;
}

void modular_arbiter_tick(bool reset, bool enable, ap_uint<4> input_valid,
    ap_uint<256> input_data, bool output_ready, ap_uint<4>& input_ready,
    bool& output_valid, ap_uint<64>& output_data, ap_uint<32>& accepted,
    ap_uint<32>& delivered, ap_uint<32>& blocked) {
#pragma HLS INTERFACE ap_ctrl_hs port=return
    static RoundRobinState<4, 64> state;
    RoundRobinState<4, 64> next;
    const auto result = roundRobinTick(state, next, reset, enable, input_valid,
                                       input_data, output_ready);
    state = next;
    input_ready = result.ready;
    output_valid = result.valid;
    output_data = result.data;
    accepted = next.output.accepted;
    delivered = next.output.delivered;
    blocked = next.output.blocked;
}