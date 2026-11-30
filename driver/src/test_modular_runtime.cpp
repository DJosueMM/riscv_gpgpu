#include "modular_runtime.h"
#include "../../software/common/modular_csr_offsets.h"

#include <array>
#include <cstdlib>
#include <functional>
#include <iostream>
#include <limits>
#include <string>
#include <vector>

using namespace modular_runtime;
namespace {
std::size_t checks = 0, cases = 0, injected = 0;
void check(bool condition, const char* expression, int line) {
    ++checks;
    if (!condition) {
        std::cerr << "FAIL line " << line << ": " << expression << '\n';
        std::exit(1);
    }
}
#define CHECK(x) check(bool(x), #x, __LINE__)
template<class F> RuntimeError expect(Error code, F&& operation) {
    try { operation(); }
    catch (const RuntimeError& error) {
        CHECK(error.code() == code);
        return error;
    }
    CHECK(false);
    throw std::logic_error("unreachable");
}

struct Transaction {
    bool write;
    std::uint64_t address;
    std::uint32_t data;
    std::uint8_t strobes;
};
// Independent register-level hardware model: no HLS/RTL implementation headers.
// Numeric register/opcode definitions below deliberately model the wire spec.
class Mock final : public Transport {
public:
    enum class Finish { Done, Stuck, Fault, Rejected, Contradiction, HaltOnly, Transition };
    explicit Mock(std::uint64_t base = 0, std::uint32_t pc = 0,
                  std::uint32_t capacity = 256) : base(base), pc(pc), capacity(capacity) {
        regs[0x00 / 4] = 0x4d435301;
        regs[0x04 / 4] = 0x10000;
        regs[0x08 / 4] = 0x0f;
    }
    std::uint64_t base;
    std::uint32_t pc, capacity;
    std::array<std::uint32_t, 128> regs{};
    std::array<std::uint32_t, 256> ram{};
    std::array<bool, 256> valid{};
    std::vector<Transaction> log;
    std::size_t fail_at = 0;
    std::uint8_t fail_code = 2;
    bool apply_failed_write = false, open = false, image = false;
    bool corrupt_metadata = false, stale_ack = false, reject_command = false;
    bool corrupt_snap_before = false, corrupt_snap_after = false;
    std::uint32_t corrupt_read = 0xffffffff;
    std::uint32_t entry = 0, words = 0, starts = 0, resets = 0;
    std::uint32_t writes = 0, snap_reads = 0, status_reads = 0;
    std::uint64_t counter = 0x12345678ffffffffull, shadow = 0;
    Finish finish = Finish::Done;
    bool armed = false;

