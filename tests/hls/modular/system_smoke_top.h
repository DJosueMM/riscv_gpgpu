#ifndef RISCV_GPGPU_SYSTEM_SMOKE_TOP_H
#define RISCV_GPGPU_SYSTEM_SMOKE_TOP_H
#include "modular/single_core_system.h"
using riscv_gpgpu_hls::modular::RequestBits;
using riscv_gpgpu_hls::modular::ResponseBits;
// Scalar CSR transaction, not AXI-Lite. CSR response [34]=valid,[33:32]=error.
// Data handshakes describe OLD state; status/IRQ describe committed NEXT state.
void modular_system_tick(bool hard_reset, bool csr_valid, bool csr_write,
    ap_uint<32> csr_address, ap_uint<32> csr_data, ap_uint<4> csr_strobes,
    bool instruction_valid, ap_uint<32> instruction, bool instruction_fault,
    bool memory_ready, bool response_valid, ResponseBits response,
    ap_uint<35>& csr_response, bool& fetch_valid, ap_uint<32>& fetch_address,
    bool& memory_valid, RequestBits& memory_request, bool& response_ready,
    bool& irq, ap_uint<4>& irq_pending, ap_uint<128>& status);
#endif