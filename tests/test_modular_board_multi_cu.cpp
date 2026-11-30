#include "modular_board_multi_cu.h"

#include <cassert>
#include <cstdio>
#include <cstring>
#include <map>
#include <stdexcept>

namespace {
using modular_sentinel::Session;
using modular_sentinel::Space;

struct MockHardware {
    std::uint32_t status = 0;
    std::uint32_t pending = 0;
    std::uint32_t ack = 0;
    std::uint32_t enabled = 0;
    std::uint32_t pc_lo = 0, pc_hi = 0, work = 0;
    std::uint32_t snap_lo = 0, snap_hi = 0, snap_seq = 0;
    std::uint32_t cfg_cu = 0, cfg_lane = 0, cfg_reg = 0, cfg_data = 0;
    std::uint32_t loader_status = 0, loader_entry = 0, loader_words = 0;
    std::uint32_t stage_addr = 0, stage_data = 0, stage_count = 0;
    std::array<std::uint32_t, 4> cu_retired {};
    std::array<std::uint32_t, 4> cu_status {};
    std::array<std::array<std::uint32_t, 4>, 4> x3 {};
    std::vector<std::uint32_t> program;
    std::map<std::uint64_t, std::uint32_t> ddr;
};

class MockSession final : public Session {
    MockHardware& hw_;
    Space space_;
public:
    MockSession(MockHardware& hw, Space space) : hw_(hw), space_(space) {}
    long workerPid() const noexcept override { return 4004; }
    bool uncertain() const noexcept override { return false; }
    bool mayHaveOutstanding() const noexcept override { return false; }

    modular_runtime::Read32 read32(std::uint64_t address) noexcept override {
        if (space_ == Space::Ddr) {
            auto it = hw_.ddr.find(address);
            return {it != hw_.ddr.end() ? it->second : 0u, 0};
        }
        const auto off = static_cast<std::uint32_t>(address - modular_multi_cu::control_base);
        switch (off) {
            case 0x00: return {modular_multi_cu::expected_id, 0};
            case 0x04: return {modular_multi_cu::expected_version_4cu, 0};
            case 0x08: return {modular_multi_cu::expected_caps_4cu, 0};
            case 0x0c: return {hw_.status, 0};
            case 0x10: return {hw_.enabled, 0};
            case 0x18: return {hw_.ack, 0};
            case 0x20: return {hw_.pending, 0};
            case 0x24: return {hw_.pc_lo, 0};
            case 0x28: return {hw_.pc_hi, 0};
            case 0x2c: return {hw_.work, 0};
            case 0x30: return {hw_.snap_lo, 0};
            case 0x34: return {hw_.snap_hi, 0};
            case 0x38: return {hw_.snap_seq, 0};
            case 0x40: return {hw_.cfg_cu, 0};
            case 0x44: return {hw_.cfg_lane, 0};
            case 0x48: return {hw_.cfg_reg, 0};
            case 0x4c: return {hw_.cfg_data, 0};
            case 0x50: return {0u, 0};
            case 0x60: case 0x64: case 0x68: case 0x6c:
                return {hw_.cu_status[(off - 0x60) / 4], 0};
            case 0x70: case 0x74: case 0x78: case 0x7c:
                return {hw_.cu_retired[(off - 0x70) / 4], 0};
            case 0x100: return {modular_multi_cu::expected_loader_id, 0};
            case 0x104: return {hw_.loader_status, 0};
            case 0x108: return {hw_.loader_entry, 0};
            case 0x10c: return {hw_.loader_words, 0};
            case 0x110: return {hw_.stage_addr, 0};
            case 0x114: return {hw_.stage_data, 0};
            case 0x118: return {hw_.stage_count, 0};
            default: return {0, 3};
        }
    }

