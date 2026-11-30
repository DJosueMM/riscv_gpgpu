#ifndef RISCV_GPGPU_ROUTER_SMOKE_TOP_H
#define RISCV_GPGPU_ROUTER_SMOKE_TOP_H
#include "modular/memory_protocol.h"

// Fixed N=4 verification adapter. One call is one LOGICAL tick, not necessarily
// one physical clock. CU i occupies data_bus[128*i +: 128].
void modular_router_tick(bool soft_reset, bool force_reset, bool enable,
    bool input_valid, riscv_gpgpu_hls::modular::ResponseBits input_data,
    ap_uint<4> ready_bus, bool snapshot_request, ap_uint<16> snapshot_sequence,
    bool& input_ready, ap_uint<4>& valid_bus, ap_uint<512>& data_bus,
    bool& reset_ack, bool& reset_rejected, bool& reset_discarded,
    bool& snapshot_ack, ap_uint<16>& snapshot_sequence_out,
    ap_uint<768>& snapshot, ap_uint<64>& status);
#endif