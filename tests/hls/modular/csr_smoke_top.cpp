#include "csr_smoke_top.h"

void modular_csr_tick(bool hard_reset, bool req_valid, bool req_write,
    ap_uint<32> req_address, ap_uint<32> req_data, ap_uint<4> req_strobes,
    ap_uint<2> core_status, ap_uint<4> irq_events, ap_uint<64> counter_live,
    ap_uint<35>& response, ap_uint<5>& commands, bool& enabled,
    ap_uint<96>& config, bool& irq) {
#pragma HLS INTERFACE ap_ctrl_hs port=return
#pragma HLS INTERFACE ap_none port=hard_reset
#pragma HLS INTERFACE ap_none port=req_valid
#pragma HLS INTERFACE ap_none port=req_write
#pragma HLS INTERFACE ap_none port=req_address
#pragma HLS INTERFACE ap_none port=req_data
#pragma HLS INTERFACE ap_none port=req_strobes
#pragma HLS INTERFACE ap_none port=core_status
#pragma HLS INTERFACE ap_none port=irq_events
#pragma HLS INTERFACE ap_none port=counter_live
#pragma HLS INTERFACE ap_none port=response
#pragma HLS INTERFACE ap_none port=commands
#pragma HLS INTERFACE ap_none port=enabled
#pragma HLS INTERFACE ap_none port=config
#pragma HLS INTERFACE ap_none port=irq
    using namespace riscv_gpgpu_hls::modular;
    static CsrBank bank;
    const CsrResult result = csrTick(bank, hard_reset, req_valid, req_write,
        req_address, req_data, req_strobes, core_status, irq_events, counter_live);
    response = result.response;
    commands = result.commands;
    enabled = bank.enabled;
    config.range(31, 0) = bank.pc_lo;
    config.range(63, 32) = bank.pc_hi;
    config.range(95, 64) = bank.work;
    irq = (bank.pending & bank.mask) != 0;
}