    Read32 read32(std::uint64_t address) noexcept override {
        log.push_back({false, address, 0, 0});
        if (fail_at == log.size()) return {0xdeadbeef, fail_code};
        if (address < base || address - base >= 0x200 || (address & 3)) return {0, 3};
        const auto off = static_cast<std::uint32_t>(address - base);
        if (off == 0x0c && armed) advance();
        std::uint32_t data = regs[off / 4];
        switch (off) {
        case 0x100: data = 0x4c445231; break;
        case 0x104: data = (image ? 1u : 0u) | ((regs[3] & 1) ? 2u : 0u); break;
        case 0x108: data = entry ^ (corrupt_metadata ? 4u : 0u); break;
        case 0x10c: data = words; break;
        case 0x30: data = static_cast<std::uint32_t>(shadow); ++counter; break;
        case 0x34: data = static_cast<std::uint32_t>(shadow >> 32); ++counter; break;
        case 0x38:
            ++snap_reads;
            if ((corrupt_snap_before && snap_reads == 1) ||
                (corrupt_snap_after && snap_reads == 2)) data ^= 1;
            break;
        default: break;
        }
        if (off == corrupt_read) data ^= 1;
        return {data, 0};
    }
    std::uint8_t write32(std::uint64_t address, std::uint32_t data,
                         std::uint8_t strobes = 15) noexcept override {
        log.push_back({true, address, data, strobes});
        ++writes;
        const bool failed = fail_at == log.size();
        if (failed && !apply_failed_write) return fail_code;
        if (address < base || address - base >= 0x200 || (address & 3)) return 3;
        if (strobes != 15) return 2;
        const auto off = static_cast<std::uint32_t>(address - base);
        const auto error = performWrite(off, data);
        return failed ? fail_code : error;
    }
    std::uint8_t performWrite(std::uint32_t off, std::uint32_t data) {
        if (off == 0x11c) {
            if (regs[3] & 1) return 2;
            if (data == 0) {
                image = false; open = true; valid.fill(false); entry = words = 0;
            } else if (data == 1) {
                const auto address = regs[0x110 / 4];
                if (!open) return 2;
                if ((address & 3) || address < pc ||
                    std::uint64_t(address) >= std::uint64_t(pc) + 4ull * capacity) return 3;
                const auto index = (address - pc) / 4;
                ram[index] = regs[0x114 / 4]; valid[index] = true;
            } else if (data == 2) {
                const auto count = regs[0x118 / 4];
                const auto address = regs[0x110 / 4];
                if (!open || !count || count > capacity) return 2;
                if ((address & 3) || address < pc ||
                    std::uint64_t(address) >= std::uint64_t(pc) + 4ull * count) return 3;
                for (std::uint32_t i = 0; i < count; ++i) if (!valid[i]) return 2;
                image = true; open = false; entry = address; words = count;
            } else return 2;
        } else if (off == 0x14) {
            const auto seq = data >> 16;
            const auto opcode = data & 0xff;
            if (!seq || seq == (regs[0x18 / 4] >> 16)) {
                regs[0x20 / 4] |= 4; return 2;
            }
            const auto old_ack = regs[0x18 / 4];
            regs[0x18 / 4] = seq << 16;
            if (reject_command) {
                regs[0x18 / 4] |= 3; regs[0x20 / 4] |= 4;
            } else if (opcode == 1) {
                if (!image || regs[3] & 3 || !regs[0x10 / 4]) return 2;
                ++starts; regs[3] = 5; armed = true; status_reads = 0;
            } else if (opcode == 5) {
                if (regs[3] & 1) return 2;
                ++resets; armed = false;
                for (auto offset : {0x0c, 0x10, 0x1c, 0x20, 0x24, 0x28, 0x2c, 0x38})
                    regs[static_cast<std::size_t>(offset) / 4] = 0;
                shadow = 0;
            } else if (opcode == 6) {
                shadow = counter; regs[0x38 / 4] = seq;
                regs[0x20 / 4] |= 8; snap_reads = 0;
            } else return 2;
            if (stale_ack) regs[0x18 / 4] = old_ack;
        } else if (off == 0x20) {
            regs[off / 4] &= ~data;
        } else {
            if (regs[3] & 1) return 2;
            regs[off / 4] = data;
            if (off == 0x10) regs[3] = (regs[3] & ~4u) | ((data & 1) << 2);
        }
        return 0;
    }
    void advance() {
        ++status_reads;
        if (finish == Finish::Stuck) return;
        if (finish == Finish::Transition && status_reads == 1) return;
        armed = false;
        switch (finish) {
        case Finish::Done: case Finish::Transition: regs[3] = 6; regs[8] |= 1; break;
        case Finish::Fault: regs[3] = 4; regs[8] |= 2; break;
        case Finish::Rejected: regs[3] = 4; regs[8] |= 4; break;
        case Finish::Contradiction: regs[3] = 5; regs[8] |= 1; break;
        case Finish::HaltOnly: regs[3] = 6; break;
        case Finish::Stuck: break;
        }
    }
};

const std::vector<std::uint32_t> program{0, 0xffffffff, 0x00100073};
void launch(Runtime& runtime) { runtime.discover(); runtime.load(program, 4); runtime.start(); }

void success() {
    ++cases;
    Mock mock(0xa0000000);
    Runtime runtime(mock, mock.base);
    const auto info = runtime.discover();
    CHECK(info.id == MODULAR_CSR_ID_VALUE && info.capabilities == 15);
    CHECK(info.loader_id == 0x4c445231 && info.status == 0);
    runtime.load(program, 4);
    CHECK(mock.image && mock.words == 3 && mock.entry == 4);
    CHECK(mock.ram[0] == 0 && mock.ram[1] == 0xffffffff);
    runtime.start(5);
    CHECK(runtime.needsReset());
    auto done = runtime.wait();
    CHECK(done.pending & 1);
    CHECK(done.status == 6 && done.polls == 1);
    auto snap = runtime.snapshot();
    CHECK(snap.value == 0x12345678ffffffffull && snap.sequence == 2);
    const auto writes = mock.writes;
    expect(Error::NeedsReset, [&] { runtime.start(); });
    CHECK(mock.writes == writes);
    runtime.softReset();
    CHECK(!runtime.needsReset() && mock.regs[0x18 / 4] == 3u << 16);
    // Store survives soft reset; config and enable must be restored explicitly.
    CHECK(mock.image && mock.regs[0x10 / 4] == 0 && mock.regs[0x2c / 4] == 0);
    runtime.start(15);
    runtime.wait();
    CHECK(mock.starts == 2 && mock.resets == 1);
    CHECK(mock.regs[0x2c / 4] == 15 && mock.regs[0x10 / 4] == 1);
    for (const auto& op : mock.log) {
        CHECK(op.address >= mock.base && op.address < mock.base + 0x10000);
        if (op.write) CHECK(op.strobes == 15);
    }
}

void discoveryAndBounds() {
    ++cases;
    for (const auto base : {0ull, 0xa0000000ull, 0x100000000ull, 0xffffffffffff0000ull}) {
        Mock mock(base); Runtime runtime(mock, base);
        runtime.discover(); runtime.load(program, 0);
        CHECK(mock.image);
    }
    Mock mock;
    for (const auto base : {1ull, 0xfffffffffffffffeull, 0xffffffffffffffffull})
        expect(Error::InvalidArgument, [&] { Runtime runtime(mock, base); });
    for (const auto config : {Config{1, 256, 1}, Config{0, 0, 1}, Config{0, 257, 1},
                              Config{0xfffffffc, 2, 1}, Config{0, 256, 0},
                              Config{0, 256, Runtime::max_poll_budget + 1}})
        expect(Error::InvalidArgument, [&] { Runtime runtime(mock, 0, config); });
    CHECK(mock.log.empty());
    Runtime runtime(mock, 0);
    expect(Error::NotDiscovered, [&] { runtime.load(program, 0); });
    runtime.discover();
    const auto writes = mock.writes;
    expect(Error::InvalidArgument, [&] { runtime.load({}, 0); });
    expect(Error::InvalidArgument, [&] { runtime.load(std::vector<std::uint32_t>(257), 0); });
    for (auto entry : {1u, 12u, 0xfffffffcu})
        expect(Error::InvalidArgument, [&] { runtime.load(program, entry); });
    CHECK(mock.writes == writes);
    runtime.load(std::vector<std::uint32_t>(256, 0), 1020);
    CHECK(mock.words == 256 && mock.entry == 1020 && mock.valid[255]);
    Mock high(0, 0xfffffffc, 1);
    Runtime high_runtime(high, 0, {0xfffffffc, 1, 1});
    high_runtime.discover(); high_runtime.load({0xdeadbeef}, 0xfffffffc);
    CHECK(high.image && high.entry == 0xfffffffc);
    expect(Error::InvalidArgument, [&] { high_runtime.load({1, 2}, 0xfffffffc); });
    expect(Error::InvalidArgument, [&] { high_runtime.load({1}, 0); });
    Mock nonzero(0, 0x100, 2);
    Runtime nonzero_runtime(nonzero, 0, {0x100, 2, 1});
    nonzero_runtime.discover(); nonzero_runtime.load({0, 1}, 0x104);
    CHECK(nonzero.ram[1] == 1);
    expect(Error::InvalidArgument, [&] { nonzero_runtime.load({1}, 0xfc); });

    for (auto reg : {0x00u, 0x04u, 0x08u}) {
        Mock bad; bad.regs[reg / 4] ^= 1;
        Runtime bad_runtime(bad, 0);
        expect(reg == 8 ? Error::Capabilities : Error::Identity,
               [&] { bad_runtime.discover(); });
        CHECK(bad.writes == 0);
    }
    for (unsigned bit = 0; bit < 4; ++bit) {
        Mock bad; bad.regs[2] &= ~(1u << bit); Runtime r(bad, 0);
        expect(Error::Capabilities, [&] { r.discover(); });
    }
    Mock extra; extra.regs[2] = 0xffff000f; Runtime extra_runtime(extra, 0);
    CHECK(extra_runtime.discover().capabilities == 0xffff000f);
    Mock bad_loader; bad_loader.corrupt_read = 0x100; Runtime bad_id(bad_loader, 0);
    expect(Error::Identity, [&] { bad_id.discover(); });
}

void stateAndFailures() {
    ++cases;
    for (auto pending : {1u, 2u, 4u}) {
        Mock mock; mock.regs[8] = pending;
        Runtime runtime(mock, 0); runtime.discover();
        if (pending != 1)
            expect(pending == 2 ? Error::Fault : Error::Rejected,
                   [&] { runtime.load(program, 0); });
        expect(pending == 1 ? Error::NeedsReset : (pending == 2 ? Error::Fault : Error::Rejected),
               [&] { runtime.start(); });
        CHECK(mock.writes == 0 && mock.regs[8] == pending);
        runtime.softReset(); CHECK(!runtime.needsReset());
    }
    Mock busy; busy.regs[3] = 1;
    Runtime busy_runtime(busy, 0); busy_runtime.discover();
    expect(Error::Busy, [&] { busy_runtime.load(program, 0); });
    expect(Error::Busy, [&] { busy_runtime.start(); });
    expect(Error::Busy, [&] { busy_runtime.softReset(); });
    CHECK(busy.writes == 0);
    // Snapshots remain legal while busy, independent of enable/halt.
    CHECK(busy_runtime.snapshot().value == busy.counter - 2);
    Mock no_image; Runtime no_image_runtime(no_image, 0); no_image_runtime.discover();
    expect(Error::NoImage, [&] { no_image_runtime.start(); });
    expect(Error::NotRunning, [&] { no_image_runtime.wait(); });
    for (auto mask : {0u, 16u, 0xffffffffu})
        expect(Error::InvalidArgument, [&] { no_image_runtime.start(mask); });
    CHECK(no_image.writes == 0);

    for (auto offset : {0x110u, 0x114u, 0x118u}) {
        Mock mock; Runtime runtime(mock, 0); runtime.discover(); mock.corrupt_read = offset;
        expect(Error::Readback, [&] { runtime.load(program, 0); });
        CHECK(!mock.image);
        mock.corrupt_read = 0xffffffff;
        expect(Error::NoImage, [&] { runtime.start(); });
    }
    Mock metadata; Runtime bad_metadata(metadata, 0); bad_metadata.discover();
    metadata.corrupt_metadata = true;
    expect(Error::Metadata, [&] { bad_metadata.load(program, 0); });
    metadata.corrupt_metadata = false;
    expect(Error::NoImage, [&] { bad_metadata.start(); });
    CHECK(metadata.starts == 0);
    for (auto offset : {0x104u, 0x108u, 0x10cu}) {
        Mock mock; Runtime runtime(mock, 0); runtime.discover(); runtime.load(program, 0);
        mock.corrupt_read = offset;
        expect(Error::Metadata, [&] { runtime.start(); });
        CHECK(mock.starts == 0);
    }
    for (auto offset : {0x24u, 0x28u, 0x2cu, 0x10u}) {
        Mock mock; Runtime runtime(mock, 0); runtime.discover(); runtime.load(program, 0);
        mock.corrupt_read = offset;
        expect(Error::Readback, [&] { runtime.start(); });
        CHECK(mock.starts == 0);
    }
}

void sequencesAndSnapshots() {
    ++cases;
    Mock mock; Runtime runtime(mock, 0); runtime.discover();
    auto snap = runtime.snapshot(); CHECK(snap.sequence == 1);
    mock.counter = 0xffffffff;
    CHECK(runtime.snapshot().value == 0xffffffff);
    mock.counter = 0x100000000;
    CHECK(runtime.snapshot().value == 0x100000000);
    mock.counter = std::numeric_limits<std::uint64_t>::max();
    CHECK(runtime.snapshot().value == std::numeric_limits<std::uint64_t>::max());
    mock.counter = 0;
    CHECK(runtime.snapshot().value == 0);
    for (const auto& op : mock.log)
        if (op.write && op.address == 0x14) CHECK((op.data >> 16) != 0);

    for (const auto ack : {0x00070000u, 0x00070003u, 0xfffe0000u, 0xffff0000u}) {
        Mock seeded; seeded.regs[6] = ack; Runtime r(seeded, 0); r.discover();
        if ((ack >> 16) == 0xffff) {
            expect(Error::SequenceExhausted, [&] { r.snapshot(); });
            expect(Error::SequenceExhausted, [&] { r.softReset(); });
            CHECK(seeded.writes == 0);
        } else {
            CHECK(r.snapshot().sequence == (ack >> 16) + 1);
            if ((ack >> 16) == 0xfffe) {
                const auto writes = seeded.writes;
                expect(Error::SequenceExhausted, [&] { r.snapshot(); });
                expect(Error::SequenceExhausted, [&] { r.start(); });
                CHECK(seeded.writes == writes);
            }
        }
    }
    for (bool rediscover : {false, true}) {
        Mock other; Runtime r(other, 0); r.discover(); other.regs[6] = 0x20000;
        expect(Error::Ownership, [&] { if (rediscover) r.discover(); else r.load(program, 0); });
        const auto count = other.log.size();
        expect(Error::Uncertain, [&] { r.softReset(); });
        CHECK(other.log.size() == count && other.writes == 0);
    }
    Mock stale; Runtime stale_runtime(stale, 0); stale_runtime.discover(); stale.stale_ack = true;
    expect(Error::AckMismatch, [&] { stale_runtime.snapshot(); });
    CHECK(stale_runtime.uncertain() && stale.writes == 1);
    Mock rejected; Runtime rejected_runtime(rejected, 0); rejected_runtime.discover();
    rejected.reject_command = true;
    expect(Error::CommandRejected, [&] { rejected_runtime.snapshot(); });
    CHECK(rejected_runtime.needsReset() && rejected.regs[6] == 0x10003);
    for (bool after : {false, true}) {
        Mock torn; Runtime r(torn, 0); r.discover();
        torn.corrupt_snap_before = !after; torn.corrupt_snap_after = after;
        expect(Error::SnapshotMismatch, [&] { r.snapshot(); });
        CHECK(r.uncertain() && torn.writes == 1);
    }
}

void polling() {
    ++cases;
    for (const auto finish : {Mock::Finish::Stuck, Mock::Finish::Fault, Mock::Finish::Rejected,
                             Mock::Finish::Contradiction, Mock::Finish::HaltOnly,
                             Mock::Finish::Transition}) {
        Mock mock; mock.finish = finish; Runtime runtime(mock, 0, {0, 256, 3});
        launch(runtime);
        const auto count = mock.log.size();
        const auto writes = mock.writes;
        if (finish == Mock::Finish::Transition) {
            CHECK(runtime.wait().polls == 2);
        } else {
            const auto code = finish == Mock::Finish::Fault ? Error::Fault :
                finish == Mock::Finish::Rejected ? Error::Rejected :
                finish == Mock::Finish::Contradiction ? Error::ContradictoryTerminal : Error::Timeout;
            const auto error = expect(code, [&] { runtime.wait(); });
            CHECK(error.diagnostic().status_valid && error.diagnostic().pending_valid);
            CHECK(error.diagnostic().ack_valid);
            CHECK(mock.log.size() <= count + 10);
            if (code == Error::Timeout) {
                CHECK(mock.log.size() == count + 10);
                CHECK(error.diagnostic().ack == 0x10000);
            }
            if (finish == Mock::Finish::Fault) {
                CHECK(!(error.diagnostic().status & 3) && (error.diagnostic().pending & 2));
                expect(Error::Fault, [&] { runtime.start(); });
            }
        }
        CHECK(mock.writes == writes); // no reset, snapshot, W1C, or cancellation
        CHECK(runtime.needsReset());
        if (finish == Mock::Finish::Stuck) {
            expect(Error::Busy, [&] { runtime.softReset(); });
            CHECK(mock.writes == writes && mock.resets == 0);
            mock.finish = Mock::Finish::Done;
            CHECK(runtime.wait().pending & 1); // timeout did not cancel ownership
        }
    }
    for (const auto flags : {3u, 5u}) {
        Mock mock; mock.finish = Mock::Finish::Stuck; Runtime r(mock, 0); launch(r);
        mock.armed = false; mock.regs[3] = flags == 3 ? 6 : 7; mock.regs[8] = flags;
        expect(Error::ContradictoryTerminal, [&] { r.wait(); });
    }
}

void completeFlow(Runtime& runtime) {
    launch(runtime); runtime.wait(); runtime.snapshot(); runtime.softReset();
    runtime.start(); runtime.wait(); runtime.snapshot();
}
void allTransportFailures() {
    ++cases;
    Mock baseline; Runtime good(baseline, 0); completeFlow(good);
    const auto count = baseline.log.size();
    CHECK(count > 100);
    for (std::uint8_t code : {std::uint8_t(2), std::uint8_t(3), std::uint8_t(1)}) {
        for (bool apply : {false, true}) {
            for (std::size_t index = 1; index <= count; ++index) {
                Mock mock; mock.fail_at = index; mock.fail_code = code; mock.apply_failed_write = apply;
                Runtime runtime(mock, 0);
                const auto error = expect(Error::Transport, [&] { completeFlow(runtime); });
                ++injected;
                CHECK(mock.log.size() == index);
                CHECK(error.diagnostic().transport_error == code);
                CHECK(error.diagnostic().last_address == mock.log.back().address);
                CHECK(runtime.uncertain() && error.diagnostic().uncertain);
                CHECK(error.diagnostic().may_have_outstanding);
                const auto operations = mock.log.size();
                expect(Error::Uncertain, [&] { runtime.start(); });
                expect(Error::Uncertain, [&] { runtime.softReset(); });
                expect(Error::Uncertain, [&] { runtime.snapshot(); });
                expect(Error::Uncertain, [&] { runtime.load(program, 0); });
                expect(Error::Uncertain, [&] { runtime.discover(); });
                expect(Error::Uncertain, [&] { runtime.wait(); });
                CHECK(mock.log.size() == operations); // absolutely no follow-up transactions
            }
        }
    }
    // Specifically prove a transport-ambiguous START may already be executing.
    for (std::size_t i = 0; i < baseline.log.size(); ++i) {
        const auto& op = baseline.log[i];
        if (!op.write || op.address != 0x14 || (op.data & 0xff) != 1) continue;
        Mock mock; mock.fail_at = i + 1; mock.apply_failed_write = true;
        Runtime runtime(mock, 0);
        expect(Error::Transport, [&] { completeFlow(runtime); });
        CHECK(mock.starts >= 1 && (mock.regs[3] & 1));
        CHECK(mock.log.size() == i + 1);
    }
    std::cout << "Transport matrix: " << count << " operation positions x 3 codes x 2 side-effect modes\n";
}
} // namespace

int main() {
    success(); discoveryAndBounds(); stateAndFailures(); sequencesAndSnapshots();
    polling(); allTransportFailures();
    std::cout << "PASS modular_runtime: " << cases << " suites, " << checks
              << " checks, " << injected << " injected transport failures\n";
}