#ifndef RISCV_GPGPU_MODULAR_CSR_BANK_H
#define RISCV_GPGPU_MODULAR_CSR_BANK_H
#include <ap_int.h>
#include <cstdint>
#include "csr_offsets.h"

namespace riscv_gpgpu_hls {
namespace modular {

// One bounded invocation, not an AXI endpoint. See the generated contract.
struct CsrBank {
    ap_uint<1> enabled = 0;
    ap_uint<32> pc_lo = 0, pc_hi = 0, work = 0, ack = 0;
    ap_uint<4> mask = 0, pending = 0;
    ap_uint<64> snapshot = 0;
    ap_uint<16> snapshot_sequence = 0;
};

struct CsrResult {
    ap_uint<35> response = 0;
    ap_uint<5> commands = 0;
};

inline ap_uint<32> csrByteMask(ap_uint<4> strobes) {
    ap_uint<32> mask = 0;
    for (int lane = 0; lane < 4; ++lane) {
#pragma HLS UNROLL
        if (strobes[lane]) mask.range(lane * 8 + 7, lane * 8) = 255;
    }
    return mask;
}

inline CsrResult csrTick(CsrBank& bank, bool hard_reset, bool valid,
    bool write, ap_uint<32> address, ap_uint<32> data, ap_uint<4> strobes,
    ap_uint<2> core_status, ap_uint<4> events, ap_uint<64> counter_live) {
#pragma HLS INLINE
    CsrResult out;
    if (hard_reset) {
        bank = CsrBank();
        return out;
    }
    const bool busy = core_status[0];
    const bool halted = core_status[1];
    const ap_uint<32> byte_mask = csrByteMask(strobes);
    const ap_uint<32> selected = data & byte_mask;
    ap_uint<4> clear = 0, local_events = 0;
    ap_uint<2> error = MODULAR_CSR_OK;
    ap_uint<32> read_data = 0;
    if (valid) {
        // Exact full-width decode: no aperture masking or dropped address bits.
        const uint32_t addr = address.to_uint();
        bool mapped = true, writable = false, readable = true;
        switch (addr) {
        case MODULAR_CSR_ID: read_data = MODULAR_CSR_ID_VALUE; break;
        case MODULAR_CSR_VERSION: read_data = MODULAR_CSR_VERSION_VALUE; break;
        case MODULAR_CSR_CAPS: read_data = MODULAR_CSR_CAPS_VALUE; break;
        case MODULAR_CSR_STATUS:
            read_data = core_status;
            read_data[2] = bank.enabled;
            break;
        case MODULAR_CSR_ENABLE: read_data = bank.enabled; writable = true; break;
        case MODULAR_CSR_COMMAND: readable = false; writable = true; break;
        case MODULAR_CSR_ACK: read_data = bank.ack; break;
        case MODULAR_CSR_IRQ_MASK: read_data = bank.mask; writable = true; break;
        case MODULAR_CSR_IRQ_PENDING: read_data = bank.pending; writable = true; break;
        case MODULAR_CSR_PC_LO: read_data = bank.pc_lo; writable = true; break;
        case MODULAR_CSR_PC_HI: read_data = bank.pc_hi; writable = true; break;
        case MODULAR_CSR_WORK: read_data = bank.work; writable = true; break;
        case MODULAR_CSR_SNAP_LO: read_data = bank.snapshot.range(31, 0); break;
        case MODULAR_CSR_SNAP_HI: read_data = bank.snapshot.range(63, 32); break;
        case MODULAR_CSR_SNAP_SEQ: read_data = bank.snapshot_sequence; break;
        default: mapped = false; break;
        }
        if (!mapped || (addr & 3u)) error = MODULAR_CSR_ERR_ADDRESS;
        else if ((write && !writable) || (!write && !readable))
            error = MODULAR_CSR_ERR_ACCESS;
        else if (write) {
            if (addr == MODULAR_CSR_COMMAND) {
                if (strobes != 15) error = MODULAR_CSR_ERR_ACCESS;
                else {
                    const ap_uint<16> sequence = data.range(31, 16);
                    const unsigned opcode = data.range(7, 0).to_uint();
                    if (sequence == 0 || sequence == bank.ack.range(31, 16)) {
                        error = MODULAR_CSR_ERR_REJECTED;
                    } else {
                        bool accepted = data.range(15, 8) == 0;
                        switch (opcode) {
                        case MODULAR_CSR_CMD_START:
                            accepted &= bank.enabled && !busy && !halted; break;
                        case MODULAR_CSR_CMD_HALT:
                            accepted &= bank.enabled && busy && !halted; break;
                        case MODULAR_CSR_CMD_RESUME:
                        case MODULAR_CSR_CMD_STEP:
                            accepted &= bank.enabled && !busy && halted; break;
                        case MODULAR_CSR_CMD_SOFTRESET: accepted &= !busy; break;
                        case MODULAR_CSR_CMD_SNAPSHOT: break;
                        default: accepted = false; break;
                        }
                        if (!accepted) error = MODULAR_CSR_ERR_REJECTED;
                        else if (opcode == MODULAR_CSR_CMD_SNAPSHOT) {
                            bank.snapshot = counter_live;
                            bank.snapshot_sequence = sequence;
                            local_events |= ap_uint<4>(MODULAR_CSR_IRQ_SNAPSHOT);
                        } else {
                            if (opcode == MODULAR_CSR_CMD_SOFTRESET) bank = CsrBank();
                            out.commands[opcode - 1] = 1;
                        }
                        bank.ack = 0;
                        bank.ack.range(31, 16) = sequence;
                        bank.ack.range(1, 0) = error;
                    }
                }
            } else if (strobes != 0) {
                if (addr == MODULAR_CSR_IRQ_MASK) {
                    bank.mask = (ap_uint<32>(bank.mask) & ~byte_mask) | selected;
                } else if (addr == MODULAR_CSR_IRQ_PENDING) {
                    clear = selected.range(3, 0);
                } else if (busy) {
                    error = MODULAR_CSR_ERR_REJECTED;
                } else {
                    const ap_uint<32> merged = (read_data & ~byte_mask) | selected;
                    switch (addr) {
                    case MODULAR_CSR_ENABLE: bank.enabled = merged[0]; break;
                    case MODULAR_CSR_PC_LO: bank.pc_lo = merged; break;
                    case MODULAR_CSR_PC_HI: bank.pc_hi = merged; break;
                    case MODULAR_CSR_WORK: bank.work = merged; break;
                    default: break;
                    }
                }
            }
        }
        if (error == MODULAR_CSR_ERR_REJECTED)
            local_events |= ap_uint<4>(MODULAR_CSR_IRQ_REJECTED);
        out.response[34] = 1;
        out.response.range(33, 32) = error;
        if (!write && error == MODULAR_CSR_OK) out.response.range(31, 0) = read_data;
    }
    // Reads return pre-event state. IRQ/output state reflects this invocation.
    bank.pending = (bank.pending & ~clear) | events | local_events;
    return out;
}

} // namespace modular
} // namespace riscv_gpgpu_hls
#endif
