#ifndef RISCV_GPGPU_MODULAR_BOARD_MULTI_CU_H
#define RISCV_GPGPU_MODULAR_BOARD_MULTI_CU_H

#include "modular_board_sentinel.h"

#include <array>
#include <cstdint>
#include <string>
#include <vector>

namespace modular_multi_cu {

constexpr std::uint64_t control_base = 0xa0000000;
constexpr std::uint64_t ddr_base     = 0x60000000;

constexpr std::uint32_t expected_id           = 0x4d435301;
constexpr std::uint32_t expected_version_4cu  = 0x00010004;
constexpr std::uint32_t expected_caps_4cu     = 0x0004000f;
constexpr std::uint32_t expected_loader_id    = 0x4c445231;
constexpr std::uint32_t expected_done_status  = 0x00000f06; // cu_done[3:0]=0xF, enabled=1, halted=1, busy=0

// 6-instruction 16-thread parallel sentinel program:
//   0x00: LUI  x1, 0x60000      (0x600000b7)
//   0x04: SLLI x2, x3, 2        (0x00219113)
//   0x08: ADD  x1, x1, x2       (0x002080b3)
//   0x0c: ADDI x4, x3, 0x500    (0x50018213)
//   0x10: SW   x4, 0(x1)        (0x0040a023)
//   0x14: HALT                  (0x0000302b)
inline constexpr std::array<std::uint32_t, 6> sentinel_16t_program {
    0x600000b7u, 0x00219113u, 0x002080b3u,
    0x50018213u, 0x0040a023u, 0x0000302bu
};

// 24-instruction real Clang CUDA vector_add.cu -> PTX32 -> RV32I kernel:
// Reads parameter block at 0x60000300 (A=0x60000400, B=0x60000500, C=0x60000600, n=16)
// and computes C[tid] = A[tid] + B[tid] across all 16 parallel threads (tid = x3 = 0..15).
inline constexpr std::array<std::uint32_t, 24> cuda_vector_add_16t_program {
    0x60000f37u, 0x300f0f13u, 0x000f2283u, 0x008f2303u,
    0x00030393u, 0x004f2303u, 0x00030413u, 0x00028313u,
    0x00cf2283u, 0x00000493u, 0x00400513u, 0x00018593u,
    0x00249f93u, 0x00bf8633u, 0x02567263u, 0x00261293u,
    0x005384b3u, 0x005403b3u, 0x00530433u, 0x00042283u,
    0x0003a303u, 0x005303b3u, 0x0074a023u, 0x0000302bu
};

// 19-instruction 16-thread Grid-Stride 1D 3-Tap Stencil / Convolution kernel (N=64):
// Reads parameter block at 0x60000310 (IN=0x60000700, OUT=0x60000900, N=64).
// Each thread tid = x3 (0..15) loops over i = tid, tid+16, tid+32, tid+48 (4 iterations/thread)
// computing OUT[i] = IN[i] + 2 * IN[i+1] + IN[i+2].
// Retires 6 + 4 * 12 + 1 = 55 instructions per CU (220 total across 4 CUs),
// issuing 16 * 4 * 3 + 4 * 3 = 204 AXI4 loads and 64 AXI4 stores.
inline constexpr std::array<std::uint32_t, 19> stencil_3tap_64_program {
    0x600000b7u, 0x31008293u, 0x0002a303u, 0x0042a383u,
    0x0082a403u, 0x00018493u, 0x00249513u, 0x00a305b3u,
    0x0005a603u, 0x0045a683u, 0x0085a703u, 0x00169693u,
    0x00d607b3u, 0x00e787b3u, 0x00a38833u, 0x00f82023u,
    0x01048493u, 0xfc84cae3u, 0x0000302bu
};

// 26-instruction 16-thread Nested-Loop 4-Round XORShift32 + Golden-Ratio Hash kernel (N=64):
// Reads parameter block at 0x60000320 (IN=0x60000B00, OUT=0x60000D00, ROUNDS=4, K=0x9E3779B9).
// Outer loop: 4 grid-stride iterations per thread (i = tid, tid+16, tid+32, tid+48).
// Inner loop: 4 rounds of XORShift32 (x ^= x << 13; x ^= x >> 17; x ^= x << 5; x += 0x9E3779B9).
// Retires 7 + 4 * (4 + 4 * 9 + 5) + 1 = 188 instructions per CU (752 total across 4 CUs).
inline constexpr std::array<std::uint32_t, 26> xorshift_hash_64_program {
    0x600000b7u, 0x32008293u, 0x0002a303u, 0x0042a383u,
    0x0082a403u, 0x00c2a483u, 0x00018513u, 0x00251593u,
    0x00b30633u, 0x00062683u, 0x00000713u, 0x00d69793u,
    0x00f6c6b3u, 0x0116d793u, 0x00f6c6b3u, 0x00569793u,
    0x00f6c6b3u, 0x009686b3u, 0x00170713u, 0xfe8740e3u,
    0x00b38833u, 0x00d82023u, 0x01050513u, 0x04000893u,
    0xfb154ee3u, 0x0000302bu
};

constexpr std::uint32_t xorshift_golden_const = 0x9e3779b9u;

inline constexpr std::uint32_t computeXorShiftHash(std::uint32_t v, unsigned rounds = 4) noexcept {
    for (unsigned r = 0; r < rounds; ++r) {
        v ^= (v << 13);
        v ^= (v >> 17);
        v ^= (v << 5);
        v += xorshift_golden_const;
    }
    return v;
}

struct Options {
    int control_fd = -1;
    int ddr_fd = -1;
    unsigned timeout_ms = 0;
    std::uint32_t poll_budget = 0;
};

Options parseOptions(int argc, const char* const* argv);

struct SubtestResult {
    const char* name = "none";
    bool ok = false;
    std::uint32_t status = 0;
    std::uint32_t pending = 0;
    std::uint32_t polls = 0;
    std::uint16_t snapshot_sequence = 0;
    std::uint64_t total_retired = 0;
    std::uint32_t verified_words = 16;
    std::array<std::uint32_t, 4> cu_retired {};
    std::array<std::uint32_t, 4> cu_status {};
    std::array<std::uint32_t, 16> expected {};
    std::array<std::uint32_t, 16> actual {};
};

struct Result {
    bool ok = false;
    bool gpu_may_be_running = false;
    const char* phase = "arguments";
    const char* error = "none";
    modular_runtime::Diagnostic diagnostic {};
    std::uint32_t observed_id = 0;
    std::uint32_t observed_version = 0;
    std::uint32_t observed_caps = 0;
    std::uint32_t observed_loader_id = 0;
    std::vector<modular_sentinel::SessionRecord> sessions;
    SubtestResult test1_sentinel {"sentinel_16t"};
    SubtestResult test2_cuda_vector_add {"cuda_vector_add_16t"};
    SubtestResult test3_stencil_64 {"stencil_3tap_64"};
    SubtestResult test4_xorshift_hash_64 {"xorshift_hash_64"};
};

Result run(std::uint32_t poll_budget, const modular_sentinel::Factory& factory);
std::string json(const Result& result);

} // namespace modular_multi_cu

#endif
