#include "modular_board_sentinel.h"

#include <algorithm>
#include <charconv>
#include <climits>
#include <fcntl.h>
#include <sstream>
#include <stdexcept>
#include <string_view>

namespace modular_sentinel {
namespace {
std::uint64_t number(std::string_view text) {
    int base = 10;
    if (text.substr(0, 2) == "0x") { base = 16; text.remove_prefix(2); }
    std::uint64_t value = 0;
    const auto p = std::from_chars(text.data(), text.data() + text.size(), value, base);
    if (text.empty() || p.ec != std::errc{} || p.ptr != text.data() + text.size())
        throw std::invalid_argument("invalid unsigned integer");
    return value;
}
struct Stop { const char* reason; };

// Counts actual forwarded operations, caches reads and enforces NO W1C/reset.
class Guard final : public modular_runtime::Transport {
public:
    Guard(Session& session, SessionRecord& record, Result& result, Space space)
        : session_(session), record_(record), result_(result), space_(space) {}
    modular_runtime::Read32 read32(std::uint64_t address) noexcept override {
        ++record_.reads;
        result_.diagnostic.last_address = address;
        const auto response = session_.read32(address);
        result_.diagnostic.transport_error = response.error;
        if (response.error) {
            result_.diagnostic.uncertain = true;
            result_.diagnostic.may_have_outstanding = session_.mayHaveOutstanding();
        }
        if (space_ == Space::Control && !response.error) {
            constexpr std::array<unsigned, 10> offsets {
                0, 4, 8, 0x100, 0xc, 0x20, 0x18, 0x104, 0x108, 0x10c};
            for (unsigned i = 0; i < offsets.size(); ++i) {
                if (address == control_base + offsets[i]) {
                    record_.observed[i] = response.data;
                    record_.observed_mask |= 1u << i;
                }
            }
            if (address == control_base + 0x20) {
                pending_cached_zero_ = response.data == 0;
                result_.diagnostic.pending = response.data;
                result_.diagnostic.pending_valid = true;
            } else if (address == control_base + 0xc) {
                result_.diagnostic.status = response.data;
                result_.diagnostic.status_valid = true;
            } else if (address == control_base + 0x18) {
                result_.diagnostic.ack = response.data;
                result_.diagnostic.ack_valid = true;
            }
        }
        return response;
    }
    std::uint8_t write32(std::uint64_t address, std::uint32_t value,
                         std::uint8_t strobes) noexcept override {
        if (space_ == Space::Control && address == control_base + 0x20) {
            // Runtime::start has an unconditional W1C. Elide only its exact
            // no-op on freshly observed zero pending; NEVER forward it.
            if (value == 15 && strobes == 15 && pending_cached_zero_) {
                ++record_.suppressed_irq_clears;
                return 0;
            }
            return 3;
        }
        if (space_ == Space::Control && address == control_base + 0x14 &&
            (value & 0xffff) != 1 && (value & 0xffff) != 6) return 3;
        pending_cached_zero_ = false;
        ++record_.writes;
        result_.diagnostic.last_address = address;
        const auto error = session_.write32(address, value, strobes);
        result_.diagnostic.transport_error = error;
        if (error) {
            result_.diagnostic.uncertain = true;
            result_.diagnostic.may_have_outstanding = session_.mayHaveOutstanding();
        }
        return error;
    }
    bool mayHaveOutstanding() const noexcept override { return session_.mayHaveOutstanding(); }
private:
    Session& session_;
    SessionRecord& record_;
    Result& result_;
    Space space_;
    bool pending_cached_zero_ = false;
};

void fresh(const modular_runtime::Discovery& d) {
    if (d.id != 0x4d435301 || d.version != 0x10000 || d.capabilities != 15 ||
        d.loader_id != 0x4c445231) throw Stop{"identity_mismatch"};
    if (d.status || d.pending || d.ack || d.loader_status || d.entry || d.words)
        throw Stop{"not_fresh_idle"};
}
} // namespace

bool descriptorAccepted(int flags, bool character_device, bool ddr) noexcept {
    return flags >= 0 && character_device && (flags & O_ACCMODE) == O_RDWR &&
        (!ddr || (flags & O_SYNC) == O_SYNC);
}

Options parseOptions(int argc, const char* const* argv) {
    if (argc != 11) throw std::invalid_argument("five explicit options required");
    constexpr std::array<std::string_view, 5> names {
        "--control-fd", "--ddr-fd", "--image", "--timeout-ms", "--poll-budget"};
    Options options;
    unsigned seen = 0;
    for (int i = 1; i < argc; i += 2) {
        unsigned index = 0;
        while (index < names.size() && names[index] != argv[i]) ++index;
        if (index == names.size() || (seen & (1u << index)))
            throw std::invalid_argument("unknown or duplicate option");
        seen |= 1u << index;
        if (index == 2) {
            options.image = argv[i + 1];
            if (options.image.empty()) throw std::invalid_argument("empty image path");
            continue;
        }
        const auto value = number(argv[i + 1]);
        if (index < 2) {
            if (value > INT_MAX) throw std::invalid_argument("fd out of range");
            (index == 0 ? options.control_fd : options.ddr_fd) = static_cast<int>(value);
        } else if (index == 3) {
            if (!value || value > 1000) throw std::invalid_argument("timeout must be 1..1000 ms");
            options.timeout_ms = static_cast<unsigned>(value);
        } else {
            if (!value || value > modular_runtime::Runtime::max_poll_budget)
                throw std::invalid_argument("poll budget must be 1..1000000");
            options.poll_budget = static_cast<std::uint32_t>(value);
        }
    }
    if (options.control_fd == options.ddr_fd)
        throw std::invalid_argument("control and DDR descriptors must differ");
    return options;
}

std::vector<std::uint32_t> parseImage(std::istream& input) {
    std::vector<std::uint32_t> words;
    std::string line;
    while (std::getline(input, line)) {
        if (line.size() != 8 || words.size() == expected_image.size())
            throw std::invalid_argument("image requires exactly seven eight-digit hex lines");
        std::uint32_t word = 0;
        const auto p = std::from_chars(line.data(), line.data() + line.size(), word, 16);
        if (p.ec != std::errc{} || p.ptr != line.data() + line.size())
            throw std::invalid_argument("malformed image word");
        words.push_back(word);
    }
    if (input.bad() || words.size() != expected_image.size() ||
        !std::equal(words.begin(), words.end(), expected_image.begin()))
        throw std::invalid_argument("image is not the exact compiled DDR sentinel");
    return words;
}

Result run(const std::vector<std::uint32_t>& image, std::uint32_t poll_budget,
           const Factory& factory) {
    Result result;
    try {
        if (image.size() != expected_image.size() ||
            !std::equal(image.begin(), image.end(), expected_image.begin()))
            throw Stop{"unexpected_image"};
        if (!poll_budget || poll_budget > modular_runtime::Runtime::max_poll_budget)
            throw Stop{"invalid_poll_budget"};
        auto session = [&](Space space, const char* phase, const auto& operation) {
            result.phase = phase;
            result.sessions.push_back({});
            auto& record = result.sessions.back();
            record.phase = phase;
            auto transport = factory(space);
            if (!transport) throw Stop{"session_construction_failed"};
            record.worker_pid = transport->workerPid();
            Guard guard(*transport, record, result, space);
            auto capture = [&] {
                record.uncertain = transport->uncertain();
                record.may_have_outstanding = transport->mayHaveOutstanding();
                result.diagnostic.uncertain |= record.uncertain;
                result.diagnostic.may_have_outstanding |= record.may_have_outstanding;
            };
            try { operation(guard); capture(); }
            catch (...) { capture(); throw; }
            // transport destroyed BEFORE the next factory call/fork.
        };
        const modular_runtime::Config config {0, 256, poll_budget};
        session(Space::Control, "initial_discovery", [&](Guard& guard) {
            modular_runtime::Runtime runtime(guard, control_base, config);
            fresh(runtime.discover());
        });
        session(Space::Ddr, "poison", [&](Guard& guard) {
            constexpr std::array<std::uint32_t, 2> poison {0xdead, 0xbeef};
            // Check each word before proceeding to the next write.
            for (unsigned i = 0; i < 2; ++i) {
                if (guard.write32(ddr_base + i * 4, poison[i], 15)) throw Stop{"transport_failure"};
                const auto read = guard.read32(ddr_base + i * 4);
                if (read.error) throw Stop{"transport_failure"};
                result.poison[i] = read.data;
                result.poison_valid_mask |= 1u << i;
                if (read.data != poison[i]) throw Stop{"poison_readback_mismatch"};
            }
        });
        session(Space::Control, "rediscovery", [&](Guard& guard) {
            modular_runtime::Runtime runtime(guard, control_base, config);
            try {
                fresh(runtime.discover());
                result.phase = "load";
                runtime.load(image, 0);
                result.phase = "start";
                // Conservative even if START fails before acceptance.
                result.gpu_may_be_running = true;
                runtime.start(15);
                result.phase = "wait";
                result.completion = runtime.wait();
                result.completion_valid = true;
                if (result.completion.status != 6 || result.completion.pending != 1)
                    throw Stop{"terminal_mismatch"};
                result.gpu_may_be_running = false;
                result.phase = "snapshot";
                result.snapshot = runtime.snapshot();
                result.snapshot_valid = true;
                if (result.snapshot.value != 7) throw Stop{"retired_mismatch"};
                result.diagnostic = runtime.diagnostic();
            } catch (const modular_runtime::RuntimeError& e) {
                result.diagnostic = e.diagnostic();
                throw;
            }
        });
        session(Space::Ddr, "final_memory", [&](Guard& guard) {
            for (unsigned i = 0; i < 2; ++i) {
                const auto read = guard.read32(ddr_base + i * 4);
                if (read.error) throw Stop{"transport_failure"};
                result.memory[i] = read.data;
                result.memory_valid_mask |= 1u << i;
                if (read.data != 0x1123) throw Stop{"result_mismatch"};
            }
        });
        result.ok = true;
        result.phase = "complete";
    } catch (const modular_runtime::RuntimeError& e) {
        result.error = "runtime_failure";
        result.runtime_error = static_cast<int>(e.code());
        // Preserve cached diagnostic without issuing any follow-up I/O.
        const auto uncertain = result.diagnostic.uncertain;
        const auto outstanding = result.diagnostic.may_have_outstanding;
        result.diagnostic = e.diagnostic();
        result.diagnostic.uncertain |= uncertain;
        result.diagnostic.may_have_outstanding |= outstanding;
    } catch (const Stop& e) { result.error = e.reason; }
    catch (const std::exception&) { result.error = "session_construction_failed"; }
    return result;
}

std::string json(const Result& r) {
    std::ostringstream out;
    out << std::boolalpha << "{\"result\":\"" << (r.ok ? "PASS" : "FAIL")
        << "\",\"phase\":\"" << r.phase << "\",\"error\":\"" << r.error
        << "\",\"runtime_error\":" << r.runtime_error
        << ",\"gpu_may_be_running\":" << r.gpu_may_be_running
        << ",\"uncertain\":" << r.diagnostic.uncertain
        << ",\"may_have_outstanding\":" << r.diagnostic.may_have_outstanding
        << ",\"last_address\":" << r.diagnostic.last_address
        << ",\"transport_error\":" << unsigned(r.diagnostic.transport_error)
        << ",\"status\":" << r.diagnostic.status << ",\"status_valid\":" << r.diagnostic.status_valid
        << ",\"pending\":" << r.diagnostic.pending << ",\"pending_valid\":" << r.diagnostic.pending_valid
        << ",\"ack\":" << r.diagnostic.ack << ",\"ack_valid\":" << r.diagnostic.ack_valid
        << ",\"completion_valid\":" << r.completion_valid
        << ",\"completion_status\":" << r.completion.status
        << ",\"completion_pending\":" << r.completion.pending
        << ",\"polls\":" << r.completion.polls
        << ",\"snapshot_valid\":" << r.snapshot_valid
        << ",\"retired\":" << r.snapshot.value << ",\"snapshot_sequence\":" << r.snapshot.sequence
        << ",\"poison_valid_mask\":" << r.poison_valid_mask
        << ",\"poison\":[" << r.poison[0] << ',' << r.poison[1]
        << "],\"memory_valid_mask\":" << r.memory_valid_mask
        << ",\"memory\":[" << r.memory[0] << ',' << r.memory[1] << "],\"sessions\":[";
    bool first = true;
    for (const auto& s : r.sessions) {
        if (!first) out << ',';
        first = false;
        out << "{\"phase\":\"" << s.phase << "\",\"worker_pid\":" << s.worker_pid
            << ",\"uncertain\":" << s.uncertain << ",\"may_have_outstanding\":" << s.may_have_outstanding
            << ",\"reads\":" << s.reads << ",\"writes\":" << s.writes
            << ",\"suppressed_irq_clears\":" << s.suppressed_irq_clears
            << ",\"observed_mask\":" << s.observed_mask << ",\"observed\":[";
        for (unsigned i = 0; i < s.observed.size(); ++i) {
            if (i) out << ',';
            out << s.observed[i];
        }
        out << "]}";
    }
    out << "]}";
    return out.str();
}
} // namespace modular_sentinel