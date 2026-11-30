#ifndef RISCV_GPGPU_MODULAR_RV_CORE_H
#define RISCV_GPGPU_MODULAR_RV_CORE_H
#include "memory_protocol.h"

namespace riscv_gpgpu_hls {
namespace modular {
// Experimental single-warp RV32I subset. No compressed instructions, traps,
// reconvergence, CSRs, atomics, multiply, caches, or overlapping instructions.
enum CoreFault : unsigned char {
    CORE_OK = 0, CORE_ILLEGAL = 1, CORE_ALIGNMENT = 2,
    CORE_MEMORY = 3, CORE_PROTOCOL = 4, CORE_DIVERGENCE = 5, CORE_FETCH = 6
};
struct CoreFetchStage {
    bool valid = false;
    ap_uint<32> pc = 0, instruction = 0;
};
template<unsigned LANES> struct CoreExecuteStage : CoreFetchStage {
    ap_uint<32> a[LANES] = {}, b[LANES] = {};
};
template<unsigned LANES> struct CoreResultStage {
    bool valid = false, writeback = false, memory = false, store = false, halt = false;
    ap_uint<LANES> mem_mask = 0;
    ap_uint<5> rd = 0;
    ap_uint<32> pc = 0, next_pc = 0;
    ap_uint<32> value[LANES] = {}, address[LANES] = {};
};
template<unsigned LANES> struct CoreState {
    static_assert(LANES > 0 && LANES <= 32, "core supports 1..32 lanes");
    ap_uint<32> registers[LANES][32] = {};
    CoreFetchStage if_stage, id_stage;
    CoreExecuteStage<LANES> ex_stage;
    CoreResultStage<LANES> mem_stage, wb_stage;
    bool running = false, halted = false, waiting_response = false, bad_transaction = false;
    ap_uint<4> fault = CORE_OK, memory_fault = MEMORY_OK;
    ap_uint<32> pc = 0;
    ap_uint<LANES> mask = 0;
    ap_uint<16> epoch = 0, warp = 0, transaction = 0;
    ap_uint<8> cu = 0, lane = 0;
    ap_uint<64> cycles = 0, retired = 0, requests = 0, responses = 0, bad_responses = 0;
    ap_uint<512> snapshot = 0;
    ap_uint<16> snapshot_sequence = 0;
};
template<unsigned LANES> struct CoreInputs {
    bool soft_reset = false, start = false, config_valid = false, snapshot_request = false;
    ap_uint<32> start_pc = 0, config_data = 0;
    ap_uint<LANES> active_mask = 0;
    ap_uint<16> epoch = 0, warp = 0, snapshot_sequence = 0;
    ap_uint<8> cu = 0, config_lane = 0;
    ap_uint<5> config_register = 0;
    // Read-only instruction bus: fetch_valid/address stay asserted/stable until
    // instruction_valid. The producer supplies the word for that byte address.
    bool instruction_valid = false, instruction_fault = false;
    ap_uint<32> instruction = 0;
    bool memory_ready = false, response_valid = false;
    ResponseBits response = 0;
};
struct CoreOutputs {
    bool fetch_valid = false, memory_valid = false, response_ready = false;
    ap_uint<32> fetch_address = 0, register_data = 0;
    RequestBits memory_request = 0;
    ap_uint<128> status = 0;
    ap_uint<32> events = 0;
    ap_uint<512> snapshot = 0;
};
template<unsigned LANES> inline ap_uint<128> coreStatus(const CoreState<LANES>& s) {
#pragma HLS INLINE
    ap_uint<128> b = 0;
    b[0] = s.running; b[1] = s.halted; b.range(5, 2) = s.fault;
    b[6] = s.if_stage.valid; b[7] = s.id_stage.valid;
    b[8] = s.ex_stage.valid; b[9] = s.mem_stage.valid; b[10] = s.wb_stage.valid;
    b[11] = s.waiting_response; b.range(19, 16) = s.memory_fault;
    b.range(31, 24) = s.lane; b.range(63, 32) = s.pc;
    b.range(127, 64) = s.retired;
    return b;
}
template<unsigned LANES> inline ap_uint<512> coreSnapshot(const CoreState<LANES>& s,
                                                          ap_uint<16> sequence) {
#pragma HLS INLINE
    ap_uint<512> b = 0;
    b.range(127, 0) = coreStatus(s); b.range(191, 128) = s.cycles;
    b.range(255, 192) = s.requests; b.range(319, 256) = s.responses;
    b.range(383, 320) = s.bad_responses; b.range(399, 384) = sequence;
    b.range(431, 400) = s.mask; b.range(447, 432) = s.transaction;
    b.range(463, 448) = s.epoch; b.range(479, 464) = s.warp;
    b.range(487, 480) = s.cu;
    return b;
}
template<unsigned LANES> inline void coreStop(CoreState<LANES>& s, CoreFault fault) {
#pragma HLS INLINE
    s.running = false; s.halted = false; s.fault = fault;
    s.if_stage.valid = false; s.id_stage.valid = false; s.ex_stage.valid = false;
    s.mem_stage.valid = false; s.wb_stage.valid = false;
    s.waiting_response = false;
}
template<unsigned LANES> inline unsigned coreNextLane(ap_uint<LANES> mask, unsigned begin) {
#pragma HLS INLINE
    unsigned result = LANES;
    for (unsigned l = 0; l < LANES; ++l) {
#pragma HLS UNROLL
        if (l >= begin && mask[l] && result == LANES) result = l;
    }
    return result;
}
inline ap_uint<32> coreImmediate(ap_uint<32> instruction) {
#pragma HLS INLINE
    const unsigned op = instruction.range(6, 0).to_uint();
    ap_uint<32> imm = 0;
    if (op == 0x37 || op == 0x17) {
        imm.range(31, 12) = instruction.range(31, 12);
    } else if (op == 0x23 || op == 0x2b) {
        ap_uint<12> v = 0;
        v.range(11, 5) = instruction.range(31, 25);
        v.range(4, 0) = instruction.range(11, 7);
        imm = ap_int<32>(ap_int<12>(v));
    } else if (op == 0x63) {
        ap_uint<13> v = 0;
        v[12] = instruction[31];
        v[11] = instruction[7];
        v.range(10, 5) = instruction.range(30, 25);
        v.range(4, 1) = instruction.range(11, 8);
        imm = ap_int<32>(ap_int<13>(v));
    } else if (op == 0x6f) {
        ap_uint<21> v = 0;
        v[20] = instruction[31];
        v.range(19, 12) = instruction.range(19, 12);
        v[11] = instruction[20];
        v.range(10, 1) = instruction.range(30, 21);
        imm = ap_int<32>(ap_int<21>(v));
    } else if (op == 0x13 || op == 0x03 || op == 0x67) {
        imm = ap_int<32>(ap_int<12>(instruction.range(31, 20)));
    }
    return imm;
}
// Each invocation exposes PRE-transition state and then commits next state.
// Only one valid stage is occupied. Loops are statically bounded; no stream
// operations or external-memory wait loops occur inside a tick. A tick is an
// ap_ctrl_hs transaction, NOT necessarily one hardware clock.
template<unsigned LANES> inline CoreOutputs coreTick(const CoreState<LANES>& state,
    CoreState<LANES>& next, const CoreInputs<LANES>& in) {
#pragma HLS INLINE
    CoreOutputs out;
    next = state;
    out.status = coreStatus(state);
    out.snapshot = state.snapshot;
    if (in.config_lane < LANES && in.config_register != 0)
        out.register_data = state.registers[in.config_lane.to_uint()][in.config_register.to_uint()];
    const bool stopped = !state.running;
    if (in.soft_reset) {
        if (stopped) { next = CoreState<LANES>(); out.events[0] = true; }
        else out.events[1] = true; // Accepted work is never cancelled by reset.
    }
    if (!(in.soft_reset && stopped)) {
        next.cycles = state.cycles + 1;
        if (in.config_valid) {
            if (stopped && !in.start && in.config_lane < LANES) {
                if (in.config_register != 0)
                    next.registers[in.config_lane.to_uint()][in.config_register.to_uint()] = in.config_data;
                out.events[4] = true;
            } else out.events[5] = true;
        }
        if (in.start) {
            if (stopped && in.active_mask != 0) {
                out.events[2] = true;
                next.running = true; next.halted = false; next.fault = CORE_OK;
                next.memory_fault = MEMORY_OK; next.pc = in.start_pc;
                next.mask = in.active_mask; next.epoch = in.epoch;
                next.cu = in.cu; next.warp = in.warp;
                // Transaction counter is NOT reset by start (avoid stale aliases).
                next.waiting_response = false; next.bad_transaction = false;
                next.if_stage.valid = true; next.if_stage.pc = in.start_pc;
                if (in.start_pc.range(1, 0) != 0) coreStop(next, CORE_ALIGNMENT);
            } else out.events[3] = true;
        }
        if (state.running) {
            if (state.if_stage.valid) {
                out.fetch_valid = true; out.fetch_address = state.if_stage.pc;
                if (in.instruction_valid) {
                    if (in.instruction_fault) coreStop(next, CORE_FETCH);
                    else {
                        next.id_stage = state.if_stage;
                        next.id_stage.instruction = in.instruction;
                        next.if_stage.valid = false;
                    }
                }
            } else if (state.id_stage.valid) {
                next.ex_stage.valid = true; next.ex_stage.pc = state.id_stage.pc;
                next.ex_stage.instruction = state.id_stage.instruction;
                const unsigned w = state.id_stage.instruction.to_uint();
                const unsigned rs1 = (w >> 15) & 31, rs2 = (w >> 20) & 31;
                for (unsigned l = 0; l < LANES; ++l) {
#pragma HLS PIPELINE off
                    next.ex_stage.a[l] = rs1 ? state.registers[l][rs1] : ap_uint<32>(0);
                    next.ex_stage.b[l] = rs2 ? state.registers[l][rs2] : ap_uint<32>(0);
                }
                next.id_stage.valid = false;
            } else if (state.ex_stage.valid) {
                const auto& ex = state.ex_stage;
                auto& m = next.mem_stage;
                const unsigned w = ex.instruction.to_uint(), op = w & 127;
                const unsigned f3 = (w >> 12) & 7, f7 = w >> 25;
                const ap_uint<32> imm = coreImmediate(ex.instruction);
                m.valid = true; m.pc = ex.pc; m.next_pc = ex.pc + 4;
                m.rd = (w >> 7) & 31; m.writeback = false;
                m.memory = false; m.store = false; m.halt = w == 0x302bu;
                m.mem_mask = 0;
                bool legal = m.halt, alignment = false, divergent = false, target_set = false;
                ap_uint<32> common_target = ex.pc + 4;
                for (unsigned l = 0; l < LANES; ++l) {
#pragma HLS PIPELINE off
                    if (state.mask[l]) {
                        const ap_uint<32> a = ex.a[l], b = ex.b[l];
                        const ap_uint<32> rhs = op == 0x13 ? imm : b;
                        ap_uint<32> value = 0, target = ex.pc + 4;
                        bool lane_legal = m.halt;
                        if (op == 0x37 || op == 0x17) {
                            lane_legal = true; m.writeback = true;
                            value = op == 0x37 ? imm : ap_uint<32>(ex.pc + imm);
                        } else if (op == 0x33 && f7 == 1) {
                            lane_legal = true; m.writeback = true;
                            const bool a_neg = a[31] != 0, b_neg = b[31] != 0;
                            const bool signed_m = (f3 == 1 || f3 == 2 || f3 == 4 || f3 == 6);
                            const bool signed_b = (f3 == 1 || f3 == 4 || f3 == 6);
                            const ap_uint<32> m_a = (signed_m && a_neg) ? ap_uint<32>(0u - a) : a;
                            const ap_uint<32> m_b = (signed_b && b_neg) ? ap_uint<32>(0u - b) : b;
                            const bool neg_prod = (f3 == 1 && (a_neg ^ b_neg)) || (f3 == 2 && a_neg);
                            const ap_uint<64> prod_mag = ap_uint<64>(m_a) * ap_uint<64>(m_b);
                            const ap_uint<64> prod = neg_prod ? ap_uint<64>(0ULL - prod_mag) : prod_mag;
                            ap_uint<32> q_mag = 0, r_mag = 0;
                            if (f3 >= 4) {
                                for (int bit = 31; bit >= 0; --bit) {
#pragma HLS PIPELINE II=1
                                    ap_uint<33> rem_shift = (ap_uint<33>(r_mag) << 1) | ap_uint<33>(m_a[bit]);
                                    if (rem_shift >= ap_uint<33>(m_b)) {
                                        r_mag = ap_uint<32>(rem_shift - ap_uint<33>(m_b));
                                        q_mag[bit] = 1;
                                    } else {
                                        r_mag = ap_uint<32>(rem_shift);
                                    }
                                }
                            }
                            switch (f3) {
                            case 0: value = prod_mag.range(31, 0); break; // MUL
                            case 1:
                            case 2:
                            case 3: value = prod.range(63, 32); break; // MULH / MULHSU / MULHU
                            case 4: // DIV
                                if (b == 0) value = 0xffffffffu;
                                else if (a == 0x80000000u && b == 0xffffffffu) value = 0x80000000u;
                                else value = (a_neg ^ b_neg) ? ap_uint<32>(0u - q_mag) : q_mag;
                                break;
                            case 5: // DIVU
                                value = b == 0 ? ap_uint<32>(0xffffffffu) : q_mag;
                                break;
                            case 6: // REM
                                if (b == 0) value = a;
                                else if (a == 0x80000000u && b == 0xffffffffu) value = 0;
                                else value = a_neg ? ap_uint<32>(0u - r_mag) : r_mag;
                                break;
                            case 7: // REMU
                                value = b == 0 ? a : r_mag;
                                break;
                            }
                        } else if (op == 0x13 || op == 0x33) {
                            m.writeback = true;
                            lane_legal = op == 0x13 || f7 == 0 ||
                                         (f7 == 32 && (f3 == 0 || f3 == 5));
                            const unsigned shamt = rhs.range(4, 0).to_uint();
                            const bool a_lt_s_rhs = (a[31] != rhs[31]) ? (a[31] != 0) : (a < rhs);
                            const ap_uint<32> sra_mask = shamt == 0 ? ap_uint<32>(0) : ap_uint<32>(0xffffffffu << (32 - shamt));
                            switch (f3) {
                            case 0: value = op == 0x33 && f7 == 32 ? ap_uint<32>(a - rhs) : ap_uint<32>(a + rhs); break;
                            case 1: value = a << shamt; if (f7 != 0) lane_legal = false; break;
                            case 2: value = a_lt_s_rhs ? ap_uint<32>(1) : ap_uint<32>(0); break;
                            case 3: value = a < rhs ? ap_uint<32>(1) : ap_uint<32>(0); break;
                            case 4: value = a ^ rhs; break;
                            case 5:
                                value = (f7 == 32 && a[31] != 0) ? ap_uint<32>((a >> shamt) | sra_mask) : ap_uint<32>(a >> shamt);
                                if (f7 != 0 && f7 != 32) lane_legal = false;
                                break;
                            case 6: value = a | rhs; break;
                            case 7: value = a & rhs; break;
                            }
                        } else if (op == 0x03 || op == 0x23) {
                            lane_legal = f3 == 2; m.memory = true;
                            m.store = op == 0x23; m.writeback = !m.store;
                            m.mem_mask[l] = 1;
                            m.address[l] = a + imm; value = b;
                            if (m.address[l].range(1, 0) != 0) alignment = true;
                        } else if (op == 0x2b && f3 == 2) {
                            lane_legal = true; m.store = true; m.writeback = false;
                            value = b;
                            if (a != 0) {
                                m.memory = true; m.mem_mask[l] = 1;
                                m.address[l] = a + imm;
                                if (m.address[l].range(1, 0) != 0) alignment = true;
                            }
                        } else if (op == 0x63) {
                            bool taken = false; lane_legal = true;
                            const bool a_lt_s_b = (a[31] != b[31]) ? (a[31] != 0) : (a < b);
                            switch (f3) {
                            case 0: taken = a == b; break;
                            case 1: taken = a != b; break;
                            case 4: taken = a_lt_s_b; break;
                            case 5: taken = !a_lt_s_b; break;
                            case 6: taken = a < b; break;
                            case 7: taken = a >= b; break;
                            default: lane_legal = false; break;
                            }
                            if (taken) target = ex.pc + imm;
                        } else if (op == 0x6f || op == 0x67) {
                            lane_legal = op == 0x6f || f3 == 0;
                            m.writeback = true; value = ex.pc + 4;
                            target = op == 0x6f ? ap_uint<32>(ex.pc + imm) : ap_uint<32>((a + imm) & ap_uint<32>(0xfffffffeu));
                        }
                        legal = lane_legal; m.value[l] = value;
                        if (target.range(1, 0) != 0) alignment = true;
                        if (target_set && target != common_target) divergent = true;
                        common_target = target; target_set = true;
                    }
                }
                m.next_pc = common_target;
                next.ex_stage.valid = false;
                next.lane = coreNextLane<LANES>(m.memory ? m.mem_mask : state.mask, 0);
                next.waiting_response = false; next.bad_transaction = false;
                if (!legal) coreStop(next, CORE_ILLEGAL);
                else if (alignment) coreStop(next, CORE_ALIGNMENT);
                else if (divergent) coreStop(next, CORE_DIVERGENCE);
            } else if (state.mem_stage.valid) {
                const auto& m = state.mem_stage;
                if (!m.memory) {
                    next.wb_stage = m; next.mem_stage.valid = false;
                } else {
                    MemoryRequest request;
                    const unsigned lane = state.lane.to_uint();
                    request.address = m.address[lane]; request.data = m.store ? m.value[lane] : ap_uint<32>(0);
                    request.write = m.store; request.transaction = state.transaction;
                    request.epoch = state.epoch; request.cu = state.cu;
                    request.warp = state.warp; request.lane = state.lane;
                    out.memory_request = packRequest(request);
                    if (!state.waiting_response) {
                        out.memory_valid = true;
                        if (in.memory_ready) {
                            next.waiting_response = true; next.requests = state.requests + 1;
                        }
                    } else {
                        out.response_ready = true;
                        if (in.response_valid) {
                            const MemoryResponse response = unpackResponse(in.response);
                            if (!matches(request, response)) {
                                next.bad_responses = state.bad_responses + 1;
                                next.bad_transaction = true; // Consume bad tag, drain real response.
                            } else {
                                next.responses = state.responses + 1;
                                next.transaction = state.transaction + 1;
                                next.waiting_response = false;
                                if (state.bad_transaction || in.response.range(127, 100) != 0 || response.fault > MEMORY_BUS_ERROR) {
                                    next.memory_fault = MEMORY_PROTOCOL_ERROR;
                                    coreStop(next, CORE_PROTOCOL);
                                } else if (response.fault != MEMORY_OK) {
                                    next.memory_fault = response.fault; coreStop(next, CORE_MEMORY);
                                } else {
                                    if (!m.store) next.mem_stage.value[lane] = response.data;
                                    const ap_uint<LANES> active_mem_mask = m.mem_mask != 0 ? m.mem_mask : state.mask;
                                    const unsigned following = coreNextLane<LANES>(active_mem_mask, lane + 1);
                                    if (following == LANES) {
                                        next.wb_stage = next.mem_stage;
                                        next.mem_stage.valid = false;
                                    } else next.lane = following;
                                }
                            }
                        }
                    }
                }
            } else if (state.wb_stage.valid) {
                const auto& wb = state.wb_stage;
                for (unsigned l = 0; l < LANES; ++l) {
#pragma HLS PIPELINE off
                    if (state.mask[l] && wb.writeback && wb.rd != 0)
                        next.registers[l][wb.rd.to_uint()] = wb.value[l];
                }
                next.retired = state.retired + 1; next.pc = wb.next_pc;
                next.wb_stage.valid = false;
                if (wb.halt) { next.running = false; next.halted = true; }
                else { next.if_stage.valid = true; next.if_stage.pc = wb.next_pc; }
            }
        }
    }
    if (in.snapshot_request) {
        next.snapshot = coreSnapshot(state, in.snapshot_sequence);
        next.snapshot_sequence = in.snapshot_sequence; out.events[6] = true;
    }
    return out;
}
} // namespace modular
} // namespace riscv_gpgpu_hls
#endif
