#ifndef RISCV_GPGPU_MODULAR_BOARD_SENTINEL_H
#define RISCV_GPGPU_MODULAR_BOARD_SENTINEL_H

#include "modular_runtime.h"

#include <array>
#include <functional>
#include <istream>
#include <memory>
#include <string>
#include <vector>

namespace modular_sentinel {
constexpr std::uint64_t control_base = 0xa0000000, ddr_base = 0x60000000;
inline constexpr std::array<std::uint32_t, 7> expected_image {
    0x00001537, 0x12350513, 0x600005b7, 0x00a5a023,
    0x0005a503, 0x00a5a223, 0x0000302b};
struct Options {
    int control_fd = -1, ddr_fd = -1;
    std::string image;
    unsigned timeout_ms = 0;
    std::uint32_t poll_budget = 0;
};
Options parseOptions(int argc, const char* const* argv);
std::vector<std::uint32_t> parseImage(std::istream& input);
// Pure descriptor-policy seam; callers supply F_GETFL and S_ISCHR results.
bool descriptorAccepted(int flags, bool character_device, bool ddr) noexcept;

// Unit seam ONLY: the executable always constructs physical supervised sessions.
// A factory MUST return a fresh session and MUST NOT retain a live supervisor.
class Session : public modular_runtime::Transport {
public:
    virtual long workerPid() const noexcept = 0;
    virtual bool uncertain() const noexcept = 0;
};
enum class Space { Control, Ddr };
using Factory = std::function<std::unique_ptr<Session>(Space)>;
struct SessionRecord {
    const char* phase = "none";
    long worker_pid = -1;
    bool uncertain = false, may_have_outstanding = false;
    std::uint64_t reads = 0, writes = 0, suppressed_irq_clears = 0;
    // Cached most-recent reads only; mask indexes ID/version/caps/loader ID,
    // status/pending/ACK/loader status/entry/words. Never extra fault reads.
    unsigned observed_mask = 0;
    std::array<std::uint32_t, 10> observed {};
};
struct Result {
    bool ok = false, gpu_may_be_running = false;
    const char* phase = "image", *error = "none";
    int runtime_error = -1;
    modular_runtime::Diagnostic diagnostic {};
    std::vector<SessionRecord> sessions;
    modular_runtime::Completion completion {};
    modular_runtime::Snapshot snapshot {};
    bool completion_valid = false, snapshot_valid = false;
    std::array<std::uint32_t, 2> poison {}, memory {};
    unsigned poison_valid_mask = 0, memory_valid_mask = 0;
};
Result run(const std::vector<std::uint32_t>& image, std::uint32_t poll_budget,
           const Factory& factory);
std::string json(const Result& result);
} // namespace modular_sentinel
#endif