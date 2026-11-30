#include "modular_board_lane.h"
#include <sstream>
#include <stdexcept>
#include <string_view>

namespace modular_lane {
namespace {
using namespace modular_sentinel;
struct Stop { const char* reason; };
class Guard final : public modular_runtime::Transport {
    Session& session_;
    SessionRecord& record_;
    Result& result_;
    Space space_;
    void capture(std::uint8_t error) noexcept {
        result_.diagnostic.transport_error = error;
        if (error) {
            result_.diagnostic.uncertain = true;
            result_.diagnostic.may_have_outstanding |= session_.mayHaveOutstanding();
        }
    }
public:
    Guard(Session& s, SessionRecord& rec, Result& r, Space space)
        : session_(s), record_(rec), result_(r), space_(space) {}
    modular_runtime::Read32 read32(std::uint64_t address) noexcept override {
        ++record_.reads;
        result_.diagnostic.last_address = address;
        const auto v = session_.read32(address);
        capture(v.error);
        if (!v.error && space_ == Space::Control) {
            constexpr unsigned offsets[] {0,4,8,0x100,0xc,0x20,0x18,0x104,0x108,0x10c};
            for (unsigned i = 0; i < 10; ++i) if (address == control_base + offsets[i]) {
                record_.observed[i] = v.data; record_.observed_mask |= 1u << i;
            }
            auto& d = result_.diagnostic;
            if (address == control_base + 0xc) { d.status = v.data; d.status_valid = true; }
            if (address == control_base + 0x20) { d.pending = v.data; d.pending_valid = true; }
            if (address == control_base + 0x18) { d.ack = v.data; d.ack_valid = true; }
        }
        return v;
    }
    std::uint8_t write32(std::uint64_t address, std::uint32_t value,
                         std::uint8_t strobes) noexcept override {
        ++record_.writes;
        result_.diagnostic.last_address = address;
        const auto error = session_.write32(address, value, strobes);
        capture(error); return error; // Never suppress Runtime W1C or fake a write.
    }
    bool mayHaveOutstanding() const noexcept override { return session_.mayHaveOutstanding(); }
};
std::uint32_t read(Guard& g, std::uint64_t address) {
    const auto v = g.read32(address);
    if (v.error) throw Stop{"transport_failure"};
    return v.data;
}
void equal(std::uint32_t value, std::uint32_t expected, const char* error) {
    if (value != expected) throw Stop{error};
}
void boundary(Guard& g, const modular_runtime::Discovery& d, unsigned sequence,
              unsigned words, bool idle) {
    if (d.id != 0x4d435301 || d.version != 0x10000 || d.capabilities != 15 ||
        d.loader_id != 0x4c445231 || d.status != (idle ? 0u : 6u) ||
        d.pending != (idle ? 0u : 9u) || d.ack != sequence << 16 ||
        d.loader_status != 1 || d.entry != 0 || d.words != words)
        throw Stop{"boundary_mismatch"};
    equal(read(g, control_base + 0x10), idle ? 0 : 1, "enabled_mismatch");
}
void snapshot(Guard& g, unsigned seq, unsigned retired, Result* initial = nullptr) {
    const unsigned addresses[] {0x38, 0x30, 0x34, 0x38};
    const unsigned values[] {seq, retired, 0, seq};
    for (unsigned i = 0; i < 4; ++i) {
        auto value = read(g, control_base + addresses[i]);
        if (initial) {
            initial->old_snapshot_mask |= 1u << i;
            if (i == 0) initial->old_snapshot.sequence = static_cast<std::uint16_t>(value);
            if (i == 1) initial->old_snapshot.value = value;
            if (i == 2) initial->old_snapshot.value |= std::uint64_t(value) << 32;
        }
        equal(value, values[i], "boundary_snapshot_mismatch");
    }
}
}
modular_sentinel::Options parseOptions(int argc, const char* const* argv) {
    if (argc != 9) throw std::invalid_argument("four explicit options required; no image option");
    std::vector<const char*> args;
    for (int i = 0; i < argc; ++i) {
        if (i % 2 == 1 && std::string_view(argv[i]) == "--image")
            throw std::invalid_argument("no image option");
        args.push_back(argv[i]);
    }
    args.push_back("--image"); args.push_back("builtin-mask-only");
    return modular_sentinel::parseOptions(11, args.data());
}
Result run(std::uint32_t budget, const modular_sentinel::Factory& factory) {
    Result r;
    try {
        if (!budget || budget > modular_runtime::Runtime::max_poll_budget)
            throw Stop{"invalid_poll_budget"};
        auto session = [&](Space space, const char* phase, const auto& action) {
            r.phase = phase;
            r.sessions.push_back({});
            auto& record = r.sessions.back(); record.phase = phase;
            auto s = factory(space);
            if (!s) throw Stop{"session_construction_failed"};
            record.worker_pid = s->workerPid();
            Guard g(*s, record, r, space);
            auto capture = [&] {
                record.uncertain = s->uncertain();
                record.may_have_outstanding = s->mayHaveOutstanding();
                r.diagnostic.uncertain |= record.uncertain;
                r.diagnostic.may_have_outstanding |= record.may_have_outstanding;
                if (!r.runs.empty()) {
                    r.runs.back().diagnostic = r.diagnostic;
                    r.runs.back().phase = r.phase;
                }
            };
            try {
                action(g); capture();
                if (record.uncertain || record.may_have_outstanding) throw Stop{"session_uncertain"};
            } catch (...) { capture(); throw; }
            // s and its parent socket die before any next factory/fork.
        };
        const modular_runtime::Config config {0, 256, budget};
        session(Space::Control, "initial_boundary", [&](Guard& g) {
            modular_runtime::Runtime rt(g, control_base, config);
            r.initial = rt.discover(); r.initial_valid = true;
            boundary(g, r.initial, 5, 7, false);
            snapshot(g, 5, 7, &r);
        });
        session(Space::Ddr, "initial_memory", [&](Guard& g) {
            for (unsigned i = 0; i < 2; ++i) {
                r.old_memory[i] = read(g, ddr_base + i * 4); r.old_memory_mask |= 1u << i;
                equal(r.old_memory[i], 0x1123, "old_memory_mismatch");
            }
        });
        for (unsigned n = 0; n < masks.size(); ++n) {
            r.runs.push_back({}); auto& run = r.runs.back(); run.mask = masks[n];
            for (unsigned i = 0; i < offsets.size(); ++i) run.expected[i] = expected(n, i);
            const unsigned old_seq = 5 + 3 * n, reset_seq = old_seq + 1;
            const unsigned old_words = n ? program.size() : 7;
            session(Space::Control, "reset_boundary", [&](Guard& g) {
                modular_runtime::Runtime rt(g, control_base, config);
                boundary(g, rt.discover(), old_seq, old_words, false);
                snapshot(g, old_seq, n ? program.size() : 7);
                r.phase = "reset";
                rt.softReset();
                r.phase = "reset_validation";
                boundary(g, rt.discover(), reset_seq, old_words, true);
                snapshot(g, 0, 0);
            });
            session(Space::Ddr, "poison", [&](Guard& g) {
                // Old sentinel words are NEVER written by host or kernel.
                for (unsigned i = 0; i < offsets.size(); ++i) {
                    const auto address = ddr_base + offsets[i];
                    if (i >= 2 && g.write32(address, poison(n, i), 15)) throw Stop{"transport_failure"};
                    run.poisoned[i] = read(g, address); run.poison_valid |= 1u << i;
                    equal(run.poisoned[i], i < 2 ? 0x1123 : poison(n, i), "poison_mismatch");
                }
            });
            session(Space::Control, "launch_boundary", [&](Guard& g) {
                modular_runtime::Runtime rt(g, control_base, config);
                boundary(g, rt.discover(), reset_seq, old_words, true);
                snapshot(g, 0, 0);
                r.phase = "load";
                rt.load(std::vector<std::uint32_t>(program.begin(), program.end()), 0);
                r.phase = "start"; r.gpu_may_be_running = true;
                rt.start(run.mask);
                r.phase = "wait";
                run.completion = rt.wait(); run.completion_valid = true;
                if (run.completion.status != 6 || run.completion.pending != 1) throw Stop{"terminal_mismatch"};
                r.gpu_may_be_running = false;
                r.phase = "snapshot";
                run.snapshot = rt.snapshot(); run.snapshot_valid = true;
                if (run.snapshot.sequence != old_seq + 3 || run.snapshot.value != program.size())
                    throw Stop{"snapshot_mismatch"};
                // Exact metadata/ACK/pending/snapshot before admitting any next run.
                boundary(g, rt.discover(), old_seq + 3, program.size(), false);
                snapshot(g, old_seq + 3, program.size());
            });
            session(Space::Ddr, "final_memory", [&](Guard& g) {
                for (unsigned i = 0; i < offsets.size(); ++i) {
                    run.actual[i] = read(g, ddr_base + offsets[i]); run.actual_valid |= 1u << i;
                    equal(run.actual[i], run.expected[i], "result_mismatch");
                }
            });
            run.ok = true;
        }
        r.ok = true; r.phase = "complete";
    } catch (const modular_runtime::RuntimeError& e) {
        r.error = "runtime_failure"; r.runtime_error = static_cast<int>(e.code());
        r.diagnostic.uncertain |= e.diagnostic().uncertain;
        r.diagnostic.may_have_outstanding |= e.diagnostic().may_have_outstanding;
    } catch (const Stop& e) { r.error = e.reason; }
    catch (const std::exception&) { r.error = "session_construction_failed"; }
    if (!r.runs.empty()) {
        r.runs.back().diagnostic = r.diagnostic;
        r.runs.back().phase = r.phase;
    }
    return r; // No failure follow-up I/O, retries or recovery.
}
std::string json(const Result& r) {
    auto base = modular_sentinel::json(r); base.pop_back();
    std::ostringstream o; o << base << std::boolalpha;
    o << ",\"mode\":\"shared_address_mask_only\",\"lane_distinct_proven\":false,\"epoch_observed\":false"
      << ",\"initial_valid\":" << r.initial_valid << ",\"initial_tuple\":["
      << r.initial.status << ',' << r.initial.pending << ',' << r.initial.ack << ','
      << r.initial.loader_status << ',' << r.initial.entry << ',' << r.initial.words << ']'
      << ",\"old_snapshot_mask\":" << r.old_snapshot_mask
      << ",\"old_snapshot_sequence\":" << r.old_snapshot.sequence
      << ",\"old_retired\":" << r.old_snapshot.value
      << ",\"old_memory_mask\":" << r.old_memory_mask
      << ",\"old_memory\":[" << r.old_memory[0] << ',' << r.old_memory[1] << ']';
    auto array = [&](const auto& a) {
        o << '['; bool first = true;
        for (auto v : a) { if (!first) o << ','; first = false; o << v; } o << ']';
    };
    o << ",\"offsets\":"; array(offsets);
    o << ",\"program\":"; array(program);
    o << ",\"runs\":[";
    for (unsigned n = 0; n < r.runs.size(); ++n) {
        if (n) o << ',';
        const auto& v = r.runs[n];
        o << "{\"mask\":" << v.mask << ",\"ok\":" << v.ok
                    << ",\"phase\":\"" << v.phase << "\",\"diagnostic\":{\"last_address\":" << v.diagnostic.last_address
                    << ",\"transport_error\":" << unsigned(v.diagnostic.transport_error)
                    << ",\"uncertain\":" << v.diagnostic.uncertain
                    << ",\"may_have_outstanding\":" << v.diagnostic.may_have_outstanding
                    << ",\"status\":" << v.diagnostic.status << ",\"status_valid\":" << v.diagnostic.status_valid
                    << ",\"pending\":" << v.diagnostic.pending << ",\"pending_valid\":" << v.diagnostic.pending_valid
                    << ",\"ack\":" << v.diagnostic.ack << ",\"ack_valid\":" << v.diagnostic.ack_valid << '}'
          << ",\"completion_valid\":" << v.completion_valid
          << ",\"status\":" << v.completion.status << ",\"pending\":" << v.completion.pending
          << ",\"polls\":" << v.completion.polls
          << ",\"snapshot_valid\":" << v.snapshot_valid
          << ",\"snapshot_sequence\":" << v.snapshot.sequence << ",\"retired\":" << v.snapshot.value
          << ",\"expected\":"; array(v.expected);
        o << ",\"actual\":"; array(v.actual);
        o << ",\"poisoned\":"; array(v.poisoned);
        o << ",\"actual_valid\":" << v.actual_valid << ",\"poison_valid\":" << v.poison_valid << '}';
    }
    o << "]}"; return o.str();
}
}