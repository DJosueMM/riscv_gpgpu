#include "modular_board_relaunch.h"

#include <algorithm>
#include <sstream>

namespace modular_relaunch {
namespace {
using namespace modular_sentinel;
struct Stop { const char* reason; };

// All accesses are real forwarded accesses, including Runtime's W1C. Never
// perform diagnostic I/O in an error handler or pretend a device write worked.
class Guard final : public modular_runtime::Transport {
public:
    Guard(Session& session, SessionRecord& record, Result& result, Space space)
        : session_(session), record_(record), result_(result), space_(space) {}
    modular_runtime::Read32 read32(std::uint64_t address) noexcept override {
        ++record_.reads;
        result_.diagnostic.last_address = address;
        auto response = session_.read32(address);
        capture(response.error);
        if (!response.error && space_ == Space::Control) {
            constexpr std::array<unsigned, 10> offsets {
                0, 4, 8, 0x100, 0xc, 0x20, 0x18, 0x104, 0x108, 0x10c};
            for (unsigned i = 0; i < offsets.size(); ++i) {
                if (address == control_base + offsets[i]) {
                    record_.observed[i] = response.data;
                    record_.observed_mask |= 1u << i;
                }
            }
            if (address == control_base + 0xc) {
                result_.diagnostic.status = response.data;
                result_.diagnostic.status_valid = true;
            } else if (address == control_base + 0x20) {
                result_.diagnostic.pending = response.data;
                result_.diagnostic.pending_valid = true;
            } else if (address == control_base + 0x18) {
                result_.diagnostic.ack = response.data;
                result_.diagnostic.ack_valid = true;
            }
        }
        return response;
    }
    std::uint8_t write32(std::uint64_t address, std::uint32_t value,
                         std::uint8_t strobes) noexcept override {
        ++record_.writes;
        result_.diagnostic.last_address = address;
        const auto error = session_.write32(address, value, strobes);
        capture(error);
        return error;
    }
    bool mayHaveOutstanding() const noexcept override { return session_.mayHaveOutstanding(); }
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

void identity(const modular_runtime::Discovery& d) {
    if (d.id != 0x4d435301 || d.version != 0x10000 || d.capabilities != 15 ||
        d.loader_id != 0x4c445231) throw Stop{"identity_mismatch"};
}
void terminal(const modular_runtime::Discovery& d) {
    identity(d);
    if (d.status != 6 || d.pending != 9 || d.ack != 0x00020000 ||
        d.loader_status != 1 || d.entry != 0 || d.words != 7)
        throw Stop{"initial_terminal_mismatch"};
}
void resetState(const modular_runtime::Discovery& d) {
    identity(d);
    if (d.status != 0 || d.pending != 0 || d.ack != 0x00030000 ||
        d.loader_status != 1 || d.entry != 0 || d.words != 7)
        throw Stop{"reset_state_mismatch"};
}
std::uint32_t read(Guard& guard, std::uint64_t address) {
    const auto r = guard.read32(address);
    if (r.error) throw Stop{"transport_failure"};
    return r.data;
}
void enabled(Guard& guard, std::uint32_t expected, std::uint32_t& value, bool& valid) {
    value = read(guard, control_base + 0x10);
    valid = true;
    if (value != expected) throw Stop{"enabled_mismatch"};
}
void oldSnapshot(Guard& guard, Result& r) {
    // Read-only sequence/value/sequence: do NOT issue a new SNAPSHOT command.
    const auto before = read(guard, control_base + 0x38);
    r.old_snapshot_before = before;
    r.old_snapshot.sequence = static_cast<std::uint16_t>(before);
    r.old_snapshot_mask |= 1;
    // Compare the full CSR, including reserved bits, not only its low 16 bits.
    if (before != 2) throw Stop{"old_snapshot_mismatch"};
    r.old_snapshot.value = read(guard, control_base + 0x30);
    r.old_snapshot_mask |= 2;
    if (r.old_snapshot.value != 7) throw Stop{"old_snapshot_mismatch"};
    const auto high = read(guard, control_base + 0x34);
    r.old_snapshot.value |= std::uint64_t(high) << 32;
    r.old_snapshot_mask |= 4;
    if (high != 0) throw Stop{"old_snapshot_mismatch"};
    const auto after = read(guard, control_base + 0x38);
    r.old_snapshot_after = after;
    r.old_snapshot_mask |= 8;
    if (after != 2) throw Stop{"old_snapshot_mismatch"};
}
} // namespace

Result run(const std::vector<std::uint32_t>& image, std::uint32_t poll_budget,
           const Factory& factory) {
    Result r;
    try {
        if (image.size() != expected_image.size() ||
            !std::equal(image.begin(), image.end(), expected_image.begin()))
            throw Stop{"unexpected_image"};
        if (!poll_budget || poll_budget > modular_runtime::Runtime::max_poll_budget)
            throw Stop{"invalid_poll_budget"};
        auto session = [&](Space space, const char* phase, const auto& operation) {
            r.phase = phase;
            r.sessions.push_back({});
            auto& record = r.sessions.back();
            record.phase = phase;
            auto transport = factory(space);
            if (!transport) throw Stop{"session_construction_failed"};
            record.worker_pid = transport->workerPid();
            Guard guard(*transport, record, r, space);
            auto capture = [&] {
                record.uncertain = transport->uncertain();
                record.may_have_outstanding = transport->mayHaveOutstanding();
                r.diagnostic.uncertain |= record.uncertain;
                r.diagnostic.may_have_outstanding |= record.may_have_outstanding;
            };
            try {
                operation(guard);
                capture();
                if (record.uncertain || record.may_have_outstanding)
                    throw Stop{"session_uncertain"};
            } catch (...) { capture(); throw; }
            // Destroy transport/socket BEFORE another factory call/fork.
        };
        const modular_runtime::Config config {0, 256, poll_budget};
        session(Space::Control, "initial_terminal", [&](Guard& guard) {
            modular_runtime::Runtime runtime(guard, control_base, config);
            r.initial = runtime.discover();
            r.initial_valid = true;
            terminal(r.initial);
            enabled(guard, 1, r.initial_enabled, r.initial_enabled_valid);
            oldSnapshot(guard, r);
        });
        session(Space::Ddr, "old_memory", [&](Guard& guard) {
            for (unsigned i = 0; i < 2; ++i) {
                r.old_memory[i] = read(guard, ddr_base + i * 4);
                r.old_memory_mask |= 1u << i;
                if (r.old_memory[i] != 0x1123) throw Stop{"old_memory_mismatch"};
            }
        });
        session(Space::Control, "reset_discovery", [&](Guard& guard) {
            modular_runtime::Runtime runtime(guard, control_base, config);
            terminal(runtime.discover()); // adopts ACK sequence 2, never zero
            std::uint32_t value = 0;
            bool valid = false;
            enabled(guard, 1, value, valid);
            Result recheck;
            oldSnapshot(guard, recheck);
            r.phase = "reset";
            runtime.softReset(); // the ONLY explicit reset; never on failure
            r.phase = "reset_validation";
            r.reset = runtime.discover();
            r.reset_valid = true;
            resetState(r.reset);
            enabled(guard, 0, r.reset_enabled, r.reset_enabled_valid);
        });
        session(Space::Ddr, "poison", [&](Guard& guard) {
            constexpr std::array<std::uint32_t, 2> poison {0xdeadc0de, 0xcafebabe};
            for (unsigned i = 0; i < 2; ++i) {
                if (guard.write32(ddr_base + i * 4, poison[i], 15))
                    throw Stop{"transport_failure"};
                r.poison[i] = read(guard, ddr_base + i * 4);
                r.poison_valid_mask |= 1u << i;
                if (r.poison[i] != poison[i]) throw Stop{"poison_readback_mismatch"};
            }
        });
        session(Space::Control, "launch_discovery", [&](Guard& guard) {
            modular_runtime::Runtime runtime(guard, control_base, config);
            resetState(runtime.discover()); // adopts ACK sequence 3
            std::uint32_t value = 0;
            bool valid = false;
            enabled(guard, 0, value, valid);
            r.phase = "load";
            runtime.load(image, 0); // retained image is NOT host-sealed
            r.phase = "start";
            r.gpu_may_be_running = true; // before any launch-side access
            runtime.start(15); // real W1C, START sequence 4
            r.phase = "wait";
            r.completion = runtime.wait();
            r.completion_valid = true;
            if (r.completion.status != 6 || r.completion.pending != 1)
                throw Stop{"terminal_mismatch"};
            r.gpu_may_be_running = false;
            r.phase = "snapshot";
            r.snapshot = runtime.snapshot();
            r.snapshot_valid = true;
            if (r.snapshot.sequence != 5 || r.snapshot.value != 7)
                throw Stop{"snapshot_mismatch"};
        });
        session(Space::Ddr, "final_memory", [&](Guard& guard) {
            for (unsigned i = 0; i < 2; ++i) {
                r.memory[i] = read(guard, ddr_base + i * 4);
                r.memory_valid_mask |= 1u << i;
                if (r.memory[i] != 0x1123) throw Stop{"result_mismatch"};
            }
        });
        r.ok = true;
        r.phase = "complete";
    } catch (const modular_runtime::RuntimeError& e) {
        r.error = "runtime_failure";
        r.runtime_error = static_cast<int>(e.code());
        // Guard caches all successful reads, including non-Runtime accesses.
        r.diagnostic.uncertain |= e.diagnostic().uncertain;
        r.diagnostic.may_have_outstanding |= e.diagnostic().may_have_outstanding;
    } catch (const Stop& e) { r.error = e.reason; }
    catch (const std::exception&) { r.error = "session_construction_failed"; }
    return r;
}

std::string json(const Result& r) {
    auto base = modular_sentinel::json(r);
    base.pop_back();
    std::ostringstream out;
    out << base << std::boolalpha
        << ",\"initial_valid\":" << r.initial_valid
        << ",\"initial_tuple\":[" << r.initial.status << ',' << r.initial.pending << ','
        << r.initial.ack << ',' << r.initial.loader_status << ',' << r.initial.entry << ',' << r.initial.words
        << "],\"initial_enabled\":" << r.initial_enabled
        << ",\"initial_enabled_valid\":" << r.initial_enabled_valid
        << ",\"old_snapshot_mask\":" << r.old_snapshot_mask
        << ",\"old_snapshot_before\":" << r.old_snapshot_before
        << ",\"old_snapshot_after\":" << r.old_snapshot_after
        << ",\"old_snapshot_sequence\":" << r.old_snapshot.sequence
        << ",\"old_retired\":" << r.old_snapshot.value
        << ",\"old_memory_mask\":" << r.old_memory_mask
        << ",\"old_memory\":[" << r.old_memory[0] << ',' << r.old_memory[1]
        << "],\"reset_valid\":" << r.reset_valid
        << ",\"reset_tuple\":[" << r.reset.status << ',' << r.reset.pending << ','
        << r.reset.ack << ',' << r.reset.loader_status << ',' << r.reset.entry << ',' << r.reset.words
        << "],\"reset_enabled\":" << r.reset_enabled
        << ",\"reset_enabled_valid\":" << r.reset_enabled_valid
        << ",\"epoch_observed\":false}";
    return out.str();
}
} // namespace modular_relaunch