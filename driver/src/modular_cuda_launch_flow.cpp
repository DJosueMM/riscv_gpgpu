#include "modular_cuda_launch.h"
#include "../../software/common/modular_csr_offsets.h"

#include <charconv>
#include <climits>
#include <fstream>
#include <sstream>
#include <stdexcept>
#include <string_view>

namespace modular_cuda_launch {
namespace {
using modular_sentinel::Session;
using modular_sentinel::SessionRecord;
using modular_sentinel::Space;

struct Stop { const char* reason; };

std::uint64_t parseNumber(std::string_view text) {
    int base = 10;
    if (text.size() > 2 && (text.substr(0, 2) == "0x" || text.substr(0, 2) == "0X")) {
        base = 16;
        text.remove_prefix(2);
    }
    std::uint64_t value = 0;
    const auto p = std::from_chars(text.data(), text.data() + text.size(), value, base);
    if (text.empty() || p.ec != std::errc{} || p.ptr != text.data() + text.size())
        throw std::invalid_argument("invalid unsigned integer");
    return value;
}

std::vector<std::uint32_t> parseWordList(std::string_view text) {
    std::vector<std::uint32_t> words;
    std::size_t pos = 0;
    while (pos < text.size()) {
        while (pos < text.size() && (text[pos] == ' ' || text[pos] == '\t' || text[pos] == ','))
            ++pos;
        if (pos >= text.size()) break;
        std::size_t end = pos;
        while (end < text.size() && text[end] != ' ' && text[end] != '\t' && text[end] != ',')
            ++end;
        const auto val = parseNumber(text.substr(pos, end - pos));
        if (val > 0xffffffffULL)
            throw std::invalid_argument("word value exceeds 32 bits");
        words.push_back(static_cast<std::uint32_t>(val));
        pos = end;
    }
    return words;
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

void issueCommand(Guard& g, std::uint16_t seq, std::uint8_t opcode) {
    g.write32(control_base + 0x14, (std::uint32_t(seq) << 16) | opcode);
    const auto ack = g.read32(control_base + 0x18);
    if (ack != (std::uint32_t(seq) << 16))
        throw Stop{"command_ack_rejected"};
}

void loadProgram(Guard& g, const std::vector<std::uint32_t>& prog) {
    if (prog.empty() || prog.size() > 1024 || prog.back() != 0x0000302bu)
        throw Stop{"invalid_program_image"};
    g.write32(control_base + 0x11c, 0); // BEGIN
    if ((g.read32(control_base + 0x104) & 1u) != 0)
        throw Stop{"loader_begin_did_not_unseal"};
    for (std::size_t i = 0; i < prog.size(); ++i) {
        g.checkedWrite32(control_base + 0x110, static_cast<std::uint32_t>(i * 4));
        g.checkedWrite32(control_base + 0x114, prog[i]);
        g.write32(control_base + 0x11c, 1); // WRITE
    }
    g.checkedWrite32(control_base + 0x110, 0);
    g.checkedWrite32(control_base + 0x118, static_cast<std::uint32_t>(prog.size()));
    g.write32(control_base + 0x11c, 2); // COMMIT
    if (g.read32(control_base + 0x104) != 1u ||
        g.read32(control_base + 0x108) != 0u ||
        g.read32(control_base + 0x10c) != static_cast<std::uint32_t>(prog.size())) {
        throw Stop{"loader_commit_metadata_mismatch"};
    }
}

void waitCompletion(Guard& g, std::uint32_t poll_budget, BlockLaunchRecord& blk) {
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
            blk.status = s2;
            blk.pending = pending;
            blk.polls = p + 1;
            return;
        }
    }
    throw Stop{"poll_timeout"};
}

void validateDdrRange(std::uint64_t addr, std::size_t words) {
    if ((addr & 3ULL) != 0 || addr < ddr_base)
        throw std::invalid_argument("DDR address must be 32-bit aligned and >= 0x60000000");
    const std::uint64_t end = addr + std::uint64_t(words) * 4ULL;
    if (end > ddr_base + ddr_window)
        throw std::invalid_argument("DDR range exceeds mapped 1 MiB window");
}

} // namespace

