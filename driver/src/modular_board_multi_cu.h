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
};

Result run(std::uint32_t poll_budget, const modular_sentinel::Factory& factory);
std::string json(const Result& result);

} // namespace modular_multi_cu

#endif
