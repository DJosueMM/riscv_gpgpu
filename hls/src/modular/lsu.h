#ifndef RISCV_GPGPU_MODULAR_LSU_H
#define RISCV_GPGPU_MODULAR_LSU_H
#include "memory_protocol.h"

namespace riscv_gpgpu_hls {
namespace modular {
enum class LsuPhase : unsigned char { IDLE = 0, ISSUE = 1, WAIT = 2, COMPLETE = 3 };
struct LsuState {
    LsuPhase phase = LsuPhase::IDLE;
    MemoryRequest request;
    MemoryResponse completion;
    ap_uint<4> first_fault = MEMORY_OK;
    bool transaction_fault = false;
    ap_uint<64> cycles = 0, commands = 0, requests = 0, responses = 0;
    ap_uint<64> completions = 0, wait_cycles = 0, bad_responses = 0;
    ap_uint<512> snapshot = 0;
    ap_uint<16> snapshot_sequence = 0;
};
struct LsuInputs {
    bool soft_reset = false, enable = true;
    bool command_valid = false;
    RequestBits command = 0;
    bool memory_ready = false, response_valid = false;
    ResponseBits response = 0;
    bool completion_ready = false, snapshot_request = false;
    ap_uint<16> snapshot_sequence = 0;
};
struct LsuOutputs {
    bool command_ready = false, memory_valid = false, response_ready = false;
    RequestBits memory_request = 0;
    bool completion_valid = false;
    ResponseBits completion = 0;
    bool reset_ack = false, reset_rejected = false, snapshot_ack = false;
    ap_uint<16> snapshot_sequence = 0;
    ap_uint<512> snapshot = 0;
    ap_uint<64> status = 0;
};
inline ap_uint<64> lsuStatus(const LsuState& s) {
#pragma HLS INLINE
    ap_uint<64> b = 0;
    b.range(7, 0) = static_cast<unsigned char>(s.phase);
    b[8] = s.phase == LsuPhase::WAIT;
    b.range(15, 12) = s.first_fault;
    b.range(31, 16) = s.request.transaction;
    b.range(47, 32) = s.request.epoch;
    b.range(55, 48) = s.request.lane;
    b.range(63, 56) = s.request.cu;
    return b;
}
inline ap_uint<512> lsuSnapshot(const LsuState& s) {
#pragma HLS INLINE
    ap_uint<512> b = 0;
    b.range(63, 0) = s.cycles; b.range(127, 64) = s.commands;
    b.range(191, 128) = s.requests; b.range(255, 192) = s.responses;
    b.range(319, 256) = s.completions; b.range(383, 320) = s.wait_cycles;
    b.range(447, 384) = s.bad_responses; b.range(511, 448) = lsuStatus(s);
    return b;
}

// Bounded transition, no streams or wait loops. One outstanding request.
// enable gates ONLY new commands; accepted work drains while disabled.
// Busy soft-reset is rejected (including an undelivered completion), never
// silently drops accepted work. No timeout/cancellation of external writes.
inline LsuOutputs lsuTick(const LsuState& state, LsuState& next, const LsuInputs& in) {
#pragma HLS INLINE
    LsuOutputs out;
    next = state;
    if (in.soft_reset && state.phase == LsuPhase::IDLE) {
        next = LsuState();
        out.reset_ack = true;
        if (in.snapshot_request) {
            next.snapshot = lsuSnapshot(next);
            next.snapshot_sequence = in.snapshot_sequence;
            out.snapshot_ack = true;
        }
        out.status = lsuStatus(next);
    } else {
        next.cycles = state.cycles + 1;
        out.reset_rejected = in.soft_reset;
        out.status = lsuStatus(state);
        // Snapshot is serviced BEFORE and independently of data-plane progress.
        // It captures pre-transition state; outputs remain stable until replaced.
        if (in.snapshot_request) {
            next.snapshot = lsuSnapshot(state);
            next.snapshot_sequence = in.snapshot_sequence;
            out.snapshot_ack = true;
        }
        out.memory_request = packRequest(state.request);
        out.completion = packResponse(state.completion);
        switch (state.phase) {
        case LsuPhase::IDLE:
            out.command_ready = in.enable;
            if (in.command_valid && out.command_ready) {
                next.request = unpackRequest(in.command);
                next.completion = responseFor(next.request);
                next.transaction_fault = false;
                next.commands = state.commands + 1;
                ap_uint<4> fault = MEMORY_OK;
                if (in.command.range(159, 135) != 0 ||
                    next.request.size_log2 != 2 || next.request.byte_enable != 15)
                    fault = MEMORY_UNSUPPORTED;
                else if (next.request.address.range(1, 0) != 0)
                    fault = MEMORY_ALIGNMENT_ERROR;
                if (fault != MEMORY_OK) {
                    next.completion.fault = fault;
                    next.phase = LsuPhase::COMPLETE;
                    if (next.first_fault == MEMORY_OK) next.first_fault = fault;
                } else next.phase = LsuPhase::ISSUE;
            }
            break;
        case LsuPhase::ISSUE:
            out.memory_valid = true;
            if (in.memory_ready) {
                next.requests = state.requests + 1;
                next.phase = LsuPhase::WAIT;
            }
            break;
        case LsuPhase::WAIT:
            out.response_ready = true;
            next.wait_cycles = state.wait_cycles + 1;
            if (in.response_valid) {
                const MemoryResponse response = unpackResponse(in.response);
                if (!matches(state.request, response)) {
                    // Consume the bad response but KEEP the real request pending.
                    // Returning IDLE here could misattribute its later response.
                    next.bad_responses = state.bad_responses + 1;
                    next.transaction_fault = true;
                    if (next.first_fault == MEMORY_OK) next.first_fault = MEMORY_PROTOCOL_ERROR;
                } else {
                    next.responses = state.responses + 1;
                    next.completion = responseFor(state.request);
                    ap_uint<4> fault = MEMORY_OK;
                    if (state.transaction_fault || in.response.range(127, 100) != 0 ||
                        response.fault > MEMORY_BUS_ERROR) fault = MEMORY_PROTOCOL_ERROR;
                    else fault = response.fault;
                    next.completion.fault = fault;
                    next.completion.data = !state.request.write && fault == MEMORY_OK
                                           ? response.data : ap_uint<32>(0);
                    if (next.first_fault == MEMORY_OK && fault != MEMORY_OK)
                        next.first_fault = fault;
                    next.phase = LsuPhase::COMPLETE;
                }
            }
            break;
        case LsuPhase::COMPLETE:
            out.completion_valid = true;
            if (in.completion_ready) {
                next.completions = state.completions + 1;
                next.phase = LsuPhase::IDLE;
            }
            break;
        }
    }
    out.snapshot = next.snapshot;
    out.snapshot_sequence = next.snapshot_sequence;
    return out;
}
} // namespace modular
} // namespace riscv_gpgpu_hls
#endif