Options parseOptions(int argc, const char* const* argv) {
    if (argc != 11)
        throw std::invalid_argument("five options required: --control-fd --ddr-fd --timeout-ms --poll-budget --spec");
    constexpr std::array<std::string_view, 5> names {
        "--control-fd", "--ddr-fd", "--timeout-ms", "--poll-budget", "--spec"
    };
    Options o;
    unsigned seen = 0;
    for (int i = 1; i < argc; i += 2) {
        unsigned idx = 0;
        while (idx < names.size() && names[idx] != argv[i]) ++idx;
        if (idx == names.size() || (seen & (1u << idx)))
            throw std::invalid_argument("unknown or duplicate option");
        seen |= 1u << idx;
        if (idx == 4) {
            o.spec_path = argv[i + 1];
            if (o.spec_path.empty()) throw std::invalid_argument("empty spec path");
            continue;
        }
        const auto val = parseNumber(argv[i + 1]);
        if (idx == 0 || idx == 1) {
            if (val > INT_MAX) throw std::invalid_argument("fd out of range");
            (idx == 0 ? o.control_fd : o.ddr_fd) = static_cast<int>(val);
        } else if (idx == 2) {
            if (!val || val > 1000) throw std::invalid_argument("timeout must be 1..1000 ms");
            o.timeout_ms = static_cast<unsigned>(val);
        } else if (idx == 3) {
            if (!val || val > modular_runtime::Runtime::max_poll_budget)
                throw std::invalid_argument("poll budget must be 1..1000000");
            o.poll_budget = static_cast<std::uint32_t>(val);
        }
    }
    if (o.control_fd == o.ddr_fd)
        throw std::invalid_argument("control and DDR descriptors must differ");
    return o;
}

LaunchSpec parseSpecFile(const std::string& path) {
    std::ifstream in(path);
    if (!in) throw std::invalid_argument("cannot open spec file: " + path);

    LaunchSpec spec;
    spec.thread_Group_bases.clear();
    std::string raw;
    while (std::getline(in, raw)) {
        const auto hash = raw.find('#');
        if (hash != std::string::npos) raw.erase(hash);
        std::string_view line(raw);
        while (!line.empty() && (line.front() == ' ' || line.front() == '\t' || line.front() == '\r'))
            line.remove_prefix(1);
        while (!line.empty() && (line.back() == ' ' || line.back() == '\t' || line.back() == '\r'))
            line.remove_suffix(1);
        if (line.empty()) continue;

        const auto sp = line.find_first_of(" \t");
        const auto key = line.substr(0, sp);
        std::string_view rest = (sp == std::string_view::npos) ? std::string_view{} : line.substr(sp + 1);
        while (!rest.empty() && (rest.front() == ' ' || rest.front() == '\t'))
            rest.remove_prefix(1);

        if (key == "KERNEL") {
            if (rest.empty()) throw std::invalid_argument("empty KERNEL name");
            spec.kernel_name = std::string(rest);
        } else if (key == "ACTIVE_MASK") {
            const auto m = parseNumber(rest);
            if (m == 0 || m > 15) throw std::invalid_argument("ACTIVE_MASK must be 1..15");
            spec.active_mask = static_cast<std::uint32_t>(m);
        } else if (key == "PARAM_BASE") {
            spec.param_base = parseNumber(rest);
        } else if (key == "PARAMS") {
            const auto words = parseWordList(rest);
            spec.param_words.insert(spec.param_words.end(), words.begin(), words.end());
        } else if (key == "PROGRAM") {
            const auto words = parseWordList(rest);
            spec.program_words.insert(spec.program_words.end(), words.begin(), words.end());
        } else if (key == "THREAD_BASES") {
            const auto bases = parseWordList(rest);
            spec.thread_Group_bases.insert(spec.thread_Group_bases.end(), bases.begin(), bases.end());
        } else if (key == "WRITE") {
            const auto sp2 = rest.find_first_of(" \t");
            if (sp2 == std::string_view::npos) throw std::invalid_argument("WRITE requires address and words");
            const auto addr = parseNumber(rest.substr(0, sp2));
            const auto words = parseWordList(rest.substr(sp2 + 1));
            validateDdrRange(addr, words.size());
            spec.writes.push_back(MemoryWriteBlock{addr, words});
        } else if (key == "READ") {
            std::istringstream iss{std::string(rest)};
            std::string label, addr_s, count_s;
            if (!(iss >> label >> addr_s >> count_s))
                throw std::invalid_argument("READ requires <label> <addr> <word_count>");
            const auto addr = parseNumber(addr_s);
            const auto count = parseNumber(count_s);
            if (count == 0 || count > 16384)
                throw std::invalid_argument("READ word_count out of range");
            validateDdrRange(addr, static_cast<std::size_t>(count));
            spec.reads.push_back(MemoryReadRegion{label, addr, static_cast<std::uint32_t>(count), {}});
        } else if (key == "EXPECT") {
            const auto sp2 = rest.find_first_of(" \t");
            if (sp2 == std::string_view::npos) throw std::invalid_argument("EXPECT requires <label> and words");
            const std::string label(rest.substr(0, sp2));
            const auto words = parseWordList(rest.substr(sp2 + 1));
            bool found = false;
            for (auto& rd : spec.reads) {
                if (rd.label == label) {
                    rd.expected.insert(rd.expected.end(), words.begin(), words.end());
                    found = true;
                    break;
                }
            }
            if (!found) throw std::invalid_argument("EXPECT references unknown READ label: " + label);
        } else {
            throw std::invalid_argument("unknown spec directive: " + std::string(key));
        }
    }

    if (spec.program_words.empty() || spec.program_words.size() > 1024 ||
        spec.program_words.back() != 0x0000302bu) {
        throw std::invalid_argument("PROGRAM must contain 1..1024 words ending in HALT (0x0000302b)");
    }
    validateDdrRange(spec.param_base, spec.param_words.size());
    if (spec.thread_Group_bases.empty())
        spec.thread_Group_bases.push_back(0u);
    for (const auto& rd : spec.reads) {
        if (!rd.expected.empty() && rd.expected.size() != rd.word_count)
            throw std::invalid_argument("EXPECT word count does not match READ word_count for " + rd.label);
    }
    return spec;
}

