#ifndef MODULAR_BOARD_LANE_H
#define MODULAR_BOARD_LANE_H
#include "modular_board_sentinel.h"

// Mask-only fallback: the deployed core has no lane-ID register/instruction.
namespace modular_lane {
inline constexpr std::array<unsigned, 7> masks {1, 2, 4, 8, 5, 10, 15};
// LUI x11,0x60000; ADDI x11,x11,256; ADDI x10,x0,0x321;
// SW x10,0(x11); LW x12,0(x11); ADDI x12,x12,1;
// SW x12,64(x11); custom HALT. All active lanes use the SAME addresses.
inline constexpr std::array<std::uint32_t, 8> program {
    0x600005b7, 0x10058593, 0x32100513, 0x00a5a023,
    0x0005a603, 0x00160613, 0x04c5a023, 0x0000302b};
inline constexpr std::array<unsigned, 14> offsets {
    0, 4, 0xfc, 0x110, 0x13c, 0x150,
    0x100, 0x104, 0x108, 0x10c, 0x140, 0x144, 0x148, 0x14c};
inline constexpr std::uint32_t poison(unsigned run, unsigned slot) {
    return 0xd0000000u | (run << 16) | (slot * 0x101u);
}
inline constexpr std::uint32_t expected(unsigned run, unsigned slot) {
    return slot < 2 ? 0x1123u : slot == 6 ? 0x321u :
        slot == 10 ? 0x322u : poison(run, slot);
}
struct Run {
    unsigned mask = 0;
    bool ok = false, completion_valid = false, snapshot_valid = false;
    const char* phase = "reset_boundary";
    modular_runtime::Diagnostic diagnostic {};
    modular_runtime::Completion completion {};
    modular_runtime::Snapshot snapshot {};
    std::array<std::uint32_t, 14> expected {}, actual {}, poisoned {};
    unsigned actual_valid = 0, poison_valid = 0;
};
struct Result : modular_sentinel::Result {
    std::vector<Run> runs;
    modular_runtime::Discovery initial {};
    bool initial_valid = false;
    modular_runtime::Snapshot old_snapshot {};
    unsigned old_snapshot_mask = 0, old_memory_mask = 0;
    std::array<std::uint32_t, 2> old_memory {};
};
// Exactly four option/value pairs, no image/mapping/bypass options. Reuses the
// established unsigned-number, descriptor distinctness and bounds parser.
modular_sentinel::Options parseOptions(int argc, const char* const* argv);
Result run(std::uint32_t poll_budget, const modular_sentinel::Factory& factory);
std::string json(const Result& result);
}
#endif