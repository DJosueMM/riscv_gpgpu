#ifndef RISCV_GPGPU_MODULAR_SINGLE_CORE_SYSTEM_H
#define RISCV_GPGPU_MODULAR_SINGLE_CORE_SYSTEM_H
#include "rv_core.h"
#include "csr_bank.h"

namespace riscv_gpgpu_hls {
namespace modular {

// Experimental bounded composition, not a continuously clocked bus endpoint.
struct SingleCoreSystemState {
    CoreState<4> core;
    CsrBank csr;
    // Kept OUTSIDE core/CSR soft reset, so resetting transaction=0 cannot alias
    // a previous launch. Exhaustion rejects START; hard reset is a drain boundary.
    ap_uint<16> launch_epoch = 0;
    bool needs_reset = false;
};
struct SingleCoreSystemInputs {
    bool hard_reset = false;
    bool config_valid = false;
    ap_uint<8> config_lane = 0;
    ap_uint<5> config_register = 0;
    ap_uint<32> config_data = 0;
    bool csr_valid = false, csr_write = false;
    ap_uint<32> csr_address = 0, csr_data = 0;
    ap_uint<4> csr_strobes = 0;
    bool instruction_valid = false, instruction_fault = false;
    ap_uint<32> instruction = 0;
    bool memory_ready = false, response_valid = false;
    ResponseBits response = 0;
};
struct SingleCoreSystemOutputs {
    ap_uint<35> csr_response = 0;
    bool fetch_valid = false, memory_valid = false, response_ready = false;
    ap_uint<32> fetch_address = 0;
    RequestBits memory_request = 0;
    bool irq = false;
    ap_uint<4> irq_pending = 0;
    ap_uint<128> status = 0;
};

inline SingleCoreSystemOutputs singleCoreSystemTick(SingleCoreSystemState& state,
    const SingleCoreSystemInputs& in) {
#pragma HLS INLINE
    SingleCoreSystemOutputs out;
    if (in.hard_reset) {
        state = SingleCoreSystemState();
        return out;
    }

    // CSR reads/gates/snapshot see the old core state. Do NOT gate START with
    // the core's old outputs after csrTick: its accepted pulse is used below
    // in this very invocation, before committing the next core state.
    ap_uint<2> old_status = 0;
    old_status[0] = state.core.running;
    old_status[1] = state.core.halted;
    ap_uint<32> filtered_data = in.csr_data;
    if (in.csr_valid && in.csr_write && in.csr_address == MODULAR_CSR_COMMAND) {
        const unsigned opcode = in.csr_data.range(7, 0).to_uint();
        const bool unsupported = opcode == MODULAR_CSR_CMD_HALT ||
            opcode == MODULAR_CSR_CMD_RESUME || opcode == MODULAR_CSR_CMD_STEP;
        const bool bad_start = opcode == MODULAR_CSR_CMD_START &&
            (state.csr.pc_hi != 0 || state.csr.pc_lo.range(1, 0) != 0 ||
             state.csr.work == 0 || state.csr.work.range(31, 4) != 0 ||
             state.needs_reset || state.launch_epoch == 65535);
        // Reserved-bit rejection reuses the bank's exact ACK, deduplication,
        // full-strobe/access and IRQ rules. No command escapes as an ACKed no-op.
        if (unsupported || bad_start) filtered_data[8] = true;
    }
    const CsrResult csr = csrTick(state.csr, false, in.csr_valid, in.csr_write,
        in.csr_address, filtered_data, in.csr_strobes, old_status, 0,
        state.core.retired);
    out.csr_response = csr.response;
    // CAPS bit 4 advertised standalone debug pulses, not implemented here.
    // Bits 0..3 retain sequence ACK/snapshot64/WSTRB/IRQ W1C semantics.
    if (in.csr_valid && !in.csr_write && in.csr_address == MODULAR_CSR_CAPS &&
        csr.response.range(33, 32) == MODULAR_CSR_OK)
        out.csr_response.range(31, 0) = MODULAR_CSR_CAPS_VALUE & ~16u;

    CoreInputs<4> core_in;
    core_in.soft_reset = csr.commands[MODULAR_CSR_CMD_SOFTRESET - 1];
    core_in.start = csr.commands[MODULAR_CSR_CMD_START - 1];
    core_in.start_pc = state.csr.pc_lo;
    core_in.active_mask = state.csr.work.range(3, 0);
    core_in.config_valid = in.config_valid;
    core_in.config_lane = in.config_lane;
    core_in.config_register = in.config_register;
    core_in.config_data = in.config_data;
    if (core_in.start) state.launch_epoch = state.launch_epoch + 1;
    core_in.epoch = state.launch_epoch;
    core_in.instruction_valid = in.instruction_valid;
    core_in.instruction_fault = in.instruction_fault;
    core_in.instruction = in.instruction;
    core_in.memory_ready = in.memory_ready;
    core_in.response_valid = in.response_valid;
    core_in.response = in.response;
    CoreState<4> next;
    const CoreOutputs core = coreTick(state.core, next, core_in);
    ap_uint<4> terminal_events = 0;
    if (state.core.running && !next.running) {
        if (next.halted) terminal_events |= ap_uint<4>(MODULAR_CSR_IRQ_DONE);
        if (next.fault != CORE_OK) terminal_events |= ap_uint<4>(MODULAR_CSR_IRQ_FAULT);
        state.needs_reset = true;
    }
    if (core_in.soft_reset) state.needs_reset = false;
    state.core = next;
    // New events dominate this tick's W1C; a terminal condition is not re-raised
    // on later idle ticks. CSR reads still return old pending/status/snapshot.
    state.csr.pending |= terminal_events;
    out.fetch_valid = core.fetch_valid;
    out.fetch_address = core.fetch_address;
    out.memory_valid = core.memory_valid;
    out.memory_request = core.memory_request;
    out.response_ready = core.response_ready;
    out.status = coreStatus(state.core); // explicitly POST-transition status
    out.irq_pending = state.csr.pending;
    out.irq = (state.csr.pending & state.csr.mask) != 0;
    return out;
}
} // namespace modular
} // namespace riscv_gpgpu_hls
#endif