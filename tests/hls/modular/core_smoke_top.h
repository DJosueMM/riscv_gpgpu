#ifndef RISCV_GPGPU_CORE_SMOKE_TOP_H
#define RISCV_GPGPU_CORE_SMOKE_TOP_H
#include "modular/rv_core.h"
using riscv_gpgpu_hls::modular::RequestBits;
using riscv_gpgpu_hls::modular::ResponseBits;
// control: reset[0],start[1],configure[2],snapshot[3], start_pc[63:32],
// mask[95:64], epoch[111:96],cu[119:112],warp[135:120],config_lane[143:136],
// config_register[148:144],config_data[191:160],snapshot_sequence[207:192].
// events: reset_ack/rejected[0/1],start_ack/rejected[2/3],config_ack/rejected[4/5],
// snapshot_ack[6]. All unused control bits are ignored (verification ABI only).
void modular_core_tick(ap_uint<256> control, bool instruction_valid,
    ap_uint<32> instruction, bool instruction_fault, bool memory_ready,
    bool response_valid, ResponseBits response, bool& fetch_valid,
    ap_uint<32>& fetch_address, bool& memory_valid, RequestBits& memory_request,
    bool& response_ready, ap_uint<128>& status, ap_uint<32>& register_data,
    ap_uint<32>& events, ap_uint<512>& snapshot);
#endif
