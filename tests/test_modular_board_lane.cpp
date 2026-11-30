#include "modular_board_lane.h"
#include <fcntl.h>
#include <cstdlib>
#include <iostream>
#include <map>
#include <string_view>

namespace {
namespace lane = modular_lane;
using namespace modular_sentinel;
unsigned checks = 0, cases = 0, injections = 0;
void check(bool v, int line) {
    ++checks; if (!v) { std::cerr << "FAIL lane policy line " << line << '\n'; std::exit(1); }
}
#define CHECK(x) check(bool(x), __LINE__)
struct Event {
    Space space; char op; std::uint64_t address; std::uint32_t value;
    unsigned session;
    bool operator==(const Event& e) const {
        return space == e.space && op == e.op && address == e.address && value == e.value && session == e.session;
    }
};
struct Model {
    std::map<unsigned, std::uint32_t> regs {
        {0,0x4d435301},{4,0x10000},{8,15},{0x100,0x4c445231},
        {0xc,6},{0x10,1},{0x20,9},{0x18,0x50000},
        {0x104,1},{0x108,0},{0x10c,7},{0x38,5},{0x30,7},{0x34,0}};
    std::map<unsigned, std::uint32_t> memory {{0,0x1123},{4,0x1123}};
    std::vector<std::uint32_t> image;
    std::vector<Event> events;
    unsigned live = 0, sessions = 0, ops = 0, fail_at = 0, writes = 0;
    unsigned resets = 0, starts = 0, snapshots = 0, clears = 0, old_reads = 0;
    unsigned construct_fail = 0, mutate_session = 0, mutate_offset = 0, mutate_value = 0;
    unsigned corrupt_session = 0, corrupt_offset = 0, corrupt_occurrence = 0, matches = 0;
    std::uint32_t corrupt_value = 0;
    unsigned corrupt_at = 0, fault_run = 0;
    int bad_final = -1, bad_poison = -1;
    bool stuck = false, fault = false, contradictory = false, unknown = false;
    bool ack_bad = false, snapshot_bad = false, staging_bad = false, ambiguous = false;
};
class Mock final : public Session {
    Model& m; Space space; bool failed = false;
    bool op(char type, std::uint64_t address, std::uint32_t value) {
        m.events.push_back({space,type,address,value,m.sessions}); ++m.ops;
        if (m.ops == m.fail_at) { failed = true; return false; } return true;
    }
public:
    Mock(Model& model, Space s) : m(model), space(s) {
        CHECK(m.live == 0); ++m.live; ++m.sessions;
        if (m.sessions == m.mutate_session) m.regs[m.mutate_offset] = m.mutate_value;
    }
    ~Mock() override { CHECK(m.live == 1); --m.live; }
    long workerPid() const noexcept override { return 1000 + m.sessions; }
    bool uncertain() const noexcept override { return failed || m.ambiguous; }
    bool mayHaveOutstanding() const noexcept override { return failed || m.ambiguous; }
    modular_runtime::Read32 read32(std::uint64_t address) noexcept override {
        if (!op('R',address,0)) return {0,3};
        if (space == Space::Ddr) {
            CHECK(address >= ddr_base);
            unsigned offset = unsigned(address - ddr_base);
            bool allowed = false; int slot = 0;
            for (auto o : lane::offsets) { if (o == offset) { allowed = true; break; } ++slot; }
            CHECK(allowed);
            auto value = m.memory[offset];
            if (!m.resets) { CHECK(!m.writes && offset < 8); ++m.old_reads; }
            if (m.resets > m.starts && m.starts == m.fault_run && slot == m.bad_poison) value ^= 1;
            if (m.starts == m.fault_run + 1 && m.starts == m.snapshots && slot == m.bad_final) value ^= 1;
            return {value,0};
        }
        CHECK(address >= control_base && address < control_base + 0x120);
        unsigned offset = unsigned(address - control_base);
        auto value = m.regs[offset];
        if (m.sessions == m.corrupt_session && offset == m.corrupt_offset &&
            ++m.matches == m.corrupt_occurrence) value = m.corrupt_value;
        if (m.staging_bad && offset == 0x114) value ^= 1;
        if (m.ops == m.corrupt_at) value ^= 0x80000000u;
        return {value,0};
    }
    std::uint8_t write32(std::uint64_t address, std::uint32_t value,
                         std::uint8_t strobes) noexcept override {
        CHECK(strobes == 15); ++m.writes;
        if (!op('W',address,value)) return 3;
        CHECK(m.old_reads == 2);
        if (space == Space::Ddr) {
            CHECK(m.resets == m.starts + 1);
            unsigned offset = unsigned(address - ddr_base), slot = 0;
            while (slot < lane::offsets.size() && lane::offsets[slot] != offset) ++slot;
            CHECK(slot >= 2 && slot < lane::offsets.size());
            CHECK(value == lane::poison(m.starts,slot)); m.memory[offset] = value; return 0;
        }
        unsigned offset = unsigned(address - control_base);
        if (offset == 0x14) {
            const unsigned seq = value >> 16, opcode = value & 0xffff;
            if (opcode == 5) {
                CHECK(m.resets == m.starts && m.starts == m.snapshots);
                CHECK(seq == 6 + 3 * m.resets);
                CHECK(m.regs[0xc] == 6 && m.regs[0x20] == 9 && m.regs[0x10] == 1);
                CHECK(m.regs[0x18] == (seq - 1) << 16 && m.regs[0x38] == seq - 1);
                CHECK(m.regs[0x30] == (m.resets ? 8u : 7u));
                ++m.resets;
                for (auto o : {0xcu,0x10u,0x20u,0x24u,0x28u,0x2cu,0x30u,0x34u,0x38u}) m.regs[o] = 0;
            } else if (opcode == 1) {
                CHECK(m.resets == m.starts + 1 && m.clears == m.resets);
                CHECK(seq == 7 + 3 * m.starts);
                CHECK(m.image == std::vector<std::uint32_t>(lane::program.begin(),lane::program.end()));
                CHECK(m.regs[0x2c] == lane::masks[m.starts] && m.regs[0x24] == 0 && m.regs[0x28] == 0);
                for (unsigned i = 0; i < lane::offsets.size(); ++i)
                    CHECK(m.memory[lane::offsets[i]] == (i < 2 ? 0x1123 : lane::poison(m.starts,i)));
                const bool bad_run = m.starts == m.fault_run;
                ++m.starts;
                m.regs[0xc] = bad_run && m.stuck ? 5 : bad_run && m.fault ? 4 :
                    bad_run && m.contradictory ? 7 : bad_run && m.unknown ? 14 : 6;
                m.regs[0x20] = bad_run && m.stuck ? 0 : bad_run && m.fault ? 2 : 1;
                if (!bad_run || (!m.stuck && !m.fault)) {
                    // POLICY fixture only: real execution is tested separately by singleCoreSystemTick.
                    m.memory[0x100] = 0x321; m.memory[0x140] = 0x322;
                }
            } else if (opcode == 6) {
                CHECK(m.starts == m.snapshots + 1 && seq == 8 + 3 * m.snapshots);
                ++m.snapshots; m.regs[0x30] = m.snapshot_bad ? 9 : 8;
                m.regs[0x34] = 0; m.regs[0x38] = seq; m.regs[0x20] |= 8;
            } else CHECK(false);
            m.regs[0x18] = (seq << 16) ^ (m.ack_bad ? 0x10000 : 0);
        } else if (offset == 0x20) {
            CHECK(value == 15 && m.regs[0x20] == 0 && m.resets == m.starts + 1);
            ++m.clears;
        } else if (offset == 0x11c) {
            CHECK(m.resets == m.starts + 1);
            if (value == 0) { m.image.clear(); m.regs[0x104] = 0; }
            else if (value == 1) {
                CHECK(m.regs[0x110] == m.image.size() * 4); m.image.push_back(m.regs[0x114]);
            } else if (value == 2) {
                CHECK(m.image.size() == 8 && m.regs[0x118] == 8 && m.regs[0x110] == 0);
                m.regs[0x104] = 1; m.regs[0x108] = 0; m.regs[0x10c] = 8;
            } else CHECK(false);
        } else { CHECK(m.resets == m.starts + 1); m.regs[offset] = value; }
        return 0;
    }
};
lane::Result execute(Model& m) {
    ++cases;
    auto r = lane::run(3,[&](Space s) -> std::unique_ptr<Session> {
        if (m.sessions + 1 == m.construct_fail) return {};
        return std::make_unique<Mock>(m,s);
    });
    CHECK(!m.live); return r;
}
void tests() {
    Model good; auto r = execute(good);
    CHECK(r.ok && r.runs.size() == 7 && r.sessions.size() == 30);
    CHECK(!r.gpu_may_be_running && !r.diagnostic.uncertain && !r.diagnostic.may_have_outstanding);
    CHECK(good.resets == 7 && good.starts == 7 && good.snapshots == 7 && good.clears == 7);
    CHECK(r.old_snapshot_mask == 15 && r.old_snapshot.sequence == 5 && r.old_snapshot.value == 7);
    CHECK(r.old_memory_mask == 3 && r.old_memory[0] == 0x1123 && r.old_memory[1] == 0x1123);
    for (unsigned n = 0; n < 7; ++n) {
        CHECK(r.runs[n].ok && r.runs[n].mask == lane::masks[n]);
        CHECK(r.runs[n].snapshot.sequence == 8 + 3 * n && r.runs[n].snapshot.value == 8);
        CHECK(r.runs[n].actual == r.runs[n].expected && r.runs[n].actual_valid == 0x3fff);
        CHECK(r.runs[n].poison_valid == 0x3fff);
        for (unsigned i = 0; i < 14; ++i) CHECK(r.runs[n].actual[i] == lane::expected(n,i));
    }
    // Initial full-width bitwise gate, not masked comparison.
    for (auto offset : {0u,4u,8u,0x100u,0xcu,0x10u,0x20u,0x18u,0x104u,0x108u,0x10cu,0x38u,0x30u,0x34u})
        for (unsigned bit = 0; bit < 32; ++bit) {
            Model m; m.regs[offset] ^= 1u << bit;
            CHECK(!execute(m).ok && !m.writes && m.sessions == 1);
        }
    for (unsigned i = 0; i < 2; ++i) {
        Model m; m.memory[i*4] ^= 1; CHECK(!execute(m).ok && !m.writes && m.sessions == 2);
    }
    // Every pre-reset gate on EVERY run; no extra reset after changed ownership/state.
    for (unsigned n = 0; n < 7; ++n)
        for (auto offset : {0u,4u,8u,0x100u,0xcu,0x10u,0x20u,0x18u,0x104u,0x108u,0x10cu,0x38u,0x30u,0x34u}) {
            Model m; m.mutate_session = 3 + 4*n; m.mutate_offset = offset;
            auto value = m.regs[offset];
            if (offset == 0x18) value = (5 + 3*n) << 16;
            if (offset == 0x38) value = 5 + 3*n;
            if (offset == 0x30 || offset == 0x10c) value = n ? 8 : 7;
            m.mutate_value = value ^ 0x80000000u;
            CHECK(!execute(m).ok && m.resets == n && m.starts == n);
        }
    // Torn read-only snapshot, both initial and every pre-reset gate.
    for (unsigned s : {1u,3u,7u,11u,15u,19u,23u,27u}) {
        Model m; m.corrupt_session = s; m.corrupt_offset = 0x38;
        m.corrupt_occurrence = 2; m.corrupt_value = 0xffffffff;
        auto bad = execute(m); CHECK(!bad.ok);
        CHECK(m.resets == (s == 1 ? 0u : (s - 3)/4));
    }
    // Reset and launch rediscovery plus terminal metadata on every run.
    for (unsigned n = 0; n < 7; ++n) {
        for (auto offset : {0u,4u,8u,0x100u,0xcu,0x10u,0x20u,0x18u,0x104u,0x108u,0x10cu,0x38u,0x30u,0x34u}) {
            Model m; m.mutate_session = 5 + 4*n; m.mutate_offset = offset;
            auto value = m.regs[offset];
            if (offset == 0xc || offset == 0x10 || offset == 0x20 || offset == 0x38 || offset == 0x30) value = 0;
            if (offset == 0x18) value = (6 + 3*n) << 16;
            if (offset == 0x10c) value = n ? 8 : 7;
            m.mutate_value = value ^ 0x80000000u;
            CHECK(!execute(m).ok && m.resets == n + 1 && m.starts == n);
        }
    }
    // Last read of each gate field in reset session is the post-reset check;
    // last read in launch session is exact terminal publication after snapshot.
    for (unsigned n = 0; n < 7; ++n) for (bool terminal : {false,true}) {
        const unsigned s = (terminal ? 5 : 3) + 4*n;
        for (auto offset : {0u,4u,8u,0x100u,0xcu,0x10u,0x20u,0x18u,0x104u,0x108u,0x10cu,0x38u,0x30u,0x34u}) {
            unsigned position = 0;
            for (unsigned i = 0; i < good.events.size(); ++i) {
                const auto& e = good.events[i];
                if (e.session == s && e.op == 'R' && e.address == control_base + offset) position = i+1;
            }
            CHECK(position);
            Model m; m.corrupt_at = position; auto bad = execute(m);
            CHECK(!bad.ok && m.resets == n+1 && m.starts == n + unsigned(terminal));
            // Runtime::discover collects a tuple before policy comparison.
            // Remaining tuple reads are permitted; no write or new session is.
            CHECK(m.sessions == s);
            for (unsigned j = position; j < m.events.size(); ++j) CHECK(m.events[j].op == 'R');
        }
    }
    for (unsigned n = 0; n < 7; ++n) for (int i = 0; i < 14; ++i) {
        Model m; m.fault_run = n; m.bad_poison = i;
        CHECK(!execute(m).ok && m.resets == n+1 && m.starts == n);
        Model f; f.fault_run = n; f.bad_final = i; auto bad = execute(f);
        CHECK(!bad.ok && f.starts == n+1 && f.resets == n+1 && !bad.gpu_may_be_running);
        CHECK(bad.runs[n].actual_valid == (1u << (i+1)) - 1);
    }
    for (unsigned n = 0; n < 7; ++n)
        for (auto member : {&Model::stuck,&Model::fault,&Model::contradictory,&Model::unknown}) {
            Model m; m.fault_run = n; m.*member = true; auto bad = execute(m);
            CHECK(!bad.ok && m.resets == n+1 && m.starts == n+1 && m.snapshots == n);
            CHECK(bad.gpu_may_be_running && !bad.runs[n].snapshot_valid);
            if (m.stuck) CHECK(bad.runtime_error == int(modular_runtime::Error::Timeout));
        }
    for (auto member : {&Model::stuck,&Model::fault,&Model::contradictory,&Model::unknown,
                        &Model::ack_bad,&Model::snapshot_bad,&Model::staging_bad}) {
        Model m; m.*member = true; auto bad = execute(m);
        CHECK(!bad.ok && m.resets == 1);
        if (m.stuck || m.fault || m.contradictory || m.unknown) {
            CHECK(bad.gpu_may_be_running && !m.snapshots);
            if (m.stuck) CHECK(bad.runtime_error == int(modular_runtime::Error::Timeout));
        }
        if (m.snapshot_bad) CHECK(!bad.gpu_may_be_running && bad.runs[0].snapshot_valid);
    }
    // All successful reads and writes, every mask. Exact trace prefix, immediate
    // permanent stop: no read, new session, retry/reset, or diagnostic follow-up.
    for (unsigned i = 1; i <= good.ops; ++i) {
        ++injections; Model m; m.fail_at = i; auto bad = execute(m);
        CHECK(!bad.ok && m.ops == i && m.events.size() == i);
        CHECK(bad.diagnostic.uncertain && bad.diagnostic.may_have_outstanding);
        CHECK(bad.diagnostic.transport_error == 3 && bad.sessions.back().uncertain);
        for (unsigned j = 0; j < i; ++j) CHECK(m.events[j] == good.events[j]);
        CHECK(bad.gpu_may_be_running == (std::string_view(bad.phase) == "start" ||
                                        std::string_view(bad.phase) == "wait"));
    }
    for (unsigned s = 1; s <= 30; ++s) {
        Model m; m.construct_fail = s; auto bad = execute(m);
        CHECK(!bad.ok && m.sessions == s-1 && bad.sessions.size() == s);
    }
    Model ambiguous; ambiguous.ambiguous = true;
    CHECK(!execute(ambiguous).ok && !ambiguous.writes && ambiguous.sessions == 1);
    for (auto budget : {0u,1000001u}) {
        unsigned calls = 0;
        CHECK(!lane::run(budget,[&](Space) -> std::unique_ptr<Session> { ++calls; return {}; }).ok);
        CHECK(!calls);
    }
    // Reuse descriptor policy: O_DSYNC alone is NOT O_SYNC; no actual devices.
    CHECK(descriptorAccepted(O_RDWR,true,false));
    CHECK(descriptorAccepted(O_RDWR|O_SYNC,true,true));
    for (auto flags : {-1,O_RDONLY,O_WRONLY,O_RDWR,O_RDWR|O_DSYNC})
        CHECK(!descriptorAccepted(flags,true,true));
    CHECK(!descriptorAccepted(O_RDWR|O_SYNC,false,true));
    const char* valid[] {"lane","--control-fd","0x3","--ddr-fd","4","--timeout-ms","1000","--poll-budget","1000000"};
    CHECK(lane::parseOptions(9,valid).control_fd == 3);
    for (unsigned i : {2u,4u,6u,8u}) for (auto text : {"-1","+1",""," 1","1junk","0X1","18446744073709551616"}) {
        auto args = std::vector<const char*>(valid,valid+9); args[i] = text;
        bool rejected = false; try { lane::parseOptions(9,args.data()); } catch (...) { rejected = true; }
        CHECK(rejected);
    }
    std::cout << "PASS " << cases << " cases, " << checks << " checks, " << injections
              << " injected operations; " << good.ops << " successful operations, 30 sequential sessions\n";
}
}
int main(int argc, char** argv) {
    if (argc == 2 && std::string_view(argv[1]) == "--json-fixtures") {
        Model good,timeout,transport,guard;
        timeout.stuck = true; transport.fail_at = 80; guard.bad_final = 2;
        for (auto* m : {&good,&timeout,&transport,&guard}) std::cout << lane::json(execute(*m)) << '\n';
    } else tests();
}