#ifndef RISCV_GPGPU_MODULAR_CUDA_LAUNCH_H
#define RISCV_GPGPU_MODULAR_CUDA_LAUNCH_H

#include "modular_board_sentinel.h"

#include <array>
#include <cstdint>
#include <string>
#include <vector>

namespace modular_cuda_launch {

constexpr std::uint64_t control_base = 0xa0000000ULL;
constexpr std::uint64_t ddr_base     = 0x60000000ULL;
constexpr std::size_t   ddr_window   = 0x00100000ULL; // 1 MiB mapped DDR window

constexpr std::uint32_t expected_id           = 0x4d435301u;
constexpr std::uint32_t expected_version_4cu  = 0x00010004u;
constexpr std::uint32_t expected_caps_4cu     = 0x0004000fu;
constexpr std::uint32_t expected_loader_id    = 0x4c445231u;
constexpr std::uint32_t expected_done_status  = 0x00000f06u;

struct MemoryWriteBlock {
    std::uint64_t address = 0;
    std::vector<std::uint32_t> words;
};

struct MemoryReadRegion {
    std::string label;
    std::uint64_t address = 0;
    std::uint32_t word_count = 0;
    std::vector<std::uint32_t> expected; // Optional host golden reference
};

struct LaunchSpec {
    std::string kernel_name = "cuda_kernel";
    std::vector<std::uint32_t> program_words;
    std::uint64_t param_base = 0x60000300ULL;
    std::vector<std::uint32_t> param_words;
    std::vector<MemoryWriteBlock> writes;
    std::vector<MemoryReadRegion> reads;
    std::vector<std::uint32_t> thread_Group_bases {0u}; // One or more 16-thread block launches (base tid = 0, 16, 32...)
    std::uint32_t active_mask = 15u;
};

struct ReadbackResult {
    std::string label;
    std::uint64_t address = 0;
    std::vector<std::uint32_t> actual;
    std::vector<std::uint32_t> expected;
    bool verified = false;
    bool match = true;
    std::uint32_t mismatch_count = 0;
};

struct BlockLaunchRecord {
    std::uint32_t block_index = 0;
    std::uint32_t thread_base = 0;
    std::uint32_t status = 0;
    std::uint32_t pending = 0;
    std::uint32_t polls = 0;
    std::uint16_t snapshot_sequence = 0;
    std::uint64_t total_retired = 0;
    std::array<std::uint32_t, 4> cu_retired {};
    std::array<std::uint32_t, 4> cu_status {};
};

struct Result {
    bool ok = false;
    bool gpu_may_be_running = false;
    const char* phase = "arguments";
    const char* error = "none";
    std::string kernel_name = "cuda_kernel";
    modular_runtime::Diagnostic diagnostic {};
    std::uint32_t observed_id = 0;
    std::uint32_t observed_version = 0;
    std::uint32_t observed_caps = 0;
    std::uint32_t observed_loader_id = 0;
    std::uint32_t program_word_count = 0;
    std::uint64_t total_retired_all_blocks = 0;
    std::uint32_t total_polls_all_blocks = 0;
    std::vector<modular_sentinel::SessionRecord> sessions;
    std::vector<BlockLaunchRecord> block_launches;
    std::vector<ReadbackResult> readbacks;
};

struct Options {
    int control_fd = -1;
    int ddr_fd = -1;
    unsigned timeout_ms = 0;
    std::uint32_t poll_budget = 0;
    std::string spec_path;
};

Options parseOptions(int argc, const char* const* argv);
LaunchSpec parseSpecFile(const std::string& path);
Result run(const LaunchSpec& spec, std::uint32_t poll_budget, const modular_sentinel::Factory& factory);
std::string json(const Result& result);

} // namespace modular_cuda_launch

#endif
