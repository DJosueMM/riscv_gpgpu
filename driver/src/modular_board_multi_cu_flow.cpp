#include "modular_board_multi_cu.h"
#include "../../software/common/modular_csr_offsets.h"

#include <charconv>
#include <climits>
#include <sstream>
#include <stdexcept>
#include <string_view>

namespace modular_multi_cu {
namespace {
using modular_sentinel::Session;
using modular_sentinel::SessionRecord;
using modular_sentinel::Space;

struct Stop { const char* reason; };

std::uint64_t parseNumber(std::string_view text) {
    int base = 10;
    if (text.size() > 2 && text.substr(0, 2) == "0x") {
        base = 16;
        text.remove_prefix(2);
    }
    std::uint64_t value = 0;
    const auto p = std::from_chars(text.data(), text.data() + text.size(), value, base);
    if (text.empty() || p.ec != std::errc{} || p.ptr != text.data() + text.size())
        throw std::invalid_argument("invalid unsigned integer");
    return value;
}

class Guard final {
public:
    Guard(Session& s, SessionRecord& rec, Result& r, Space space)
        : session_(s), record_(rec), result_(r), space_(space) {}

    std::uint32_t read32(std::uint64_t address) {
        ++record_.reads;
        result_.diagnostic.last_address = address;
        const auto v = session_.read32(address);
        capture(v.error);
        if (v.error) throw Stop{"transport_failure"};
        if (space_ == Space::Control) {
            constexpr unsigned offsets[] {0, 4, 8, 0x100, 0xc, 0x20, 0x18, 0x104, 0x108, 0x10c};
            for (unsigned i = 0; i < 10; ++i) {
                if (address == control_base + offsets[i]) {
                    record_.observed[i] = v.data;
                    record_.observed_mask |= 1u << i;
                }
            }
            if (address == control_base + 0x0c) {
                result_.diagnostic.status = v.data;
                result_.diagnostic.status_valid = true;
            } else if (address == control_base + 0x20) {
                result_.diagnostic.pending = v.data;
                result_.diagnostic.pending_valid = true;
            } else if (address == control_base + 0x18) {
                result_.diagnostic.ack = v.data;
                result_.diagnostic.ack_valid = true;
            }
        }
        return v.data;
    }

    void write32(std::uint64_t address, std::uint32_t value, std::uint8_t strobes = 15) {
        ++record_.writes;
        result_.diagnostic.last_address = address;
        const auto error = session_.write32(address, value, strobes);
        capture(error);
        if (error) throw Stop{"transport_failure"};
    }

