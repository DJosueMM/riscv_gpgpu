#include "router_smoke_top.h"
#include "modular/response_router.h"
using namespace riscv_gpgpu_hls::modular;

void modular_router_tick(bool soft_reset, bool force_reset, bool enable,
    bool input_valid, ResponseBits input_data, ap_uint<4> ready_bus,
    bool snapshot_request, ap_uint<16> snapshot_sequence, bool& input_ready,
    ap_uint<4>& valid_bus, ap_uint<512>& data_bus, bool& reset_ack,
    bool& reset_rejected, bool& reset_discarded, bool& snapshot_ack,
    ap_uint<16>& snapshot_sequence_out, ap_uint<768>& snapshot,
    ap_uint<64>& status) {
#pragma HLS INTERFACE ap_ctrl_hs port=return
    static ResponseRouterState state;
    ResponseRouterState next;
    ResponseRouterInputs in;
    in.soft_reset = soft_reset; in.force_reset = force_reset; in.enable = enable;
    in.input_valid = input_valid; in.input_data = input_data;
    in.ready_bus = ready_bus; in.snapshot_request = snapshot_request;
    in.snapshot_sequence = snapshot_sequence;
    const ResponseRouterOutputs out = responseRouterTick(state, next, in);
    state = next;
    input_ready = out.input_ready; valid_bus = out.valid_bus; data_bus = out.data_bus;
    reset_ack = out.reset_ack; reset_rejected = out.reset_rejected;
    reset_discarded = out.reset_discarded; snapshot_ack = out.snapshot_ack;
    snapshot_sequence_out = out.snapshot_sequence;
    snapshot = out.snapshot; status = out.status;
}