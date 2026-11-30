#include "modular_board_relaunch.h"

#include <cstdlib>
#include <iostream>
#include <map>
#include <string_view>

namespace {
using namespace modular_sentinel;
unsigned cases = 0, checks = 0, injections = 0;
void check(bool condition, const char* text, int line) {
    ++checks;
    if (!condition) {
        std::cerr << "FAIL " << line << ": " << text << '\n';
        std::exit(1);
    }
}
#define CHECK(x) check(bool(x), #x, __LINE__)
struct Event {
    char op;
    Space space;
    std::uint64_t address;
    std::uint32_t value;
    unsigned session;
};
struct Model {
    std::map<std::uint64_t, std::uint32_t> regs {
        {0, 0x4d435301}, {4, 0x10000}, {8, 15}, {0x100, 0x4c445231},
        {0xc, 6}, {0x10, 1}, {0x20, 9}, {0x18, 0x20000},
        {0x104, 1}, {0x108, 0}, {0x10c, 7}, {0x30, 7}, {0x34, 0}, {0x38, 2}};
    std::array<std::uint32_t, 2> memory {0x1123, 0x1123};
    std::vector<std::uint32_t> program;
    std::vector<Event> events;
    unsigned live = 0, created = 0, operations = 0, fail_at = 0;
    unsigned writes = 0, resets = 0, starts = 0, snapshots = 0, clears = 0;
    unsigned old_reads = 0, poison_reads = 0, final_reads = 0;
    unsigned mutate_session = 0, construct_fail = 0;
    std::uint64_t mutate_offset = 0;
    std::uint32_t mutate_value = 0;
    unsigned corrupt_session = 0, corrupt_occurrence = 0, matching_reads = 0;
    std::uint64_t corrupt_offset = 0;
    std::uint32_t corrupt_value = 0;
    bool stuck = false, fault = false, contradictory = false;
    bool reject = false, ack_bad = false, staging_bad = false;
    bool snapshot_bad = false, snapshot_seq_bad = false;
    bool terminal_unknown = false, terminal_pending = false;
    int poison_bad = -1, final_bad = -1;
    bool ambiguous_success = false;
};
const std::vector<std::uint32_t> image(expected_image.begin(), expected_image.end());

class Mock final : public Session {
public:
    Mock(Model& model, Space s) : m(model), space(s) {
        CHECK(m.live == 0);
        ++m.created;
        ++m.live;
        m.events.push_back({'C', space, 0, 0, m.created});
        if (m.created == m.mutate_session) m.regs[m.mutate_offset] = m.mutate_value;
    }
    ~Mock() override {
        --m.live;
        m.events.push_back({'D', space, 0, 0, m.created});
    }
    long workerPid() const noexcept override { return 200 + m.created; }
    bool uncertain() const noexcept override { return failed || m.ambiguous_success; }
    bool mayHaveOutstanding() const noexcept override { return failed || m.ambiguous_success; }
    bool operation(char op, std::uint64_t address, std::uint32_t value) {
        m.events.push_back({op, space, address, value, m.created});
        ++m.operations;
        if (m.operations == m.fail_at) { failed = true; return false; }
        return true;
    }
    modular_runtime::Read32 read32(std::uint64_t address) noexcept override {
        if (!operation('R', address, 0)) return {0, 3};
        if (space == Space::Ddr) {
            CHECK(address == ddr_base || address == ddr_base + 4);
            const auto i = static_cast<unsigned>((address - ddr_base) / 4);
            auto value = m.memory[i];
            if (!m.resets) { ++m.old_reads; CHECK(!m.writes); }
            else if (!m.starts) {
                ++m.poison_reads;
                if (static_cast<int>(i) == m.poison_bad) value ^= 1;
            } else {
                ++m.final_reads;
                if (static_cast<int>(i) == m.final_bad) value ^= 1;
            }
            return {value, 0};
        }
        CHECK(address >= control_base && address < control_base + 0x200);
        const auto offset = address - control_base;
        auto value = m.regs[offset];
        if (m.created == m.corrupt_session && offset == m.corrupt_offset &&
            ++m.matching_reads == m.corrupt_occurrence) value = m.corrupt_value;
        if (m.staging_bad && offset == 0x114) value ^= 1;
        if (m.snapshots && offset == 0x38 && m.snapshot_seq_bad) value ^= 1;
        return {value, 0};
    }
    std::uint8_t write32(std::uint64_t address, std::uint32_t value,
                         std::uint8_t strobes) noexcept override {
        CHECK(strobes == 15);
        ++m.writes;
        if (!operation('W', address, value)) return 3;
        if (space == Space::Ddr) {
            CHECK(m.resets == 1 && m.starts == 0 && m.old_reads == 2);
            CHECK(address == ddr_base || address == ddr_base + 4);
            m.memory[(address - ddr_base) / 4] = value;
            return 0;
        }
        const auto offset = address - control_base;
        if (offset == 0x14) {
            if (value == 0x30005) {
                CHECK(m.resets == 0 && m.old_reads == 2 && m.writes == 1);
                CHECK(m.created == 3 && m.regs[0xc] == 6 && m.regs[0x20] == 9);
                CHECK(m.regs[0x18] == 0x20000 && m.regs[0x38] == 2);
                ++m.resets;
                m.regs[0xc] = 0; m.regs[0x10] = 0; m.regs[0x20] = 0;
                m.regs[0x30] = 0; m.regs[0x34] = 0; m.regs[0x38] = 0;
                m.regs[0x24] = 0; m.regs[0x28] = 0; m.regs[0x2c] = 0;
            } else if (value == 0x40001) {
                CHECK(m.resets == 1 && m.starts == 0 && m.clears == 1);
                CHECK(m.created == 5 && m.poison_reads == 2 && m.program == image);
                CHECK(m.memory[0] == 0xdeadc0de && m.memory[1] == 0xcafebabe);
                CHECK(m.regs[0x24] == 0 && m.regs[0x28] == 0 && m.regs[0x2c] == 15);
                CHECK(m.regs[0x10] == 1 && m.regs[0x104] == 1);
                ++m.starts;
                m.regs[0xc] = m.stuck ? 5 : (m.fault ? 4 : (m.contradictory ? 7 : 6));
                m.regs[0x20] = m.stuck ? 0 : (m.fault ? 2 : 1);
                if (m.terminal_unknown) m.regs[0xc] |= 8;
                if (m.terminal_pending) m.regs[0x20] |= 8;
                if (!m.stuck && !m.fault) m.memory = {0x1123, 0x1123};
            } else if (value == 0x50006) {
                CHECK(m.starts == 1 && m.snapshots == 0 && !m.stuck && !m.fault);
                ++m.snapshots;
                m.regs[0x30] = m.snapshot_bad ? 8 : 7;
                m.regs[0x34] = 0; m.regs[0x38] = 5; m.regs[0x20] |= 8;
            } else CHECK(false); // No retry/reset/halt/other sequence allowed.
            m.regs[0x18] = value & 0xffff0000;
            if (m.ack_bad) m.regs[0x18] ^= 0x10000;
            if (m.reject) m.regs[0x18] |= 3;
        } else if (offset == 0x20) {
            CHECK(value == 15 && m.regs[0x20] == 0 && m.resets == 1 && m.starts == 0);
            ++m.clears; // Real forwarded W1C, not a fake successful write.
        } else if (offset == 0x11c) {
            CHECK(m.resets == 1 && !m.starts);
            if (value == 0) {
                m.program.clear(); m.regs[0x104] = 0;
            } else if (value == 1) {
                CHECK(m.regs[0x110] == m.program.size() * 4);
                m.program.push_back(m.regs[0x114]);
            } else if (value == 2) {
                CHECK(m.program == image && m.regs[0x110] == 0 && m.regs[0x118] == 7);
                m.regs[0x104] = 1; m.regs[0x108] = 0; m.regs[0x10c] = 7;
            } else CHECK(false);
        } else {
            CHECK(m.resets == 1 && m.created == 5 && !m.starts);
            m.regs[offset] = value;
        }
        return 0;
    }
private:
    Model& m;
    Space space;
    bool failed = false;
};
modular_relaunch::Result execute(Model& m) {
    auto r = modular_relaunch::run(image, 3, [&](Space space) -> std::unique_ptr<Session> {
        if (m.created + 1 == m.construct_fail) return {};
        return std::make_unique<Mock>(m, space);
    });
    CHECK(m.live == 0);
    return r;
}
void tests() {
    ++cases;
    Model good;
    const auto r = execute(good);
    CHECK(r.ok && !r.gpu_may_be_running && !r.diagnostic.uncertain);
    CHECK(!r.diagnostic.may_have_outstanding && r.sessions.size() == 6);
    CHECK(r.initial_valid && r.initial.pending == 9 && r.initial.ack == 0x20000);
    CHECK(r.old_snapshot_mask == 15 && r.old_snapshot.sequence == 2 && r.old_snapshot.value == 7);
    CHECK(r.old_memory_mask == 3 && r.old_memory[0] == 0x1123 && r.old_memory[1] == 0x1123);
    CHECK(r.reset_valid && r.reset.ack == 0x30000 && r.reset_enabled_valid && !r.reset_enabled);
    CHECK(r.completion.status == 6 && r.completion.pending == 1 && r.completion.polls == 1);
    CHECK(r.snapshot.value == 7 && r.snapshot.sequence == 5);
    CHECK(r.poison_valid_mask == 3 && r.memory_valid_mask == 3);
    CHECK(good.resets == 1 && good.starts == 1 && good.snapshots == 1 && good.clears == 1);
    CHECK(good.old_reads == 2 && good.poison_reads == 2 && good.final_reads == 2);
    CHECK(r.sessions[0].writes == 0 && r.sessions[1].writes == 0 && r.sessions[5].writes == 0);
    CHECK(r.sessions[2].writes == 1 && r.sessions[3].writes == 2);
    std::vector<Space> spaces;
    bool live = false;
    std::vector<std::uint32_t> commands;
    for (const auto& e : good.events) {
        if (e.op == 'C') { CHECK(!live); live = true; spaces.push_back(e.space); }
        else if (e.op == 'D') { CHECK(live); live = false; }
        else {
            CHECK(live);
            if (e.op == 'W' && e.address == control_base + 0x14) commands.push_back(e.value);
        }
    }
    CHECK(!live);
    CHECK((spaces == std::vector<Space>{Space::Control, Space::Ddr, Space::Control,
                                       Space::Ddr, Space::Control, Space::Ddr}));
    CHECK((commands == std::vector<std::uint32_t>{0x30005, 0x40001, 0x50006}));

    // Every bit of every initial gate: unknown/reserved bits fail closed too.
    for (auto offset : {0u, 4u, 8u, 0x100u, 0xcu, 0x20u, 0x18u,
                       0x104u, 0x108u, 0x10cu, 0x10u, 0x38u, 0x30u, 0x34u}) {
        for (unsigned bit = 0; bit < 32; ++bit) {
            ++cases;
            Model m; m.regs[offset] ^= 1u << bit;
            const auto bad = execute(m);
            CHECK(!bad.ok && m.writes == 0 && m.created == 1);
            CHECK(!bad.diagnostic.uncertain && !m.resets && !m.starts);
        }
    }
    for (unsigned i = 0; i < 2; ++i) {
        ++cases;
        Model m; m.memory[i] ^= 1;
        auto bad = execute(m);
        CHECK(!bad.ok && m.writes == 0 && m.created == 2 && m.old_reads == i + 1);
    }
    // Explicit pending1 (the captured pre-snapshot completion) is NOT pending9.
    for (auto pending : {0u, 1u, 8u, 11u, 13u, 15u}) {
        ++cases;
        Model m; m.regs[0x20] = pending;
        CHECK(!execute(m).ok && !m.writes);
    }
    for (auto status : {0u, 1u, 4u, 5u, 7u}) {
        ++cases;
        Model m; m.regs[0xc] = status;
        CHECK(!execute(m).ok && !m.writes);
    }
    // Torn old snapshot must abort on its second sequence read.
    for (unsigned session : {1u, 3u}) {
        ++cases;
        Model m; m.corrupt_session = session; m.corrupt_offset = 0x38;
        m.corrupt_occurrence = 2; m.corrupt_value = 3;
        CHECK(!execute(m).ok && !m.writes && !m.resets);
    }
    // A changed owner/state at pre-reset discovery still cannot cause reset.
    for (auto offset : {0u, 4u, 8u, 0x100u, 0xcu, 0x20u, 0x18u,
                       0x104u, 0x108u, 0x10cu, 0x10u, 0x38u, 0x30u, 0x34u}) {
        ++cases;
        Model m; m.mutate_session = 3; m.mutate_offset = offset;
        m.mutate_value = m.regs[offset] ^ 1;
        CHECK(!execute(m).ok && !m.writes && !m.resets && m.created == 3);
    }
    // Full post-reset tuple and ENABLE, not Runtime's partial idle mask alone.
    for (auto offset : {0u, 4u, 8u, 0x100u, 0xcu, 0x20u, 0x18u,
                       0x104u, 0x108u, 0x10cu, 0x10u}) {
        ++cases;
        Model m; m.corrupt_session = 3; m.corrupt_offset = offset;
        // Discovery before reset; softReset adds reads of status/pending/ACK/loader.
        m.corrupt_occurrence = (offset == 0xc || offset == 0x20) ? 4 :
            (offset == 0x18 ? 5 : (offset == 0x104 ? 3 : 2));
        // ENABLE read before reset and after validation is occurrence 2.
        std::uint32_t expected = m.regs[offset];
        if (offset == 0xc || offset == 0x20 || offset == 0x10) expected = 0;
        if (offset == 0x18) expected = 0x30000;
        m.corrupt_value = expected ^ 0x80000000;
        auto bad = execute(m);
        CHECK(!bad.ok && m.resets == 1 && m.writes == 1 && m.created == 3);
        CHECK(m.poison_reads == 0 && !m.starts);
    }
    // Rediscovery after poisoning cannot adopt a changed terminal/reset state.
    for (auto offset : {0u, 4u, 8u, 0x100u, 0xcu, 0x20u, 0x18u,
                       0x104u, 0x108u, 0x10cu, 0x10u}) {
        ++cases;
        Model m; m.mutate_session = 5; m.mutate_offset = offset;
        m.mutate_value = (offset == 0x18 ? 0x30000u :
            ((offset == 0xc || offset == 0x20 || offset == 0x10) ? 0u : m.regs[offset])) ^ 1;
        CHECK(!execute(m).ok && m.resets == 1 && m.writes == 3 && !m.starts);
    }
    for (int i : {0, 1}) {
        ++cases;
        Model m; m.poison_bad = i;
        auto bad = execute(m);
        CHECK(!bad.ok && m.resets == 1 && m.created == 4 && !m.starts);
        CHECK(m.writes == static_cast<unsigned>(i + 2) && m.poison_reads == static_cast<unsigned>(i + 1));
        ++cases;
        Model n; n.final_bad = i;
        auto final = execute(n);
        CHECK(!final.ok && !final.gpu_may_be_running && n.final_reads == static_cast<unsigned>(i + 1));
    }
    for (auto member : {&Model::stuck, &Model::fault, &Model::contradictory,
                        &Model::reject, &Model::ack_bad, &Model::staging_bad,
                        &Model::snapshot_bad, &Model::snapshot_seq_bad,
                        &Model::terminal_unknown, &Model::terminal_pending}) {
        ++cases;
        Model m; m.*member = true;
        auto bad = execute(m);
        CHECK(!bad.ok && m.resets == 1 && !m.final_reads && bad.memory_valid_mask == 0);
        if (m.stuck) {
            CHECK(bad.runtime_error == static_cast<int>(modular_runtime::Error::Timeout));
            CHECK(bad.gpu_may_be_running && !bad.diagnostic.uncertain);
            CHECK(!bad.diagnostic.may_have_outstanding && !m.snapshots);
        }
        if (m.fault || m.contradictory) CHECK(bad.gpu_may_be_running && !m.snapshots);
        if (m.snapshot_bad || m.snapshot_seq_bad) CHECK(!bad.gpu_may_be_running);
        if (m.terminal_unknown || m.terminal_pending)
            CHECK(bad.gpu_may_be_running && !m.snapshots);
    }
    {
        ++cases;
        Model m; m.corrupt_session = 5; m.corrupt_offset = 0x34;
        m.corrupt_occurrence = 1; m.corrupt_value = 1;
        const auto bad = execute(m);
        CHECK(!bad.ok && !m.final_reads && !bad.gpu_may_be_running);
        CHECK(bad.snapshot_valid && bad.snapshot.value == 0x100000007ull);
    }
    // Every single forwarded operation fails once: NO next I/O, reset, retry,
    // diagnostic read or session. Prefix is identical to successful execution.
    for (unsigned i = 1; i <= good.operations; ++i) {
        ++cases; ++injections;
        Model m; m.fail_at = i;
        auto bad = execute(m);
        CHECK(!bad.ok && m.operations == i);
        CHECK(bad.diagnostic.uncertain && bad.diagnostic.may_have_outstanding);
        CHECK(bad.diagnostic.transport_error == 3 && bad.sessions.back().uncertain);
        CHECK(bad.sessions.back().may_have_outstanding && m.events.back().op == 'D');
        CHECK(bad.gpu_may_be_running == (std::string_view(bad.phase) == "start" ||
                        std::string_view(bad.phase) == "wait"));
        std::vector<Event> expected, actual;
        for (const auto& e : good.events) if (e.op == 'R' || e.op == 'W') expected.push_back(e);
        for (const auto& e : m.events) if (e.op == 'R' || e.op == 'W') actual.push_back(e);
        CHECK(actual.size() == i);
        for (unsigned j = 0; j < i; ++j) {
            CHECK(actual[j].op == expected[j].op && actual[j].space == expected[j].space);
            CHECK(actual[j].address == expected[j].address && actual[j].value == expected[j].value);
        }
    }
    for (unsigned session = 1; session <= 6; ++session) {
        ++cases;
        Model m; m.construct_fail = session;
        auto bad = execute(m);
        CHECK(!bad.ok && m.created == session - 1 && bad.sessions.size() == session);
        CHECK(bad.sessions.back().worker_pid == -1);
    }
    {
        ++cases;
        Model m; m.ambiguous_success = true;
        CHECK(!execute(m).ok && !m.writes && m.created == 1);
    }
    {
        ++cases;
        auto bad = modular_relaunch::run(image, 3, [](Space) -> std::unique_ptr<Session> {
            throw std::runtime_error("offline construction failure");
        });
        CHECK(!bad.ok && bad.sessions.size() == 1 && bad.sessions[0].worker_pid == -1);
    }
    {
        ++cases;
        unsigned calls = 0;
        auto factory = [&](Space) -> std::unique_ptr<Session> { ++calls; return {}; };
        auto wrong = image; wrong[0] ^= 1;
        CHECK(!modular_relaunch::run(wrong, 1, factory).ok);
        CHECK(!modular_relaunch::run(image, 0, factory).ok);
        CHECK(!modular_relaunch::run(image, 1000001, factory).ok && calls == 0);
    }
}
} // namespace
int main(int argc, char** argv) {
    if (argc == 2 && std::string_view(argv[1]) == "--json-fixtures") {
        Model good, timeout, transport, poison;
        timeout.stuck = true; transport.fail_at = 17; poison.poison_bad = 0;
        for (auto* m : {&good, &timeout, &transport, &poison})
            std::cout << modular_relaunch::json(execute(*m)) << '\n';
        return 0;
    }
    tests();
    std::cout << "PASS " << cases << " cases, " << checks << " checks, "
              << injections << " injected transport failures\n";
}