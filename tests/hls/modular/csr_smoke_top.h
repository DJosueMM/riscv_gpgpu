#ifndef RISCV_GPGPU_MODULAR_CSR_SMOKE_TOP_H
#define RISCV_GPGPU_MODULAR_CSR_SMOKE_TOP_H
#include "modular/csr_bank.h"

// Experimental scalar packed transaction interface; NOT AXI-Lite.
// response: valid[34], result[33:32], data[31:0].
// commands: start/halt/resume/step/softreset[0..4], one invocation only.
// core_status: busy[0], halted[1]. config: pc[63:0], work[95:64].
// Inputs sampled per ap_ctrl_hs invocation, outputs qualified by ap_done.
void modular_csr_tick(bool hard_reset, bool req_valid, bool req_write,
    ap_uint<32> req_address, ap_uint<32> req_data, ap_uint<4> req_strobes,
    ap_uint<2> core_status, ap_uint<4> irq_events, ap_uint<64> counter_live,
    ap_uint<35>& response, ap_uint<5>& commands, bool& enabled,
    ap_uint<96>& config, bool& irq);
#endif