Result run(const LaunchSpec& spec, std::uint32_t poll_budget, const modular_sentinel::Factory& factory) {
    Result r;
    r.kernel_name = spec.kernel_name;
    r.program_word_count = static_cast<std::uint32_t>(spec.program_words.size());
    try {
        if (!poll_budget || poll_budget > modular_runtime::Runtime::max_poll_budget)
            throw Stop{"invalid_poll_budget"};
        if (spec.program_words.empty() || spec.program_words.size() > 1024 ||
            spec.program_words.back() != 0x0000302bu) {
            throw Stop{"invalid_program_image"};
        }
        if (spec.active_mask == 0 || spec.active_mask > 15 || spec.thread_Group_bases.empty())
            throw Stop{"invalid_launch_geometry"};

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

        std::uint16_t seq = 0u;
        auto nextSeq = [&]() -> std::uint16_t {
            seq = static_cast<std::uint16_t>(seq + 1u);
            if (seq == 0u) seq = 1u;
            return seq;
        };

        // 1. Discover 4-CU hardware & ensure clean idle state
        session(Space::Control, "discovery", [&](Guard& g) {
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
            const auto status = g.read32(control_base + 0x0c);
            const auto pending = g.read32(control_base + 0x20);
            const auto ack = g.read32(control_base + 0x18);
            const auto loader = g.read32(control_base + 0x104);
            if ((status & 1u) != 0 || (loader & 2u) != 0) throw Stop{"engine_busy"};
            seq = static_cast<std::uint16_t>(ack >> 16);
            if (status != 0u || pending != 0u) {
                issueCommand(g, nextSeq(), MODULAR_CSR_CMD_SOFTRESET);
            }
            if (g.read32(control_base + 0x0c) != 0u || g.read32(control_base + 0x20) != 0u)
                throw Stop{"soft_reset_failed"};
        });

        // 2. Stage DDR inputs, clear pure output buffers, and write parameter block
        session(Space::Ddr, "ddr_stage", [&](Guard& g) {
            for (const auto& rd : spec.reads) {
                for (std::uint32_t i = 0; i < rd.word_count; ++i)
                    g.checkedWrite32(rd.address + std::uint64_t(i) * 4ULL, 0u);
            }
            for (const auto& wr : spec.writes) {
                for (std::size_t i = 0; i < wr.words.size(); ++i)
                    g.checkedWrite32(wr.address + std::uint64_t(i) * 4ULL, wr.words[i]);
            }
            for (std::size_t i = 0; i < spec.param_words.size(); ++i)
                g.checkedWrite32(spec.param_base + std::uint64_t(i) * 4ULL, spec.param_words[i]);
        });

        // 3. Load RV32I kernel into shared 4-CU program store and launch block(s)
        session(Space::Control, "load_and_launch", [&](Guard& g) {
            const std::uint32_t work_val =
                ((spec.active_mask & 0xfu) << 16) |
                ((spec.active_mask & 0xfu) << 12) |
                ((spec.active_mask & 0xfu) << 8) |
                ((spec.active_mask & 0xfu) << 4) |
                0xfu;

            for (std::size_t b = 0; b < spec.thread_Group_bases.size(); ++b) {
                if (b > 0) {
                    issueCommand(g, nextSeq(), MODULAR_CSR_CMD_SOFTRESET);
                    if (g.read32(control_base + 0x0c) != 0u || g.read32(control_base + 0x20) != 0u)
                        throw Stop{"inter_block_soft_reset_failed"};
                }
                loadProgram(g, spec.program_words);
                const std::uint32_t base_tid = spec.thread_Group_bases[b];
                g.write32(control_base + 0x50, base_tid); // CFG_AUTOSEED base=base_tid -> x3 = base_tid + cu*4 + lane
                if (g.read32(control_base + 0x50) != 0u)
                    throw Stop{"autoseed_not_finished"};

                g.checkedWrite32(control_base + 0x24, 0u);
                g.checkedWrite32(control_base + 0x28, 0u);
                g.checkedWrite32(control_base + 0x2c, work_val);
                g.checkedWrite32(control_base + 0x10, 1u);

                BlockLaunchRecord blk;
                blk.block_index = static_cast<std::uint32_t>(b);
                blk.thread_base = base_tid;

                r.gpu_may_be_running = true;
                issueCommand(g, nextSeq(), MODULAR_CSR_CMD_START);
                waitCompletion(g, poll_budget, blk);
                r.gpu_may_be_running = false;

                const auto snap_seq = nextSeq();
                issueCommand(g, snap_seq, MODULAR_CSR_CMD_SNAPSHOT);
                blk.snapshot_sequence = static_cast<std::uint16_t>(g.read32(control_base + 0x38));
                blk.total_retired =
                    std::uint64_t(g.read32(control_base + 0x30)) |
                    (std::uint64_t(g.read32(control_base + 0x34)) << 32);
                if (blk.snapshot_sequence != snap_seq)
                    throw Stop{"snapshot_sequence_mismatch"};

                for (unsigned cu = 0; cu < 4; ++cu) {
                    blk.cu_status[cu]  = g.read32(control_base + 0x60 + cu * 4u);
                    blk.cu_retired[cu] = g.read32(control_base + 0x70 + cu * 4u);
                    if (blk.cu_retired[cu] == 0u)
                        throw Stop{"per_cu_telemetry_mismatch"};
                }
                const std::uint64_t sum_retired =
                    std::uint64_t(blk.cu_retired[0]) + blk.cu_retired[1] +
                    blk.cu_retired[2] + blk.cu_retired[3];
                if (blk.total_retired != sum_retired)
                    throw Stop{"retired_sum_mismatch"};

                r.total_retired_all_blocks += blk.total_retired;
                r.total_polls_all_blocks += blk.polls;
                r.block_launches.push_back(blk);
            }
        });

        // 4. Read back DDR output regions and verify against optional expected values
        session(Space::Ddr, "ddr_readback", [&](Guard& g) {
            bool any_mismatch = false;
            for (const auto& rd : spec.reads) {
                ReadbackResult rb;
                rb.label = rd.label;
                rb.address = rd.address;
                rb.expected = rd.expected;
                rb.verified = !rd.expected.empty();
                rb.actual.resize(rd.word_count);
                for (std::uint32_t i = 0; i < rd.word_count; ++i) {
                    rb.actual[i] = g.read32(rd.address + std::uint64_t(i) * 4ULL);
                    if (rb.verified && rb.actual[i] != rb.expected[i]) {
                        rb.match = false;
                        ++rb.mismatch_count;
                        any_mismatch = true;
                    }
                }
                r.readbacks.push_back(std::move(rb));
            }
            if (any_mismatch) throw Stop{"ddr_readback_mismatch"};
        });

        r.phase = "complete";
        r.ok = true;
    } catch (const Stop& s) {
        r.error = s.reason;
    } catch (const std::exception&) {
        r.error = "unexpected_exception";
    }
    return r;
}