    std::uint8_t write32(std::uint64_t address, std::uint32_t value, std::uint8_t) noexcept override {
        if (space_ == Space::Ddr) {
            hw_.ddr[address] = value;
            return 0;
        }
        const auto off = static_cast<std::uint32_t>(address - modular_multi_cu::control_base);
        switch (off) {
            case 0x10: hw_.enabled = value & 1u; return 0;
            case 0x14: {
                const auto seq = value >> 16;
                const auto op = value & 0xffu;
                if (seq == 0u || seq == (hw_.ack >> 16)) {
                    hw_.pending |= 4u;
                    return 2; // SLVERR just like RTL modular_multi_core_adapter.v
                }
                hw_.ack = seq << 16;
                if (op == 1u) { // START
                    hw_.status = modular_multi_cu::expected_done_status;
                    hw_.pending |= 1u;
                    const auto words = static_cast<std::uint32_t>(hw_.program.size());
                    for (unsigned cu = 0; cu < 4; ++cu) {
                        hw_.cu_status[cu] = 0x10f02u;
                        if (words == 6u) {
                            hw_.cu_retired[cu] = 6u;
                        } else if (words == 24u) {
                            hw_.cu_retired[cu] = 24u;
                        } else if (words == 19u) {
                            hw_.cu_retired[cu] = 55u;
                        } else if (words == 26u) {
                            hw_.cu_retired[cu] = 188u;
                        }
                        for (unsigned lane = 0; lane < 4; ++lane) {
                            const auto tid = hw_.x3[cu][lane];
                            if (words == 6u) {
                                hw_.ddr[modular_multi_cu::ddr_base + tid * 4u] = 0x500u + tid;
                            } else if (words == 24u) {
                                const auto a_ptr = hw_.ddr[modular_multi_cu::ddr_base + 0x300u];
                                const auto b_ptr = hw_.ddr[modular_multi_cu::ddr_base + 0x304u];
                                const auto c_ptr = hw_.ddr[modular_multi_cu::ddr_base + 0x308u];
                                const auto n     = hw_.ddr[modular_multi_cu::ddr_base + 0x30cu];
                                if (tid < n) {
                                    hw_.ddr[c_ptr + tid * 4u] =
                                        hw_.ddr[a_ptr + tid * 4u] + hw_.ddr[b_ptr + tid * 4u];
                                }
                            } else if (words == 19u) {
                                const auto in_ptr  = hw_.ddr[modular_multi_cu::ddr_base + 0x310u];
                                const auto out_ptr = hw_.ddr[modular_multi_cu::ddr_base + 0x314u];
                                const auto n       = hw_.ddr[modular_multi_cu::ddr_base + 0x318u];
                                for (std::uint32_t i = tid; i < n; i += 16u) {
                                    const auto v0 = hw_.ddr[in_ptr + i * 4u];
                                    const auto v1 = hw_.ddr[in_ptr + (i + 1u) * 4u];
                                    const auto v2 = hw_.ddr[in_ptr + (i + 2u) * 4u];
                                    hw_.ddr[out_ptr + i * 4u] = v0 + 2u * v1 + v2;
                                }
                            } else if (words == 26u) {
                                const auto in_ptr  = hw_.ddr[modular_multi_cu::ddr_base + 0x320u];
                                const auto out_ptr = hw_.ddr[modular_multi_cu::ddr_base + 0x324u];
                                const auto rounds  = hw_.ddr[modular_multi_cu::ddr_base + 0x328u];
                                for (std::uint32_t i = tid; i < 64u; i += 16u) {
                                    const auto v = hw_.ddr[in_ptr + i * 4u];
                                    hw_.ddr[out_ptr + i * 4u] =
                                        modular_multi_cu::computeXorShiftHash(v, rounds);
                                }
                            }
                        }
                    }
                } else if (op == 5u) { // SOFTRESET
                    hw_.status = 0;
                    hw_.pending = 0;
                    hw_.enabled = 0;
                    hw_.pc_lo = hw_.pc_hi = hw_.work = 0;
                    hw_.snap_lo = hw_.snap_hi = hw_.snap_seq = 0;
                    hw_.cu_retired = {};
                    hw_.cu_status = {};
                } else if (op == 6u) { // SNAPSHOT
                    hw_.snap_seq = seq;
                    hw_.snap_lo = hw_.cu_retired[0] + hw_.cu_retired[1] + hw_.cu_retired[2] + hw_.cu_retired[3];
                    hw_.snap_hi = 0;
                    hw_.pending |= 8u;
                }
                return 0;
            }
            case 0x24: hw_.pc_lo = value; return 0;
            case 0x28: hw_.pc_hi = value; return 0;
            case 0x2c: hw_.work = value; return 0;
            case 0x40: hw_.cfg_cu = value & 3u; return 0;
            case 0x44: hw_.cfg_lane = value & 3u; return 0;
            case 0x48: hw_.cfg_reg = value & 0x1fu; return 0;
            case 0x4c:
                hw_.cfg_data = value;
                if (hw_.cfg_reg == 3u) hw_.x3[hw_.cfg_cu][hw_.cfg_lane] = value;
                return 0;
            case 0x50:
                for (unsigned cu = 0; cu < 4; ++cu)
                    for (unsigned lane = 0; lane < 4; ++lane)
                        hw_.x3[cu][lane] = value + cu * 4u + lane;
                return 0;
            case 0x110: hw_.stage_addr = value; return 0;
            case 0x114: hw_.stage_data = value; return 0;
            case 0x118: hw_.stage_count = value; return 0;
            case 0x11c:
                if (value == 0u) {
                    hw_.loader_status = 0;
                    hw_.program.clear();
                } else if (value == 1u) {
                    hw_.program.push_back(hw_.stage_data);
                } else if (value == 2u) {
                    hw_.loader_status = 1u;
                    hw_.loader_entry = hw_.stage_addr;
                    hw_.loader_words = hw_.stage_count;
                }
                return 0;
            default: return 3;
        }
    }
};

} // namespace

