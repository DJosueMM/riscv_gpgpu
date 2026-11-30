#ifndef RISCV_GPGPU_MODULAR_SMOKE_TOPS_H
#define RISCV_GPGPU_MODULAR_SMOKE_TOPS_H
#include <ap_int.h>
// ap_ctrl_hs adapters: one logical tick/call, not necessarily one RTL clock.
// These are verification adapters, not the accelerator's AXI ABI.
void modular_stage_tick(bool reset, bool enable, bool input_valid,
    ap_uint<64> input_data, bool output_ready, ap_uint<1>& input_ready,
    bool& output_valid, ap_uint<64>& output_data, ap_uint<32>& accepted,
    ap_uint<32>& delivered, ap_uint<32>& blocked);
void modular_arbiter_tick(bool reset, bool enable, ap_uint<4> input_valid,
    ap_uint<256> input_data, bool output_ready, ap_uint<4>& input_ready,
    bool& output_valid, ap_uint<64>& output_data, ap_uint<32>& accepted,
    ap_uint<32>& delivered, ap_uint<32>& blocked);
#endif