std::string json(const Result& r) {
    std::ostringstream out;
    out << "{\n"
        << "  \"flow\": \"modular_cuda_launch_4cu\",\n"
        << "  \"kernel_name\": \"" << r.kernel_name << "\",\n"
        << "  \"result\": \"" << (r.ok ? "PASS" : "FAIL") << "\",\n"
        << "  \"phase\": \"" << r.phase << "\",\n"
        << "  \"error\": \"" << r.error << "\",\n"
        << "  \"gpu_may_be_running\": " << (r.gpu_may_be_running ? "true" : "false") << ",\n"
        << "  \"program_word_count\": " << r.program_word_count << ",\n"
        << "  \"total_retired_all_blocks\": " << r.total_retired_all_blocks << ",\n"
        << "  \"total_polls_all_blocks\": " << r.total_polls_all_blocks << ",\n"
        << std::hex
        << "  \"observed_id\": \"0x" << r.observed_id << "\",\n"
        << "  \"observed_version\": \"0x" << r.observed_version << "\",\n"
        << "  \"observed_caps\": \"0x" << r.observed_caps << "\",\n"
        << "  \"observed_loader_id\": \"0x" << r.observed_loader_id << "\",\n"
        << std::dec
        << "  \"block_launches\": [\n";
    for (std::size_t i = 0; i < r.block_launches.size(); ++i) {
        const auto& b = r.block_launches[i];
        out << "    {\n"
            << "      \"block_index\": " << b.block_index << ",\n"
            << "      \"thread_base\": " << b.thread_base << ",\n"
            << std::hex
            << "      \"status\": \"0x" << b.status << "\",\n"
            << "      \"pending\": \"0x" << b.pending << "\",\n"
            << std::dec
            << "      \"polls\": " << b.polls << ",\n"
            << "      \"total_retired\": " << b.total_retired << ",\n"
            << "      \"cu_retired\": [" << b.cu_retired[0] << ", " << b.cu_retired[1] << ", "
            << b.cu_retired[2] << ", " << b.cu_retired[3] << "],\n"
            << std::hex
            << "      \"cu_status\": [\"0x" << b.cu_status[0] << "\", \"0x" << b.cu_status[1]
            << "\", \"0x" << b.cu_status[2] << "\", \"0x" << b.cu_status[3] << "\"]\n"
            << std::dec
            << "    }" << (i + 1 < r.block_launches.size() ? "," : "") << "\n";
    }
    out << "  ],\n  \"readbacks\": [\n";
    for (std::size_t i = 0; i < r.readbacks.size(); ++i) {
        const auto& rb = r.readbacks[i];
        out << "    {\n"
            << "      \"label\": \"" << rb.label << "\",\n"
            << std::hex
            << "      \"address\": \"0x" << rb.address << "\",\n"
            << std::dec
            << "      \"word_count\": " << rb.actual.size() << ",\n"
            << "      \"verified\": " << (rb.verified ? "true" : "false") << ",\n"
            << "      \"match\": " << (rb.match ? "true" : "false") << ",\n"
            << "      \"mismatch_count\": " << rb.mismatch_count << ",\n"
            << "      \"actual_u32\": [";
        for (std::size_t j = 0; j < rb.actual.size(); ++j) {
            if (j) out << ", ";
            out << rb.actual[j];
        }
        out << "],\n      \"actual_hex\": [";
        out << std::hex;
        for (std::size_t j = 0; j < rb.actual.size(); ++j) {
            if (j) out << ", ";
            out << "\"0x" << rb.actual[j] << "\"";
        }
        out << std::dec << "]\n    }" << (i + 1 < r.readbacks.size() ? "," : "") << "\n";
    }
    out << "  ]\n}";
    return out.str();
}

} // namespace modular_cuda_launch
