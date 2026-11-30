#ifndef RISCV_GPGPU_LSU_SMOKE_TOP_H
#define RISCV_GPGPU_LSU_SMOKE_TOP_H
#include "modular/memory_protocol.h"
using riscv_gpgpu_hls::modular::RequestBits;
using riscv_gpgpu_hls::modular::ResponseBits;
void modular_lsu_tick(bool soft_reset, bool enable, bool command_valid,
    RequestBits command, bool memory_ready, bool response_valid,
    ResponseBits response, bool completion_ready, bool snapshot_request,
    ap_uint<16> snapshot_sequence, bool& command_ready, bool& memory_valid,
    RequestBits& memory_request, bool& response_ready, bool& completion_valid,
    ResponseBits& completion, bool& reset_ack, bool& reset_rejected,
    bool& snapshot_ack, ap_uint<16>& snapshot_sequence_out,
    ap_uint<512>& snapshot, ap_uint<64>& status);
#endif