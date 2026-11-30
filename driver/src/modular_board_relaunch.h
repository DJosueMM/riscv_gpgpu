#ifndef RISCV_GPGPU_MODULAR_BOARD_RELAUNCH_H
#define RISCV_GPGPU_MODULAR_BOARD_RELAUNCH_H

#include "modular_board_sentinel.h"

namespace modular_relaunch {
// Physical entrypoint uses only supervised sessions; Factory is an offline seam.
using modular_sentinel::Factory;
struct Result : modular_sentinel::Result {
    modular_runtime::Discovery initial {}, reset {};
    bool initial_valid = false, reset_valid = false;
    modular_runtime::Snapshot old_snapshot {};
    std::uint32_t old_snapshot_before = 0, old_snapshot_after = 0;
    unsigned old_snapshot_mask = 0, old_memory_mask = 0;
    std::array<std::uint32_t, 2> old_memory {};
    std::uint32_t initial_enabled = 0, reset_enabled = 0;
    bool initial_enabled_valid = false, reset_enabled_valid = false;
};
Result run(const std::vector<std::uint32_t>& image, std::uint32_t poll_budget,
           const Factory& factory);
std::string json(const Result& result);
} // namespace modular_relaunch
#endif