int main() {
    // 1. Test CLI parser
    {
        const char* argv[] {
            "modular_board_multi_cu",
            "--control-fd", "3",
            "--ddr-fd", "4",
            "--timeout-ms", "500",
            "--poll-budget", "10000"
        };
        const auto o = modular_multi_cu::parseOptions(9, argv);
        assert(o.control_fd == 3 && o.ddr_fd == 4 && o.timeout_ms == 500 && o.poll_budget == 10000);
    }

    // 2. Test full 4-CU (16-thread) sentinel + CUDA vector_add flow across two consecutive runs
    MockHardware hw;
    for (int run_idx = 0; run_idx < 2; ++run_idx) {
        const auto r = modular_multi_cu::run(1000, [&](Space s) {
            return std::make_unique<MockSession>(hw, s);
        });
        assert(r.ok);
        assert(std::strcmp(r.phase, "complete") == 0);
        assert(r.test1_sentinel.ok && r.test1_sentinel.total_retired == 24);
        assert(r.test2_cuda_vector_add.ok && r.test2_cuda_vector_add.total_retired == 96);
        assert(r.test3_stencil_64.ok && r.test3_stencil_64.total_retired == 220 &&
               r.test3_stencil_64.verified_words == 64);
        assert(r.test4_xorshift_hash_64.ok && r.test4_xorshift_hash_64.total_retired == 752 &&
               r.test4_xorshift_hash_64.verified_words == 64);
        for (unsigned tid = 0; tid < 16; ++tid) {
            assert(r.test1_sentinel.actual[tid] == 0x500u + tid);
            assert(r.test2_cuda_vector_add.actual[tid] == 3000u + tid * 10u);
            assert(r.test3_stencil_64.actual[tid] == r.test3_stencil_64.expected[tid]);
            assert(r.test4_xorshift_hash_64.actual[tid] == r.test4_xorshift_hash_64.expected[tid]);
        }
        const auto out = modular_multi_cu::json(r);
        assert(out.find("\"result\":\"PASS\"") != std::string::npos);
        assert(out.find("\"architecture\":\"4_CU_4_LANE_16_THREADS\"") != std::string::npos);
        assert(out.find("\"test3_stencil_64\":") != std::string::npos);
        assert(out.find("\"test4_xorshift_hash_64\":") != std::string::npos);
    }
    std::puts("MODULAR_BOARD_MULTI_CU_MOCK_PASS");
    return 0;
}
