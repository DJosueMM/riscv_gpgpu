#ifndef RISCV_GPGPU_MODULAR_RESPONSE_ROUTER_H
#define RISCV_GPGPU_MODULAR_RESPONSE_ROUTER_H
#include "memory_protocol.h"

namespace riscv_gpgpu_hls {
namespace modular {
constexpr int ROUTER_CUS = 4;
constexpr int ROUTER_SNAPSHOT_BITS = 768;

// One retained opaque packet, NOT four output queues. Same old-state/next-state
// ready/valid convention as ready_valid.h; no blocking streams or wait loops.
struct ResponseRouterState {
    bool valid = false, invalid_fault = false;
    ResponseBits response = 0;
    ap_uint<8> last_invalid_cu = 0;
    ap_uint<64> cycles = 0, accepted = 0, delivered = 0, blocked = 0;
    ap_uint<64> invalid_ids = 0, reset_rejections = 0;
    ap_uint<64> delivered_cu[ROUTER_CUS] = {};
    ap_uint<ROUTER_SNAPSHOT_BITS> snapshot = 0;
    ap_uint<16> snapshot_sequence = 0;
};
struct ResponseRouterInputs {
    bool soft_reset = false, force_reset = false, enable = true;
    bool input_valid = false;
    ResponseBits input_data = 0;
    ap_uint<ROUTER_CUS> ready_bus = 0;
    bool snapshot_request = false;
    ap_uint<16> snapshot_sequence = 0;
};
struct ResponseRouterOutputs {
    bool input_ready = false;
    ap_uint<ROUTER_CUS> valid_bus = 0;
    ap_uint<ROUTER_CUS * 128> data_bus = 0;
    bool reset_ack = false, reset_rejected = false, reset_discarded = false;
    bool snapshot_ack = false;
    ap_uint<16> snapshot_sequence = 0;
    ap_uint<ROUTER_SNAPSHOT_BITS> snapshot = 0;
    ap_uint<64> status = 0;
};
inline ap_uint<64> responseRouterStatus(const ResponseRouterState& s) {
#pragma HLS INLINE
    ap_uint<64> b = 0;
    b[0] = s.valid;
    b[1] = s.invalid_fault;
    if (s.valid) b.range(15, 8) = s.response.range(71, 64);
    b.range(23, 16) = s.last_invalid_cu;
    return b;
}
inline ap_uint<ROUTER_SNAPSHOT_BITS> responseRouterSnapshot(const ResponseRouterState& s) {
#pragma HLS INLINE
    ap_uint<ROUTER_SNAPSHOT_BITS> b = 0;
    b.range(63, 0) = s.cycles;
    b.range(127, 64) = s.accepted;
    b.range(191, 128) = s.delivered;
    b.range(255, 192) = s.blocked;
    b.range(319, 256) = s.invalid_ids;
    b.range(383, 320) = s.reset_rejections;
    for (int cu = 0; cu < ROUTER_CUS; ++cu) {
#pragma HLS UNROLL
        b.range((cu + 7) * 64 - 1, (cu + 6) * 64) = s.delivered_cu[cu];
    }
    b.range(703, 640) = responseRouterStatus(s);
    return b; // word 11 reserved, zero
}

// Outputs describe OLD state. Commit next exactly once at the tick boundary.
// enable gates admission only; a disabled router still drains retained work.
// A soft reset checks OLD occupancy: busy reset is rejected even if draining
// this tick. force_reset takes priority, flushes LOCAL state only, and reports
// that loss via reset_discarded. It cannot cancel any external transaction.
inline ResponseRouterOutputs responseRouterTick(const ResponseRouterState& state,
    ResponseRouterState& next, const ResponseRouterInputs& in) {
#pragma HLS INLINE
    ResponseRouterOutputs out;
    next = state;
    if (in.force_reset || (in.soft_reset && !state.valid)) {
        next = ResponseRouterState();
        out.reset_ack = true;
        out.reset_discarded = state.valid;
        out.status = responseRouterStatus(next);
        if (in.snapshot_request) {
            next.snapshot = responseRouterSnapshot(next);
            next.snapshot_sequence = in.snapshot_sequence;
            out.snapshot_ack = true;
        }
    } else {
        out.status = responseRouterStatus(state);
        next.cycles = state.cycles + 1;
        out.reset_rejected = in.soft_reset;
        if (in.soft_reset) next.reset_rejections = state.reset_rejections + 1;
        // Independent control plane: always serviced, including a blocked head.
        if (in.snapshot_request) {
            next.snapshot = responseRouterSnapshot(state);
            next.snapshot_sequence = in.snapshot_sequence;
            out.snapshot_ack = true;
        }
        const unsigned destination = state.response.range(71, 64).to_uint();
        bool draining = false;
        for (int cu = 0; cu < ROUTER_CUS; ++cu) {
#pragma HLS UNROLL
            // Equality against the FULL ID; no modulo/truncated CU selection.
            if (state.valid && destination == unsigned(cu)) {
                out.valid_bus[cu] = 1;
                out.data_bus.range((cu + 1) * 128 - 1, cu * 128) = state.response;
                if (in.ready_bus[cu]) {
                    draining = true;
                    next.delivered_cu[cu] = state.delivered_cu[cu] + 1;
                }
            }
        }
        if (draining) {
            next.valid = false;
            next.delivered = state.delivered + 1;
        }
        if (state.valid && !draining) next.blocked = state.blocked + 1;
        out.input_ready = in.enable && (!state.valid || draining);
        if (in.input_valid && out.input_ready) {
            next.accepted = state.accepted + 1;
            const unsigned cu = in.input_data.range(71, 64).to_uint();
            if (cu < unsigned(ROUTER_CUS)) {
                next.valid = true;
                next.response = in.input_data; // preserve tags, faults AND reserved bits
            } else {
                // Consume/reject once, never emit a misrouted response. If a
                // previous packet drained above, the retained register is empty.
                next.invalid_ids = state.invalid_ids + 1;
                next.invalid_fault = true;
                next.last_invalid_cu = cu;
            }
        }
    }
    out.snapshot = next.snapshot;
    out.snapshot_sequence = next.snapshot_sequence;
    return out;
}
} // namespace modular
} // namespace riscv_gpgpu_hls
#endif