    void checkedWrite32(std::uint64_t address, std::uint32_t value) {
        write32(address, value, 15);
        if (read32(address) != value) throw Stop{"readback_mismatch"};
    }

private:
    void capture(std::uint8_t error) noexcept {
        result_.diagnostic.transport_error = error;
        if (error) {
            result_.diagnostic.uncertain = true;
            result_.diagnostic.may_have_outstanding |= session_.mayHaveOutstanding();
        }
    }
    Session& session_;
    SessionRecord& record_;
    Result& result_;
    Space space_;
};

void discover4Cu(Guard& g, Result& r, std::uint32_t expected_status,
                 std::uint32_t expected_pending, std::uint16_t expected_seq) {
    r.observed_id        = g.read32(control_base + 0x00);
    r.observed_version   = g.read32(control_base + 0x04);
    r.observed_caps      = g.read32(control_base + 0x08);
    r.observed_loader_id = g.read32(control_base + 0x100);
    if (r.observed_id != expected_id ||
        r.observed_version != expected_version_4cu ||
        r.observed_caps != expected_caps_4cu ||
        r.observed_loader_id != expected_loader_id) {
        throw Stop{"identity_mismatch_4cu"};
    }
    const auto status  = g.read32(control_base + 0x0c);
    const auto pending = g.read32(control_base + 0x20);
    const auto ack     = g.read32(control_base + 0x18);
    const auto loader  = g.read32(control_base + 0x104);
    if ((status & 1u) != 0 || (loader & 2u) != 0) throw Stop{"engine_busy"};
    if (status != expected_status || pending != expected_pending)
        throw Stop{"boundary_status_mismatch"};
    if (ack != (std::uint32_t(expected_seq) << 16))
        throw Stop{"ack_sequence_mismatch"};
}

void issueCommand(Guard& g, std::uint16_t seq, std::uint8_t opcode) {
    g.write32(control_base + 0x14, (std::uint32_t(seq) << 16) | opcode);
    const auto ack = g.read32(control_base + 0x18);
    if (ack != (std::uint32_t(seq) << 16))
        throw Stop{"command_ack_rejected"};
}

template <std::size_t N>
void loadProgram(Guard& g, const std::array<std::uint32_t, N>& prog) {
    g.write32(control_base + 0x11c, 0); // BEGIN
    if ((g.read32(control_base + 0x104) & 1u) != 0)
        throw Stop{"loader_begin_did_not_unseal"};
    for (std::size_t i = 0; i < N; ++i) {
        g.checkedWrite32(control_base + 0x110, static_cast<std::uint32_t>(i * 4));
        g.checkedWrite32(control_base + 0x114, prog[i]);
        g.write32(control_base + 0x11c, 1); // WRITE
    }
    g.checkedWrite32(control_base + 0x110, 0);
    g.checkedWrite32(control_base + 0x118, static_cast<std::uint32_t>(N));
    g.write32(control_base + 0x11c, 2); // COMMIT
    if (g.read32(control_base + 0x104) != 1u ||
        g.read32(control_base + 0x108) != 0u ||
        g.read32(control_base + 0x10c) != static_cast<std::uint32_t>(N)) {
        throw Stop{"loader_commit_metadata_mismatch"};
    }
}

void waitCompletion(Guard& g, std::uint32_t poll_budget, SubtestResult& sub) {
    for (std::uint32_t p = 0; p < poll_budget; ++p) {
        const auto s1 = g.read32(control_base + 0x0c);
        const auto pending = g.read32(control_base + 0x20);
        const auto s2 = g.read32(control_base + 0x0c);
        if (s1 != s2) continue;
        if ((pending & (MODULAR_CSR_IRQ_FAULT | MODULAR_CSR_IRQ_REJECTED)) != 0 ||
            (s2 & 0xF000u) != 0) {
            throw Stop{"engine_fault_or_rejection"};
        }
        if ((pending & MODULAR_CSR_IRQ_DONE) != 0 && s2 == expected_done_status) {
            sub.status = s2;
            sub.pending = pending;
            sub.polls = p + 1;
            return;
        }
    }
    throw Stop{"poll_timeout"};
}

} // namespace

Options parseOptions(int argc, const char* const* argv) {
    if (argc != 9)
        throw std::invalid_argument("four explicit options required: --control-fd --ddr-fd --timeout-ms --poll-budget");
    constexpr std::array<std::string_view, 4> names {
        "--control-fd", "--ddr-fd", "--timeout-ms", "--poll-budget"
    };
    Options o;
    unsigned seen = 0;
    for (int i = 1; i < argc; i += 2) {
        unsigned idx = 0;
        while (idx < names.size() && names[idx] != argv[i]) ++idx;
        if (idx == names.size() || (seen & (1u << idx)))
            throw std::invalid_argument("unknown or duplicate option");
        seen |= 1u << idx;
        const auto val = parseNumber(argv[i + 1]);
        if (idx == 0 || idx == 1) {
            if (val > INT_MAX) throw std::invalid_argument("fd out of range");
            (idx == 0 ? o.control_fd : o.ddr_fd) = static_cast<int>(val);
        } else if (idx == 2) {
            if (!val || val > 1000) throw std::invalid_argument("timeout must be 1..1000 ms");
            o.timeout_ms = static_cast<unsigned>(val);
        } else {
            if (!val || val > modular_runtime::Runtime::max_poll_budget)
                throw std::invalid_argument("poll budget must be 1..1000000");
            o.poll_budget = static_cast<std::uint32_t>(val);
        }
    }
    if (o.control_fd == o.ddr_fd)
        throw std::invalid_argument("control and DDR descriptors must differ");
    return o;
}

Result run(std::uint32_t poll_budget, const modular_sentinel::Factory& factory) {
    Result r;
    try {
        if (!poll_budget || poll_budget > modular_runtime::Runtime::max_poll_budget)
            throw Stop{"invalid_poll_budget"};

        auto session = [&](Space space, const char* phase, const auto& action) {
            r.phase = phase;
            r.sessions.push_back({});
            auto& record = r.sessions.back();
            record.phase = phase;
            auto s = factory(space);
            if (!s) throw Stop{"session_construction_failed"};
            record.worker_pid = s->workerPid();
            Guard g(*s, record, r, space);
            auto capture = [&] {
                record.uncertain = s->uncertain();
                record.may_have_outstanding = s->mayHaveOutstanding();
                r.diagnostic.uncertain |= record.uncertain;
                r.diagnostic.may_have_outstanding |= record.may_have_outstanding;
            };
            try {
                action(g);
                capture();
                if (record.uncertain || record.may_have_outstanding)
                    throw Stop{"session_uncertain"};
            } catch (...) {
                capture();
                throw;
            }
        };

        for (unsigned tid = 0; tid < 16; ++tid) {
            r.test1_sentinel.expected[tid] = 0x500u + tid;
            r.test2_cuda_vector_add.expected[tid] = 3000u + tid * 10u;
            const auto i0 = tid;
            r.test3_stencil_64.expected[tid] =
                (100u + i0 * 5u + (i0 & 3u)) +
                2u * (100u + (i0 + 1u) * 5u + ((i0 + 1u) & 3u)) +
                (100u + (i0 + 2u) * 5u + ((i0 + 2u) & 3u));
            r.test4_xorshift_hash_64.expected[tid] =
                computeXorShiftHash(0x13572468u + tid * 0x10001u, 4u);
        }
        r.test3_stencil_64.verified_words = 64u;
        r.test4_xorshift_hash_64.verified_words = 64u;

        std::uint16_t seq = 0u;
        auto nextSeq = [&]() -> std::uint16_t {
            seq = static_cast<std::uint16_t>(seq + 1u);
            if (seq == 0u) seq = 1u;
            return seq;
        };

        // 1. Initial discovery and soft-reset if needed to reach clean idle state
        session(Space::Control, "test1_discovery", [&](Guard& g) {
            r.observed_id        = g.read32(control_base + 0x00);
            r.observed_version   = g.read32(control_base + 0x04);
            r.observed_caps      = g.read32(control_base + 0x08);
            r.observed_loader_id = g.read32(control_base + 0x100);
            if (r.observed_id != expected_id ||
                r.observed_version != expected_version_4cu ||
                r.observed_caps != expected_caps_4cu ||
                r.observed_loader_id != expected_loader_id) {
                throw Stop{"identity_mismatch_4cu"};
            }
            const auto status  = g.read32(control_base + 0x0c);
            const auto pending = g.read32(control_base + 0x20);
            const auto ack     = g.read32(control_base + 0x18);
            const auto loader  = g.read32(control_base + 0x104);
            if ((status & 1u) != 0 || (loader & 2u) != 0) throw Stop{"engine_busy"};
            seq = static_cast<std::uint16_t>(ack >> 16);
            if (status != 0u || pending != 0u) {
                issueCommand(g, nextSeq(), MODULAR_CSR_CMD_SOFTRESET);
            }
            discover4Cu(g, r, 0u, 0u, seq);
        });

        // 2. Poison DDR words 0..15 for Test 1
        session(Space::Ddr, "test1_poison", [&](Guard& g) {
            for (unsigned tid = 0; tid < 16; ++tid) {
                const auto p = 0xdead0000u | tid;
                g.checkedWrite32(ddr_base + tid * 4u, p);
            }
        });

        // 3. Test 1: Load 16-thread sentinel, seed x3 across 4 CUs x 4 lanes, launch, wait, verify CUs
        session(Space::Control, "test1_execute", [&](Guard& g) {
            discover4Cu(g, r, 0u, 0u, seq);
            r.phase = "test1_load";
            loadProgram(g, sentinel_16t_program);
            r.phase = "test1_seed";
            for (unsigned cu = 0; cu < 4; ++cu) {
                g.checkedWrite32(control_base + 0x40, cu);
                g.checkedWrite32(control_base + 0x48, 3u); // x3 (gp)
                for (unsigned lane = 0; lane < 4; ++lane) {
                    g.checkedWrite32(control_base + 0x44, lane);
                    g.checkedWrite32(control_base + 0x4c, cu * 4u + lane);
                }
            }
            r.phase = "test1_start";
            g.checkedWrite32(control_base + 0x24, 0u);
            g.checkedWrite32(control_base + 0x28, 0u);
            g.checkedWrite32(control_base + 0x2c, 15u);
            g.checkedWrite32(control_base + 0x10, 1u);
            r.gpu_may_be_running = true;
            issueCommand(g, nextSeq(), MODULAR_CSR_CMD_START);
            r.phase = "test1_wait";
            waitCompletion(g, poll_budget, r.test1_sentinel);
            r.gpu_may_be_running = false;
            r.phase = "test1_snapshot";
            const auto snap_seq = nextSeq();
            issueCommand(g, snap_seq, MODULAR_CSR_CMD_SNAPSHOT);
            r.test1_sentinel.snapshot_sequence = static_cast<std::uint16_t>(g.read32(control_base + 0x38));
            r.test1_sentinel.total_retired =
                std::uint64_t(g.read32(control_base + 0x30)) |
                (std::uint64_t(g.read32(control_base + 0x34)) << 32);
            if (r.test1_sentinel.snapshot_sequence != snap_seq || r.test1_sentinel.total_retired != 24u)
                throw Stop{"test1_snapshot_mismatch"};
            for (unsigned cu = 0; cu < 4; ++cu) {
                r.test1_sentinel.cu_status[cu]  = g.read32(control_base + 0x60 + cu * 4u);
                r.test1_sentinel.cu_retired[cu] = g.read32(control_base + 0x70 + cu * 4u);
                if (r.test1_sentinel.cu_retired[cu] != 6u)
                    throw Stop{"test1_cu_retired_mismatch"};
            }
        });

        // 4. Verify Test 1 DDR output words 0..15 (0x500..0x50F)
        session(Space::Ddr, "test1_verify_ddr", [&](Guard& g) {
            for (unsigned tid = 0; tid < 16; ++tid) {
                r.test1_sentinel.actual[tid] = g.read32(ddr_base + tid * 4u);
                if (r.test1_sentinel.actual[tid] != r.test1_sentinel.expected[tid])
                    throw Stop{"test1_ddr_mismatch"};
            }
            r.test1_sentinel.ok = true;
        });

        // 5. Soft-reset before Test 2
        session(Space::Control, "test2_reset", [&](Guard& g) {
            discover4Cu(g, r, expected_done_status, 9u, seq);
            issueCommand(g, nextSeq(), MODULAR_CSR_CMD_SOFTRESET);
            discover4Cu(g, r, 0u, 0u, seq);
        });

        // 6. Stage CUDA vector_add parameter block (0x60000300) and A/B/C arrays in DDR
        session(Space::Ddr, "test2_stage_ddr", [&](Guard& g) {
            g.checkedWrite32(ddr_base + 0x300u, 0x60000400u); // A_ptr
            g.checkedWrite32(ddr_base + 0x304u, 0x60000500u); // B_ptr
            g.checkedWrite32(ddr_base + 0x308u, 0x60000600u); // C_ptr
            g.checkedWrite32(ddr_base + 0x30cu, 16u);         // n = 16
            for (unsigned tid = 0; tid < 16; ++tid) {
                g.checkedWrite32(ddr_base + 0x400u + tid * 4u, 1000u + tid * 3u);
                g.checkedWrite32(ddr_base + 0x500u + tid * 4u, 2000u + tid * 7u);
                g.checkedWrite32(ddr_base + 0x600u + tid * 4u, 0xbad00000u | tid);
            }
        });

        // 7. Test 2: Load 24-word compiled CUDA vector_add, CFG_AUTOSEED, launch 16 threads, wait, verify CUs
        session(Space::Control, "test2_execute", [&](Guard& g) {
            discover4Cu(g, r, 0u, 0u, seq);
            r.phase = "test2_load";
            loadProgram(g, cuda_vector_add_16t_program);
            r.phase = "test2_autoseed";
            g.write32(control_base + 0x50, 0u); // CFG_AUTOSEED base=0 -> x3 = 0..15 across 4 CUs x 4 lanes
            if (g.read32(control_base + 0x50) != 0u)
                throw Stop{"autoseed_not_finished"};
            r.phase = "test2_start";
            g.checkedWrite32(control_base + 0x24, 0u);
            g.checkedWrite32(control_base + 0x28, 0u);
            g.checkedWrite32(control_base + 0x2c, 0x000fffffu); // cu_mask=0xF, lane_masks=0xFFFF
            g.checkedWrite32(control_base + 0x10, 1u);
            r.gpu_may_be_running = true;
            issueCommand(g, nextSeq(), MODULAR_CSR_CMD_START);
            r.phase = "test2_wait";
            waitCompletion(g, poll_budget, r.test2_cuda_vector_add);
            r.gpu_may_be_running = false;
            r.phase = "test2_snapshot";
            const auto snap_seq = nextSeq();
            issueCommand(g, snap_seq, MODULAR_CSR_CMD_SNAPSHOT);
            r.test2_cuda_vector_add.snapshot_sequence = static_cast<std::uint16_t>(g.read32(control_base + 0x38));
            r.test2_cuda_vector_add.total_retired =
                std::uint64_t(g.read32(control_base + 0x30)) |
                (std::uint64_t(g.read32(control_base + 0x34)) << 32);
            if (r.test2_cuda_vector_add.snapshot_sequence != snap_seq ||
                r.test2_cuda_vector_add.total_retired != 96u) {
                throw Stop{"test2_snapshot_mismatch"};
            }
            for (unsigned cu = 0; cu < 4; ++cu) {
                r.test2_cuda_vector_add.cu_status[cu]  = g.read32(control_base + 0x60 + cu * 4u);
                r.test2_cuda_vector_add.cu_retired[cu] = g.read32(control_base + 0x70 + cu * 4u);
                if (r.test2_cuda_vector_add.cu_retired[cu] != 24u)
                    throw Stop{"test2_cu_retired_mismatch"};
            }
        });

        // 8. Verify Test 2 DDR output C[0..15] = A[0..15] + B[0..15] at 0x60000600..0x6000063C
        session(Space::Ddr, "test2_verify_ddr", [&](Guard& g) {
            for (unsigned tid = 0; tid < 16; ++tid) {
                r.test2_cuda_vector_add.actual[tid] = g.read32(ddr_base + 0x600u + tid * 4u);
                if (r.test2_cuda_vector_add.actual[tid] != r.test2_cuda_vector_add.expected[tid])
                    throw Stop{"test2_ddr_mismatch"};
            }
            r.test2_cuda_vector_add.ok = true;
        });

        // 9. Soft-reset before Test 3
        session(Space::Control, "test3_reset", [&](Guard& g) {
            discover4Cu(g, r, expected_done_status, 9u, seq);
            issueCommand(g, nextSeq(), MODULAR_CSR_CMD_SOFTRESET);
            discover4Cu(g, r, 0u, 0u, seq);
        });

        // 10. Stage Test 3 (64-element Grid-Stride 1D 3-Tap Stencil) in DDR
        session(Space::Ddr, "test3_stage_ddr", [&](Guard& g) {
            g.checkedWrite32(ddr_base + 0x310u, 0x60000700u); // IN_ptr
            g.checkedWrite32(ddr_base + 0x314u, 0x60000900u); // OUT_ptr
            g.checkedWrite32(ddr_base + 0x318u, 64u);         // N = 64
            for (unsigned i = 0; i < 66; ++i) {
                g.checkedWrite32(ddr_base + 0x700u + i * 4u, 100u + i * 5u + (i & 3u));
            }
            for (unsigned i = 0; i < 64; ++i) {
                g.checkedWrite32(ddr_base + 0x900u + i * 4u, 0xcafe0000u | i);
            }
        });

        // 11. Test 3: Load 19-word Grid-Stride 1D 3-Tap Stencil kernel (55 retired/CU, 220 total)
        session(Space::Control, "test3_execute", [&](Guard& g) {
            discover4Cu(g, r, 0u, 0u, seq);
            r.phase = "test3_load";
            loadProgram(g, stencil_3tap_64_program);
            r.phase = "test3_autoseed";
            g.write32(control_base + 0x50, 0u);
            if (g.read32(control_base + 0x50) != 0u)
                throw Stop{"autoseed_not_finished"};
            r.phase = "test3_start";
            g.checkedWrite32(control_base + 0x24, 0u);
            g.checkedWrite32(control_base + 0x28, 0u);
            g.checkedWrite32(control_base + 0x2c, 0x000fffffu);
            g.checkedWrite32(control_base + 0x10, 1u);
            r.gpu_may_be_running = true;
            issueCommand(g, nextSeq(), MODULAR_CSR_CMD_START);
            r.phase = "test3_wait";
            waitCompletion(g, poll_budget, r.test3_stencil_64);
            r.gpu_may_be_running = false;
            r.phase = "test3_snapshot";
            const auto snap_seq = nextSeq();
            issueCommand(g, snap_seq, MODULAR_CSR_CMD_SNAPSHOT);
            r.test3_stencil_64.snapshot_sequence = static_cast<std::uint16_t>(g.read32(control_base + 0x38));
            r.test3_stencil_64.total_retired =
                std::uint64_t(g.read32(control_base + 0x30)) |
                (std::uint64_t(g.read32(control_base + 0x34)) << 32);
            if (r.test3_stencil_64.snapshot_sequence != snap_seq ||
                r.test3_stencil_64.total_retired != 220u) {
                throw Stop{"test3_snapshot_mismatch"};
            }
            for (unsigned cu = 0; cu < 4; ++cu) {
                r.test3_stencil_64.cu_status[cu]  = g.read32(control_base + 0x60 + cu * 4u);
                r.test3_stencil_64.cu_retired[cu] = g.read32(control_base + 0x70 + cu * 4u);
                if (r.test3_stencil_64.cu_retired[cu] != 55u)
                    throw Stop{"test3_cu_retired_mismatch"};
            }
        });

        // 12. Verify Test 3 DDR output OUT[0..63] at 0x60000900..0x600009FC
        session(Space::Ddr, "test3_verify_ddr", [&](Guard& g) {
            for (unsigned i = 0; i < 64; ++i) {
                const auto val = g.read32(ddr_base + 0x900u + i * 4u);
                if (i < 16) r.test3_stencil_64.actual[i] = val;
                const auto exp =
                    (100u + i * 5u + (i & 3u)) +
                    2u * (100u + (i + 1u) * 5u + ((i + 1u) & 3u)) +
                    (100u + (i + 2u) * 5u + ((i + 2u) & 3u));
                if (val != exp)
                    throw Stop{"test3_ddr_mismatch"};
            }
            r.test3_stencil_64.ok = true;
        });

        // 13. Soft-reset before Test 4
        session(Space::Control, "test4_reset", [&](Guard& g) {
            discover4Cu(g, r, expected_done_status, 9u, seq);
            issueCommand(g, nextSeq(), MODULAR_CSR_CMD_SOFTRESET);
            discover4Cu(g, r, 0u, 0u, seq);
        });

        // 14. Stage Test 4 (64-element Nested-Loop 4-Round XORShift32 + Golden-Ratio Hash) in DDR
        session(Space::Ddr, "test4_stage_ddr", [&](Guard& g) {
            g.checkedWrite32(ddr_base + 0x320u, 0x60000B00u); // IN_ptr
            g.checkedWrite32(ddr_base + 0x324u, 0x60000D00u); // OUT_ptr
            g.checkedWrite32(ddr_base + 0x328u, 4u);          // ROUNDS = 4
            g.checkedWrite32(ddr_base + 0x32Cu, xorshift_golden_const);
            for (unsigned i = 0; i < 64; ++i) {
                g.checkedWrite32(ddr_base + 0xB00u + i * 4u, 0x13572468u + i * 0x10001u);
                g.checkedWrite32(ddr_base + 0xD00u + i * 4u, 0xbeef0000u | i);
            }
        });

        // 15. Test 4: Load 26-word Nested-Loop XORShift32/Hash kernel (188 retired/CU, 752 total)
        session(Space::Control, "test4_execute", [&](Guard& g) {
            discover4Cu(g, r, 0u, 0u, seq);
            r.phase = "test4_load";
            loadProgram(g, xorshift_hash_64_program);
            r.phase = "test4_autoseed";
            g.write32(control_base + 0x50, 0u);
            if (g.read32(control_base + 0x50) != 0u)
                throw Stop{"autoseed_not_finished"};
            r.phase = "test4_start";
            g.checkedWrite32(control_base + 0x24, 0u);
            g.checkedWrite32(control_base + 0x28, 0u);
            g.checkedWrite32(control_base + 0x2c, 0x000fffffu);
            g.checkedWrite32(control_base + 0x10, 1u);
            r.gpu_may_be_running = true;
            issueCommand(g, nextSeq(), MODULAR_CSR_CMD_START);
            r.phase = "test4_wait";
            waitCompletion(g, poll_budget, r.test4_xorshift_hash_64);
            r.gpu_may_be_running = false;
            r.phase = "test4_snapshot";
            const auto snap_seq = nextSeq();
            issueCommand(g, snap_seq, MODULAR_CSR_CMD_SNAPSHOT);
            r.test4_xorshift_hash_64.snapshot_sequence = static_cast<std::uint16_t>(g.read32(control_base + 0x38));
            r.test4_xorshift_hash_64.total_retired =
                std::uint64_t(g.read32(control_base + 0x30)) |
                (std::uint64_t(g.read32(control_base + 0x34)) << 32);
            if (r.test4_xorshift_hash_64.snapshot_sequence != snap_seq ||
                r.test4_xorshift_hash_64.total_retired != 752u) {
                throw Stop{"test4_snapshot_mismatch"};
            }
            for (unsigned cu = 0; cu < 4; ++cu) {
                r.test4_xorshift_hash_64.cu_status[cu]  = g.read32(control_base + 0x60 + cu * 4u);
                r.test4_xorshift_hash_64.cu_retired[cu] = g.read32(control_base + 0x70 + cu * 4u);
                if (r.test4_xorshift_hash_64.cu_retired[cu] != 188u)
                    throw Stop{"test4_cu_retired_mismatch"};
            }
        });

        // 16. Verify Test 4 DDR output OUT[0..63] at 0x60000D00..0x60000DFC
        session(Space::Ddr, "test4_verify_ddr", [&](Guard& g) {
            for (unsigned i = 0; i < 64; ++i) {
                const auto val = g.read32(ddr_base + 0xD00u + i * 4u);
                if (i < 16) r.test4_xorshift_hash_64.actual[i] = val;
                if (val != computeXorShiftHash(0x13572468u + i * 0x10001u, 4u))
                    throw Stop{"test4_ddr_mismatch"};
            }
            r.test4_xorshift_hash_64.ok = true;
        });

        // 17. Final soft-reset so engine returns to clean idle state
        session(Space::Control, "final_reset", [&](Guard& g) {
            discover4Cu(g, r, expected_done_status, 9u, seq);
            issueCommand(g, nextSeq(), MODULAR_CSR_CMD_SOFTRESET);
            discover4Cu(g, r, 0u, 0u, seq);
        });

        r.ok = true;
        r.phase = "complete";
    } catch (const Stop& e) {
        r.error = e.reason;
    } catch (const std::exception&) {
        r.error = "session_construction_failed";
    }
    return r;
}

std::string json(const Result& r) {
    std::ostringstream o;
    auto array = [&](const auto& a) {
        o << '[';
        for (std::size_t i = 0; i < a.size(); ++i) {
            if (i) o << ',';
            o << a[i];
        }
        o << ']';
    };
    auto subtest = [&](const SubtestResult& s) {
        o << "{\"name\":\"" << s.name << "\",\"ok\":" << (s.ok ? "true" : "false")
          << ",\"status\":" << s.status << ",\"pending\":" << s.pending
          << ",\"polls\":" << s.polls
          << ",\"snapshot_sequence\":" << s.snapshot_sequence
          << ",\"total_retired\":" << s.total_retired
          << ",\"verified_words\":" << s.verified_words
          << ",\"cu_retired\":"; array(s.cu_retired);
        o << ",\"cu_status\":"; array(s.cu_status);
        o << ",\"expected\":"; array(s.expected);
        o << ",\"actual\":"; array(s.actual);
        o << '}';
    };
    o << std::boolalpha
      << "{\"result\":\"" << (r.ok ? "PASS" : "FAIL")
      << "\",\"architecture\":\"4_CU_4_LANE_16_THREADS\""
      << ",\"phase\":\"" << r.phase << "\",\"error\":\"" << r.error << "\""
      << ",\"gpu_may_be_running\":" << r.gpu_may_be_running
      << ",\"uncertain\":" << r.diagnostic.uncertain
      << ",\"may_have_outstanding\":" << r.diagnostic.may_have_outstanding
      << ",\"last_address\":" << r.diagnostic.last_address
      << ",\"transport_error\":" << unsigned(r.diagnostic.transport_error)
      << ",\"observed_id\":" << r.observed_id
      << ",\"observed_version\":" << r.observed_version
      << ",\"observed_caps\":" << r.observed_caps
      << ",\"observed_loader_id\":" << r.observed_loader_id
      << ",\"test1_sentinel\":"; subtest(r.test1_sentinel);
    o << ",\"test2_cuda_vector_add\":"; subtest(r.test2_cuda_vector_add);
    o << ",\"test3_stencil_64\":"; subtest(r.test3_stencil_64);
    o << ",\"test4_xorshift_hash_64\":"; subtest(r.test4_xorshift_hash_64);
    o << ",\"sessions\":[";
    for (std::size_t i = 0; i < r.sessions.size(); ++i) {
        if (i) o << ',';
        const auto& s = r.sessions[i];
        o << "{\"phase\":\"" << s.phase << "\",\"worker_pid\":" << s.worker_pid
          << ",\"uncertain\":" << s.uncertain
          << ",\"may_have_outstanding\":" << s.may_have_outstanding
          << ",\"reads\":" << s.reads << ",\"writes\":" << s.writes << '}';
    }
    o << "]}";
    return o.str();
}

} // namespace modular_multi_cu
