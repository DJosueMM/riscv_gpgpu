// Explicit one-entry channel state: no blocking calls or hidden queues.
#ifndef RISCV_GPGPU_MODULAR_READY_VALID_H
#define RISCV_GPGPU_MODULAR_READY_VALID_H
#include <ap_int.h>

namespace riscv_gpgpu_hls {
namespace modular {
template<int Width>
struct ChannelState {
    bool valid = false;
    ap_uint<Width> data = 0;
    ap_uint<32> accepted = 0, delivered = 0, blocked = 0;
};
template<int Sources, int Width>
struct ChannelResult {
    ap_uint<Sources> ready = 0;
    bool valid = false;
    ap_uint<Width> data = 0;
};

// Outputs describe OLD state; caller commits next at tick end. enable gates
// admission, not draining. reset flushes only this local channel: it cannot
// safely cancel accepted external AXI traffic. Counters wrap modulo 2^32.
template<int Width>
ChannelResult<1, Width> elasticTick(
    const ChannelState<Width>& state, ChannelState<Width>& next,
    bool reset, bool enable, bool input_valid, ap_uint<Width> input_data,
    bool output_ready) {
#pragma HLS INLINE
    ChannelResult<1, Width> result;
    next = state;
    if (reset) {
        next = ChannelState<Width>();
        return result;
    }
    result.valid = state.valid;
    result.data = state.data;
    result.ready = enable && (!state.valid || output_ready);
    if (state.valid && output_ready) {
        next.valid = false;
        next.delivered = state.delivered + 1;
    }
    if (state.valid && !output_ready) next.blocked = state.blocked + 1;
    if (input_valid && result.ready[0]) {
        next.valid = true;
        next.data = input_data;
        next.accepted = state.accepted + 1;
    }
    return result;
}

template<int Sources, int Width>
struct RoundRobinState {
    static_assert(Sources > 0 && Sources <= 16, "bounded arbiter sources");
    ChannelState<Width> output;
    ap_uint<5> next_source = 0;
};

// Generic opaque packet arbiter, NOT yet the deployed memory request router.
// Source i occupies [(i+1)*Width-1 : i*Width] in the packed payload bus.
// Advance priority on accepted input; retain a stalled output in one slot.
template<int Sources, int Width>
ChannelResult<Sources, Width> roundRobinTick(
    const RoundRobinState<Sources, Width>& state,
    RoundRobinState<Sources, Width>& next, bool reset, bool enable,
    ap_uint<Sources> input_valid, ap_uint<Sources * Width> input_data,
    bool output_ready) {
#pragma HLS INLINE
    ChannelResult<Sources, Width> result;
    next = state;
    if (reset) {
        next = RoundRobinState<Sources, Width>();
        return result;
    }
    result.valid = state.output.valid;
    result.data = state.output.data;
    int selected = -1;
    for (int offset = 0; offset < Sources; ++offset) {
#pragma HLS UNROLL
        int index = (int(state.next_source) + offset) % Sources;
        if (selected < 0 && input_valid[index]) selected = index;
    }
    const bool admit = enable && (!state.output.valid || output_ready)
                       && selected >= 0;
    ap_uint<Width> data = 0;
    if (admit) {
        result.ready[selected] = 1;
        data = input_data.range((selected + 1) * Width - 1, selected * Width);
        next.next_source = (selected + 1) % Sources;
    }
    elasticTick(state.output, next.output, false, enable, admit, data, output_ready);
    return result;
}
} // namespace modular
} // namespace riscv_gpgpu_hls
#endif