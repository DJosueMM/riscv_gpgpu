#ifndef RISCV_GPGPU_MODULAR_MEMORY_PROTOCOL_H
#define RISCV_GPGPU_MODULAR_MEMORY_PROTOCOL_H
#include <ap_int.h>

namespace riscv_gpgpu_hls {
namespace modular {
// Experimental INTERNAL message version 1. Not the legacy mem_req_t/CSR ABI.
// Wire order is defined by these explicit slices, never C++ struct layout.
constexpr unsigned MEMORY_MESSAGE_VERSION = 1;
using RequestBits = ap_uint<160>;
using ResponseBits = ap_uint<128>;
enum MemoryFault : unsigned char {
    MEMORY_OK = 0, MEMORY_BUS_ERROR = 1, MEMORY_PROTOCOL_ERROR = 2,
    MEMORY_ALIGNMENT_ERROR = 3, MEMORY_UNSUPPORTED = 4
};
struct MemoryRequest {
    ap_uint<32> address = 0, data = 0;
    ap_uint<16> transaction = 0, epoch = 0, warp = 0;
    ap_uint<8> cu = 0, lane = 0;
    bool write = false;
    ap_uint<4> byte_enable = 15;
    ap_uint<2> size_log2 = 2; // initial LSU supports aligned 32-bit words only
};
struct MemoryResponse {
    ap_uint<32> data = 0;
    ap_uint<16> transaction = 0, epoch = 0, warp = 0;
    ap_uint<8> cu = 0, lane = 0;
    ap_uint<4> fault = MEMORY_OK;
};
inline RequestBits packRequest(const MemoryRequest& p) {
#pragma HLS INLINE
    RequestBits b = 0;
    b.range(31, 0) = p.address; b.range(63, 32) = p.data;
    b.range(79, 64) = p.transaction; b.range(95, 80) = p.epoch;
    b.range(103, 96) = p.cu; b.range(119, 104) = p.warp;
    b.range(127, 120) = p.lane; b[128] = p.write;
    b.range(132, 129) = p.byte_enable; b.range(134, 133) = p.size_log2;
    return b; // bits 159:135 reserved, zero
}
inline MemoryRequest unpackRequest(RequestBits b) {
#pragma HLS INLINE
    MemoryRequest p;
    p.address = b.range(31, 0); p.data = b.range(63, 32);
    p.transaction = b.range(79, 64); p.epoch = b.range(95, 80);
    p.cu = b.range(103, 96); p.warp = b.range(119, 104);
    p.lane = b.range(127, 120); p.write = b[128];
    p.byte_enable = b.range(132, 129); p.size_log2 = b.range(134, 133);
    return p;
}
inline ResponseBits packResponse(const MemoryResponse& p) {
#pragma HLS INLINE
    ResponseBits b = 0;
    b.range(31, 0) = p.data; b.range(47, 32) = p.transaction;
    b.range(63, 48) = p.epoch; b.range(71, 64) = p.cu;
    b.range(87, 72) = p.warp; b.range(95, 88) = p.lane;
    b.range(99, 96) = p.fault;
    return b; // bits 127:100 reserved, zero
}
inline MemoryResponse unpackResponse(ResponseBits b) {
#pragma HLS INLINE
    MemoryResponse p;
    p.data = b.range(31, 0); p.transaction = b.range(47, 32);
    p.epoch = b.range(63, 48); p.cu = b.range(71, 64);
    p.warp = b.range(87, 72); p.lane = b.range(95, 88);
    p.fault = b.range(99, 96);
    return p;
}
inline MemoryResponse responseFor(const MemoryRequest& p) {
#pragma HLS INLINE
    MemoryResponse r;
    r.transaction = p.transaction; r.epoch = p.epoch;
    r.cu = p.cu; r.warp = p.warp; r.lane = p.lane;
    return r;
}
inline bool matches(const MemoryRequest& p, const MemoryResponse& r) {
#pragma HLS INLINE
    return p.transaction == r.transaction && p.epoch == r.epoch &&
           p.cu == r.cu && p.warp == r.warp && p.lane == r.lane;
}
} // namespace modular
} // namespace riscv_gpgpu_hls
#endif