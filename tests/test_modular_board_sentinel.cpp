#include "modular_board_sentinel.h"

#include <cstdlib>
#include <fcntl.h>
#include <iostream>
#include <map>
#include <sstream>
#include <string_view>
#include <utility>

using namespace modular_sentinel;
namespace {
unsigned checks = 0, cases = 0, injections = 0;
void check(bool condition, const char* text, int line) {
    ++checks;
    if (!condition) {
        std::cerr << "FAIL " << line << ": " << text << '\n';
        std::exit(1);
    }
}
#define CHECK(x) check(bool(x), #x, __LINE__)
struct Event { char operation; Space space; std::uint64_t address; std::uint32_t value; };
struct Model {
    std::map<std::uint64_t, std::uint32_t> regs {
        {0, 0x4d435301}, {4, 0x10000}, {8, 15}, {0x100, 0x4c445231}};
    std::vector<std::uint32_t> program;
    std::array<std::uint32_t, 2> memory {};
    std::vector<Event> events;
    unsigned live = 0, created = 0, operations = 0, fail_at = 0;
    unsigned starts = 0, snapshots = 0, writes = 0;
    bool stuck = false, fault = false, poison_bad = false, result_bad = false;
    bool snap_seq_bad = false, snap_value_bad = false, second_busy = false;
    bool second_identity_bad = false, staging_bad = false, ack_bad = false;
    bool command_reject = false, contradictory = false;
    bool result_first_bad = false;
};
class MockSession final : public Session {
public:
    MockSession(Model& model, Space space) : m(model), space(space) {
        CHECK(m.live == 0);
        ++m.live;
        ++m.created;
        m.events.push_back({'C', space, 0, 0});
        if (m.created == 3 && m.second_busy) m.regs[0xc] = 1;
        if (m.created == 3 && m.second_identity_bad) m.regs[0] ^= 1;
    }
    ~MockSession() override {
        --m.live;
        m.events.push_back({'D', space, 0, 0});
    }
    long workerPid() const noexcept override { return 100 + m.created; }
    bool uncertain() const noexcept override { return failed; }
    bool mayHaveOutstanding() const noexcept override { return failed; }
    bool operation(char op, std::uint64_t address, std::uint32_t value) {
        m.events.push_back({op, space, address, value});
        ++m.operations;
        if (m.fail_at == m.operations) { failed = true; return false; }
        return true;
    }
    modular_runtime::Read32 read32(std::uint64_t address) noexcept override {
        if (!operation('R', address, 0)) return {0, 3};
        if (space == Space::Ddr) {
            CHECK(address == ddr_base || address == ddr_base + 4);
            auto value = m.memory[(address - ddr_base) / 4];
            if (m.poison_bad && !m.starts) value ^= 1;
            return {value, 0};
        }
        CHECK(address >= control_base && address < control_base + 0x200);
        const auto offset = address - control_base;
        auto value = m.regs[offset];
        if (m.staging_bad && offset == 0x114) value ^= 1;
        if (m.snap_seq_bad && offset == 0x38) value ^= 1;
        return {value, 0};
    }
    std::uint8_t write32(std::uint64_t address, std::uint32_t value,
                         std::uint8_t strobes) noexcept override {
        CHECK(strobes == 15);
        ++m.writes;
        if (!operation('W', address, value)) return 3;
        if (space == Space::Ddr) {
            CHECK(!m.starts);
            CHECK(address == ddr_base || address == ddr_base + 4);
            m.memory[(address - ddr_base) / 4] = value;
            return 0;
        }
        CHECK(address >= control_base && address < control_base + 0x200);
        const auto off = address - control_base;
        CHECK(off != 0x20); // No hardware IRQ clear, including during start.
        if (off == 0x11c) {
            if (value == 0) { m.program.clear(); m.regs[0x104] = 0; }
            else if (value == 1) {
                CHECK(m.regs[0x110] == m.program.size() * 4);
                m.program.push_back(m.regs[0x114]);
            } else if (value == 2) {
                CHECK(m.program == std::vector<std::uint32_t>(expected_image.begin(), expected_image.end()));
                CHECK(m.regs[0x110] == 0 && m.regs[0x118] == 7);
                m.regs[0x104] = 1;
                m.regs[0x108] = 0;
                m.regs[0x10c] = 7;
            } else CHECK(false);
        } else if (off == 0x14) {
            const auto opcode = value & 0xffff;
            CHECK(opcode == 1 || opcode == 6); // Never reset/halt/retry.
            m.regs[0x18] = value & 0xffff0000;
            if (m.ack_bad) m.regs[0x18] ^= 0x10000;
            if (m.command_reject) { m.regs[0x18] |= 3; return 0; }
            if (opcode == 1) {
                CHECK(m.starts == 0);
                CHECK(m.regs[0x24] == 0 && m.regs[0x28] == 0 && m.regs[0x2c] == 15);
                CHECK(m.memory[0] == 0xdead && m.memory[1] == 0xbeef);
                ++m.starts;
                m.regs[0xc] = m.stuck ? 5 : (m.fault ? 4 : 6);
                m.regs[0x20] = m.stuck ? 0 : (m.fault ? 2 : 1);
                if (m.contradictory) m.regs[0xc] = 7;
                if (!m.stuck && !m.fault)
                    m.memory = {m.result_first_bad ? 0u : 0x1123u, m.result_bad ? 0u : 0x1123u};
            } else {
                ++m.snapshots;
                m.regs[0x38] = value >> 16;
                m.regs[0x30] = m.snap_value_bad ? 8 : 7;
                m.regs[0x34] = 0;
                m.regs[0x20] |= 8;
            }
        } else m.regs[off] = value;
        return 0;
    }
private:
    Model& m;
    Space space;
    bool failed = false;
};
const std::vector<std::uint32_t> image(expected_image.begin(), expected_image.end());
Result execute(Model& m) {
    auto r = run(image, 3, [&](Space space) { return std::make_unique<MockSession>(m, space); });
    CHECK(m.live == 0);
    return r;
}
template<class F> void invalid(F operation) {
    ++cases;
    bool caught = false;
    try { operation(); } catch (const std::invalid_argument&) { caught = true; }
    CHECK(caught);
}
std::string imageText() {
    return "00001537\n12350513\n600005b7\n00a5a023\n0005a503\n00a5a223\n0000302b\n";
}
Options options(std::vector<std::string> args) {
    std::vector<const char*> pointers;
    for (const auto& a : args) pointers.push_back(a.c_str());
    return parseOptions(static_cast<int>(pointers.size()), pointers.data());
}
void parsers() {
    ++cases;
    CHECK(descriptorAccepted(O_RDWR, true, false));
    CHECK(descriptorAccepted(O_RDWR | O_SYNC, true, true));
    CHECK(!descriptorAccepted(O_RDWR, true, true));
    CHECK(!descriptorAccepted(O_RDWR | O_DSYNC, true, true));
    CHECK(!descriptorAccepted(-1, true, true));
    CHECK(!descriptorAccepted(O_RDONLY | O_SYNC, true, true));
    CHECK(!descriptorAccepted(O_WRONLY | O_SYNC, true, true));
    CHECK(!descriptorAccepted(O_RDWR | O_SYNC, false, true));
    CHECK(!descriptorAccepted(O_RDWR | O_SYNC, false, false));
    std::istringstream good(imageText());
    CHECK(parseImage(good) == image);
    auto no_newline = imageText(); no_newline.pop_back();
    std::istringstream final_line(no_newline);
    CHECK(parseImage(final_line) == image);
    for (auto bad : {std::string{}, std::string("00001537\n"), imageText() + "00000000\n",
                     imageText() + "\n", std::string("garbage\n"),
                     std::string("0x001537\n") + imageText().substr(9),
                     std::string("00001538\n") + imageText().substr(9),
                     std::string(" 0001537\n") + imageText().substr(9),
                     std::string("00001537\r\n") + imageText().substr(9)})
        invalid([&] { std::istringstream in(bad); parseImage(in); });
    std::vector<std::string> base {"sentinel", "--control-fd", "3", "--ddr-fd", "4",
        "--image", "sentinel.hex", "--timeout-ms", "1000", "--poll-budget", "3"};
    auto o = options(base);
    CHECK(o.control_fd == 3 && o.ddr_fd == 4 && o.timeout_ms == 1000 && o.poll_budget == 3);
    for (auto change : std::vector<std::pair<unsigned, std::string>> {
            {1, "--unknown"}, {3, "--control-fd"}, {2, "-1"}, {2, "2147483648"},
            {2, "3junk"}, {2, "+3"}, {4, "3"}, {6, ""}, {8, "0"}, {8, "1001"},
            {8, "18446744073709551616"}, {10, "0"}, {10, "1000001"}, {10, "0x"}}) {
        auto args = base; args[change.first] = change.second;
        invalid([&] { options(args); });
    }
    invalid([&] { auto args = base; args.pop_back(); options(args); });
    invalid([&] { auto args = base; args.push_back("extra"); options(args); });
    base[2] = "0x3"; base[4] = "0x4";
    CHECK(options(base).ddr_fd == 4);
    ++cases;
    unsigned calls = 0;
    auto factory = [&](Space) -> std::unique_ptr<Session> { ++calls; return {}; };
    auto wrong = image; wrong[0] ^= 1;
    CHECK(!run(wrong, 1, factory).ok && calls == 0);
    CHECK(!run(image, 0, factory).ok && calls == 0);
    CHECK(!run(image, 1000001, factory).ok && calls == 0);
}
void flow() {
    ++cases;
    Model good;
    auto r = execute(good);
    CHECK(r.ok && !r.gpu_may_be_running && !r.diagnostic.uncertain);
    CHECK(r.sessions.size() == 4 && good.starts == 1 && good.snapshots == 1);
    CHECK(r.poison_valid_mask == 3 && r.memory_valid_mask == 3);
    CHECK(r.snapshot.value == 7 && r.snapshot.sequence == 2 && r.completion.polls == 1);
    CHECK(r.sessions[0].writes == 0 && r.sessions[3].writes == 0);
    CHECK(r.sessions[2].suppressed_irq_clears == 1);
    CHECK(r.sessions[0].observed_mask == 1023 && r.sessions[0].observed[0] == 0x4d435301);
    CHECK(json(r).find("\"result\":\"PASS\"") != std::string::npos);
    std::vector<Space> created;
    bool live = false;
    for (const auto& e : good.events) {
        if (e.operation == 'C') { CHECK(!live); live = true; created.push_back(e.space); }
        else if (e.operation == 'D') { CHECK(live); live = false; }
        else CHECK(live);
    }
    CHECK((created == std::vector<Space>{Space::Control, Space::Ddr, Space::Control, Space::Ddr}));
    CHECK(good.events[0].operation == 'C' && good.events[11].operation == 'D');
    CHECK(good.events[13].operation == 'W' && good.events[13].value == 0xdead);
    CHECK(good.events[14].operation == 'R');
    CHECK(good.events[15].operation == 'W' && good.events[15].value == 0xbeef);
    CHECK(good.events[16].operation == 'R');

    for (auto offset : {0u, 4u, 8u, 0x100u, 0xcu, 0x20u, 0x18u, 0x104u, 0x108u, 0x10cu}) {
        ++cases;
        Model m; m.regs[offset] ^= 1;
        auto bad = execute(m);
        CHECK(!bad.ok && m.writes == 0 && m.created == 1 && m.starts == 0);
        CHECK(!bad.diagnostic.uncertain);
    }
    // All fresh-idle status bits (including halted/unknown bits) fail closed.
    for (unsigned bit = 0; bit < 32; ++bit) {
        ++cases;
        Model m; m.regs[0xc] = 1u << bit;
        CHECK(!execute(m).ok && m.writes == 0);
    }
    {
        ++cases;
        Model m; m.regs[8] = 31;
        CHECK(!execute(m).ok && m.writes == 0);
    }
    for (auto member : {&Model::second_busy, &Model::second_identity_bad}) {
        ++cases;
        Model m; m.*member = true;
        CHECK(!execute(m).ok && m.created == 3 && m.writes == 2 && m.starts == 0);
    }
    {
        ++cases;
        Model m; m.poison_bad = true;
        auto bad = execute(m);
        CHECK(!bad.ok && m.created == 2 && m.writes == 1 && !m.starts);
        CHECK(bad.poison_valid_mask == 1 && bad.memory_valid_mask == 0);
    }
    for (auto member : {&Model::stuck, &Model::fault, &Model::snap_seq_bad,
                        &Model::snap_value_bad, &Model::staging_bad, &Model::ack_bad,
                        &Model::command_reject, &Model::contradictory}) {
        ++cases;
        Model m; m.*member = true;
        auto bad = execute(m);
        CHECK(!bad.ok && m.created == 3 && bad.memory_valid_mask == 0);
        if (m.stuck) {
            CHECK(bad.runtime_error == static_cast<int>(modular_runtime::Error::Timeout));
            CHECK(bad.gpu_may_be_running && !bad.diagnostic.uncertain);
            CHECK(!bad.diagnostic.may_have_outstanding && m.snapshots == 0);
        }
        if (m.fault) CHECK(m.snapshots == 0);
        if (m.snap_seq_bad) CHECK(bad.diagnostic.uncertain);
    }
    {
        ++cases;
        Model m; m.result_bad = true;
        auto bad = execute(m);
        CHECK(!bad.ok && m.created == 4 && bad.memory_valid_mask == 3);
        CHECK(bad.memory[0] == 0x1123 && bad.memory[1] == 0);
    }
    {
        ++cases;
        Model m; m.result_first_bad = true;
        auto bad = execute(m);
        CHECK(!bad.ok && bad.memory_valid_mask == 1);
        CHECK(bad.sessions.back().reads == 1 && bad.sessions.back().writes == 0);
    }
    // Every forwarded read/write failure: no next access, worker or retry.
    for (unsigned i = 1; i <= good.operations; ++i) {
        ++cases; ++injections;
        Model m; m.fail_at = i;
        auto bad = execute(m);
        CHECK(!bad.ok && m.operations == i);
        CHECK(bad.diagnostic.uncertain && bad.diagnostic.may_have_outstanding);
        CHECK(bad.diagnostic.transport_error == 3);
        CHECK(bad.sessions.back().worker_pid > 0 && bad.sessions.back().uncertain);
        CHECK(bad.sessions.back().may_have_outstanding);
        CHECK(m.events.back().operation == 'D');
    }
    {
        ++cases;
        auto bad = run(image, 1, [](Space) -> std::unique_ptr<Session> {
            throw std::runtime_error("construction failed");
        });
        CHECK(!bad.ok && bad.sessions.size() == 1 && bad.sessions[0].worker_pid == -1);
    }
}
} // namespace
int main(int argc, char** argv) {
    // Test executable only: serialize complete mock runs for Python JSON checks.
    if (argc == 2 && std::string_view(argv[1]) == "--json-fixtures") {
        Model success, timeout, transport_failure, poison_failure;
        timeout.stuck = true;
        transport_failure.fail_at = 13;
        poison_failure.poison_bad = true;
        for (auto* m : {&success, &timeout, &transport_failure, &poison_failure})
            std::cout << json(execute(*m)) << '\n';
        return 0;
    }
    parsers(); flow();
    std::cout << "PASS " << cases << " cases, " << checks << " checks, "
              << injections << " injected transport failures\n";
}