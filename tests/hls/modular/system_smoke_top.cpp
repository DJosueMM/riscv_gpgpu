#include "system_smoke_top.h"
using namespace riscv_gpgpu_hls::modular;
void modular_system_tick(bool hard_reset, bool csr_valid, bool csr_write,
    ap_uint<32> csr_address, ap_uint<32> csr_data, ap_uint<4> csr_strobes,
    bool instruction_valid, ap_uint<32> instruction, bool instruction_fault,
    bool memory_ready, bool response_valid, ResponseBits response,
    ap_uint<35>& csr_response, bool& fetch_valid, ap_uint<32>& fetch_address,
    bool& memory_valid, RequestBits& memory_request, bool& response_ready,
    bool& irq, ap_uint<4>& irq_pending, ap_uint<128>& status) {
#pragma HLS INTERFACE ap_ctrl_hs port=return
    static SingleCoreSystemState state;
    SingleCoreSystemInputs in;
    in.hard_reset = hard_reset;
    in.csr_valid = csr_valid; in.csr_write = csr_write;
    in.csr_address = csr_address; in.csr_data = csr_data; in.csr_strobes = csr_strobes;
    in.instruction_valid = instruction_valid; in.instruction = instruction;
    in.instruction_fault = instruction_fault; in.memory_ready = memory_ready;
    in.response_valid = response_valid; in.response = response;
    const SingleCoreSystemOutputs out = singleCoreSystemTick(state, in);
    csr_response = out.csr_response;
    fetch_valid = out.fetch_valid; fetch_address = out.fetch_address;
    memory_valid = out.memory_valid; memory_request = out.memory_request;
    response_ready = out.response_ready; irq = out.irq;
    irq_pending = out.irq_pending; status = out.status;
}