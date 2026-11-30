// Native integration, NOT an RTL loader/AXI proof. Only the host aperture,
// finite instruction RAM and delayed data-memory peer are behavioral models.
#include "../../../driver/src/modular_runtime.h"
#include "modular/single_core_system.h"

#include <array>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <stdexcept>
#include <string>
#include <vector>

namespace hw = riscv_gpgpu_hls::modular;
namespace rt = modular_runtime;
namespace {
std::uint64_t checks = 0;
void check(bool condition, const char* message) noexcept {
    ++checks;
    if (!condition) {
        std::fprintf(stderr, "FAIL runtime SYSTEM: %s\n", message);
        std::abort();
    }
}
constexpr std::uint64_t aperture = 0xa0000000ULL;
constexpr unsigned capacity = 256, io_padding = 4, poll_budget = 32;
// Contract of the externally checked compiled sentinel, not instruction ROM.
constexpr unsigned sentinel_words = 7, first_store_retired = 3;
constexpr std::uint32_t sentinel = 0x1123;
constexpr unsigned loader_id = 0x100, loader_status = 0x104;
constexpr unsigned loader_entry = 0x108, loader_words = 0x10c;
constexpr unsigned stage_address = 0x110, stage_data = 0x114;
constexpr unsigned stage_count = 0x118, loader_command = 0x11c;

class SystemTransport final : public rt::Transport {
public:
    explicit SystemTransport(std::uint32_t data_base) noexcept : data_base_(data_base) {
        hw::SingleCoreSystemInputs in;
        in.hard_reset = true;
        out_ = hw::singleCoreSystemTick(system_, in);
    }
    // These flags control logical progress, not wall-clock time. In particular
    // arbitrarily many host calls cannot release hold_first_ack.
    bool hold_first_ack = false, inject_stale = false;
    bool stale_sent = false, trap = false;
    std::uint64_t ticks = 0, reads = 0, writes = 0, loader_commands = 0;
    unsigned accepted = 0, completed = 0, fetches = 0;
    unsigned stale_responses = 0, response_delay = 7;

    rt::Read32 read32(std::uint64_t address) noexcept override {
        ++reads;
        return io(address, false, 0, 0);
    }
    std::uint8_t write32(std::uint64_t address, std::uint32_t data,
                         std::uint8_t strobes = 15) noexcept override {
        ++writes;
        return io(address, true, data, strobes & 15).error;
    }
    const hw::SingleCoreSystemOutputs& output() const noexcept { return out_; }
    bool pending() const noexcept { return memory_pending_; }
    std::uint32_t word(unsigned index) const noexcept {
        oracle(index < memory_.size(), "finite data-memory index");
        return memory_[index];
    }
    void beginLaunch(unsigned epoch) noexcept {
        oracle(!memory_pending_ && !fetch_pending_ && !out_.status[0],
               "new scoreboard only at drained idle boundary");
        expected_epoch_ = epoch;
        accepted = completed = fetches = stale_responses = 0;
        stale_sent = false;
    }
    void tick(bool csr_valid = false, bool csr_write = false,
              unsigned address = 0, std::uint32_t data = 0,
              unsigned strobes = 15) noexcept {
        oracle(++ticks <= 2000000, "global bounded logical tick watchdog");
        hw::SingleCoreSystemInputs in;
        in.csr_valid = csr_valid; in.csr_write = csr_write;
        in.csr_address = address; in.csr_data = data; in.csr_strobes = strobes;
        // Fetch outputs describe PRE-transition state. Accept a fetch into a
        // one-slot response queue and deliver only on the NEXT tick. Do not
        // enqueue the still-asserted old fetch again on its consumption tick.
        const bool delivering_fetch = fetch_pending_;
        in.instruction_valid = delivering_fetch;
        in.instruction = fetched_word_; in.instruction_fault = fetched_fault_;
        in.memory_ready = !memory_pending_;
        const bool held = hold_first_ack && completed == 0;
        const bool responding = memory_pending_ && delay_ == 0 && !held;
        const bool stale = responding && inject_stale && !stale_sent;
        in.response_valid = responding;
        // Independently specify every response slice from the ACCEPTED packet,
        // never the core's current request, responseFor(), or a modulo index.
        hw::ResponseBits response = 0;
        response.range(31, 0) = response_data_;
        response.range(47, 32) = saved_request_.range(79, 64);
        response.range(63, 48) = stale ? expected_epoch_ - 1 :
            saved_request_.range(95, 80).to_uint();
        response.range(71, 64) = saved_request_.range(103, 96);
        response.range(87, 72) = saved_request_.range(119, 104);
        response.range(95, 88) = saved_request_.range(127, 120);
        in.response = response; // fault and reserved bits explicitly zero
        out_ = hw::singleCoreSystemTick(system_, in);
        oracle(bool(out_.csr_response[34]) == csr_valid, "one CSR response per request");
        oracle(!(out_.memory_valid && out_.response_ready), "issue/wait exclusive");
        if (delivering_fetch) fetch_pending_ = false;
        if (out_.fetch_valid && !delivering_fetch) {
            const auto pc = out_.fetch_address.to_uint();
            oracle(expected_epoch_ != 0 && fetches < sentinel_words &&
                   pc == 4u * fetches, "exact bounded straight-line compiled fetch order");
            ++fetches;
            fetch_pending_ = true;
            const bool address_ok = !(pc & 3) && std::uint64_t(pc) < 4ull * image_count_;
            fetched_fault_ = !committed_ || !address_ok;
            fetched_word_ = 0;
            if (!fetched_fault_) {
                const unsigned index = pc / 4;
                oracle(index < capacity, "fetch cannot alias finite instruction RAM");
                fetched_fault_ = !valid_[index];
                if (!fetched_fault_) fetched_word_ = ram_[index];
            }
        }
        if (memory_pending_ && delay_ != 0) --delay_;
        if (responding && out_.response_ready) {
            if (stale) {
                stale_sent = true; ++stale_responses; delay_ = 3;
                oracle(out_.status[0] && out_.status[11] && memory_pending_,
                       "stale epoch consumed without completing outstanding request");
            } else {
                memory_pending_ = false; ++completed;
            }
        }
        if (out_.memory_valid && in.memory_ready) accept(out_.memory_request);
        oracle(completed <= accepted && accepted - completed <= 1,
               "one outstanding request and response conservation");
    }
private:
    hw::SingleCoreSystemState system_;
    hw::SingleCoreSystemOutputs out_;
    std::array<std::uint32_t, capacity> ram_{};
    std::array<bool, capacity> valid_{};
    std::array<std::uint32_t, 2> memory_{{0xdeadbeef, 0xcafef00d}};
    std::uint32_t data_base_, stage_address_ = 0, stage_data_ = 0, stage_count_ = 0;
    std::uint32_t entry_ = 0, image_count_ = 0;
    bool open_ = false, committed_ = false, fetch_pending_ = false;
    bool fetched_fault_ = false, memory_pending_ = false;
    std::uint32_t fetched_word_ = 0, response_data_ = 0;
    unsigned expected_epoch_ = 0, delay_ = 0;
    hw::RequestBits saved_request_ = 0;

    void oracle(bool condition, const char* message) const noexcept {
        // No exception can cross Transport's noexcept interface. Latch a trap
        // before aborting so a debugger also sees the model failure state.
        if (!condition) const_cast<SystemTransport*>(this)->trap = true;
        check(condition, message);
    }
    void accept(const hw::RequestBits& p) noexcept {
        oracle(!memory_pending_ && accepted < 12, "finite request scoreboard, no wraparound");
        const unsigned group = accepted / 4;
        const unsigned lane = accepted - group * 4;
        const bool store = group != 1;
        const std::uint32_t address = data_base_ + (group == 2 ? 4u : 0u);
        oracle(p.range(31, 0) == address && p.range(63, 32) == (store ? sentinel : 0u) &&
               bool(p[128]) == store && p.range(132, 129) == 15 &&
               p.range(134, 133) == 2 && p.range(159, 135) == 0,
               "raw request address/data/write/byte-enable/size/reserved slices");
        oracle(p.range(79, 64) == accepted && p.range(95, 80) == expected_epoch_ &&
               p.range(103, 96) == 0 && p.range(119, 104) == 0 &&
               p.range(127, 120) == lane,
               "exact transaction/epoch/CU/warp/all-four-lane tags");
        // No masked or modulo addressing; only two exact words are backed.
        oracle(address == data_base_ || address == data_base_ + 4,
               "data-memory address in finite two-word window");
        const unsigned index = address == data_base_ ? 0 : 1;
        if (store) memory_[index] = p.range(63, 32).to_uint();
        response_data_ = store ? 0 : memory_[index];
        if (!store) oracle(response_data_ == sentinel, "load reads retained first store");
        saved_request_ = p; memory_pending_ = true; delay_ = response_delay;
        ++accepted;
    }
    static std::uint32_t merge(std::uint32_t old, std::uint32_t value,
                               unsigned strobes) noexcept {
        for (unsigned i = 0; i < 4; ++i) {
            const auto mask = 0xffu << (8 * i);
            if (strobes & (1u << i)) old = (old & ~mask) | (value & mask);
        }
        return old;
    }
    std::uint8_t load(std::uint32_t opcode) noexcept {
        ++loader_commands;
        // Includes a queued fetch even on its consumption edge, as the store
        // owns that response until the handshake. No implicit cancellation.
        if (out_.status[0] || fetch_pending_) return 2;
        if (opcode == 0) {
            valid_.fill(false); open_ = true; committed_ = false;
            entry_ = image_count_ = 0;
            return 0;
        }
        if (!open_) return 2;
        if (opcode == 1) {
            if ((stage_address_ & 3) || std::uint64_t(stage_address_) >= 4ull * capacity) return 3;
            const unsigned index = stage_address_ / 4;
            ram_[index] = stage_data_; valid_[index] = true;
            return 0;
        }
        if (!stage_count_ || stage_count_ > capacity) return 2;
        if ((stage_address_ & 3) || std::uint64_t(stage_address_) >= 4ull * stage_count_) return 3;
        for (unsigned i = 0; i < capacity; ++i)
            if (i < stage_count_ && !valid_[i]) return 2;
        open_ = false; committed_ = true;
        entry_ = stage_address_; image_count_ = stage_count_;
        return 0;
    }
    rt::Read32 local(unsigned offset, bool write, std::uint32_t data,
                     unsigned strobes) noexcept {
        switch (offset) {
        case loader_id: case loader_status: case loader_entry: case loader_words:
            if (write) return {0, 2};
            if (offset == loader_id) return {0x4c445231, 0};
            if (offset == loader_status) return {unsigned(committed_) | (unsigned(bool(out_.status[0])) << 1), 0};
            return {offset == loader_entry ? entry_ : image_count_, 0};
        case stage_address: case stage_data: case stage_count: {
            auto& stage = offset == stage_address ? stage_address_ :
                (offset == stage_data ? stage_data_ : stage_count_);
            if (!write) return {stage, 0};
            if (out_.status[0] && strobes) return {0, 2};
            stage = merge(stage, data, strobes);
            return {};
        }
        case loader_command:
            if (!write || strobes != 15 || data > 2) return {0, 2};
            return {0, load(data)};
        default: return {0, 3};
        }
    }
    rt::Read32 io(std::uint64_t address, bool write, std::uint32_t data,
                  unsigned strobes) noexcept {
        for (unsigned i = 0; i < io_padding; ++i) tick();
        rt::Read32 result;
        // Reject the WHOLE address before narrowing: no 16/32-bit aliases.
        const bool mapped = address >= aperture && address - aperture < 0x10000 && !(address & 3);
        const unsigned offset = mapped ? unsigned(address - aperture) : 0;
        if (!mapped) { result.error = 3; tick(); }
        else if (offset < 0x100) {
            tick(true, write, offset, data, strobes);
            result.data = out_.csr_response.range(31, 0).to_uint();
            const unsigned logical = out_.csr_response.range(33, 32).to_uint();
            result.error = logical == 0 ? 0 : (logical == 1 ? 3 : 2);
        } else {
            result = local(offset, write, data, strobes);
            tick();
        }
        for (unsigned i = 0; i < io_padding; ++i) tick();
        return result;
    }
};

template<class F> void expectError(rt::Error error, F action) {
    bool caught = false;
    try { action(); }
    catch (const rt::RuntimeError& e) {
        caught = true;
        check(e.code() == error, "exact RuntimeError code");
        check(!e.diagnostic().uncertain, "logical failure must not poison transport ownership");
    }
    check(caught, "expected runtime failure is not a silent no-op");
}

void apertureTests(std::uint32_t data_base) {
    SystemTransport h(data_base);
    const std::uint64_t bad[] = {aperture - 4, aperture + 0x10000,
        aperture + (1ULL << 32), aperture + 0x10000114, aperture + 1,
        aperture + 0xfffc};
    for (auto address : bad) {
        check(h.read32(address).error == 3 && h.write32(address, 0) == 3,
              "outside/unaligned/unmapped full-window access DECERR");
    }
    check(h.read32(aperture + MODULAR_CSR_ID).data == MODULAR_CSR_ID_VALUE,
          "bad accesses never alias identity");
    check(h.read32(aperture + 0x80).error == 3, "logical CSR address error 1 maps AXI 3");
    check(h.write32(aperture + MODULAR_CSR_ID, 1) == 2 &&
          h.read32(aperture + MODULAR_CSR_COMMAND).error == 2,
          "logical CSR access error 2 maps AXI 2");
    check(h.write32(aperture + MODULAR_CSR_COMMAND,
          (1u << 16) | MODULAR_CSR_CMD_HALT) == 2 &&
          h.read32(aperture + MODULAR_CSR_ACK).data == ((1u << 16) | 3),
          "real rejected command logical 3 maps AXI 2 with exact ACK");
    for (auto offset : {loader_id, loader_status, loader_entry, loader_words})
        check(h.write32(aperture + offset, 0) == 2, "loader metadata read-only");
    check(h.read32(aperture + loader_command).error == 2 &&
          h.write32(aperture + loader_command, 0, 1) == 2 &&
          h.write32(aperture + loader_command, 3) == 2 &&
          h.write32(aperture + loader_command, 4) == 2,
          "loader command direction, full strobes and opcode validation");
    check(h.write32(aperture + loader_command, 1) == 2, "WRITE requires BEGIN");
    check(h.write32(aperture + loader_command, 0) == 0, "BEGIN opens finite image");
    check(h.write32(aperture + stage_data, 0x12345678) == 0 &&
          h.write32(aperture + stage_data, 0xaabbccdd, 5) == 0 &&
          h.write32(aperture + stage_data, 0, 0) == 0 &&
          h.read32(aperture + stage_data).data == 0x12bb56dd,
          "loader staging byte merge and zero-strobe no-op");
    for (auto address : {1024u, 0xfffffffcu, 2u}) {
        check(h.write32(aperture + stage_address, address) == 0 &&
              h.write32(aperture + loader_command, 1) == 3,
              "RAM WRITE rejects invalid addresses without modulo alias");
    }
    check(h.write32(aperture + stage_address, 0) == 0 &&
          h.write32(aperture + stage_count, 1) == 0 &&
          h.write32(aperture + loader_command, 2) == 2,
          "COMMIT rejects missing valid prefix despite initialized backing array");
    check(h.write32(aperture + loader_command, 1) == 0 &&
          h.write32(aperture + stage_count, 257) == 0 &&
          h.write32(aperture + loader_command, 2) == 2 &&
          h.write32(aperture + stage_count, 0) == 0 &&
          h.write32(aperture + loader_command, 2) == 2,
          "COMMIT count bounded and nonzero");
    check(h.write32(aperture + stage_count, 1) == 0 &&
          h.write32(aperture + stage_address, 4) == 0 &&
          h.write32(aperture + loader_command, 2) == 3 &&
          h.write32(aperture + stage_address, 0) == 0 &&
          h.write32(aperture + loader_command, 2) == 0 &&
          h.read32(aperture + loader_status).data == 1 &&
          h.read32(aperture + loader_words).data == 1,
          "COMMIT exact entry/window checks and publication");
    check(h.write32(aperture + loader_command, 1) == 2 &&
          h.write32(aperture + loader_command, 0) == 0 &&
          h.read32(aperture + loader_status).data == 0 &&
          h.read32(aperture + loader_words).data == 0,
          "sealed image cannot WRITE; BEGIN invalidates metadata and valid bits");
    check(!h.trap, "transport aperture self-test remained trap-free");
    std::puts("PASS runtime SYSTEM aperture/staging/bounded loader model (not RTL proof)");
}

void enableIrq(SystemTransport& h) {
    check(h.write32(aperture + MODULAR_CSR_IRQ_MASK, 15) == 0, "enable real CSR IRQ mask");
}
void verifyTerminal(SystemTransport& h, unsigned fault, unsigned retired) {
    const auto& out = h.output();
    const unsigned event = fault == hw::CORE_OK ? MODULAR_CSR_IRQ_DONE : MODULAR_CSR_IRQ_FAULT;
    const unsigned opposite = fault == hw::CORE_OK ? MODULAR_CSR_IRQ_FAULT : MODULAR_CSR_IRQ_DONE;
    check(!out.status[0] && bool(out.status[1]) == (fault == hw::CORE_OK) &&
          out.status.range(5, 2) == fault && out.status.range(127, 64) == retired,
          "real core terminal status, distinct HALT/fault and retired count");
    check(out.irq && (out.irq_pending.to_uint() & event) && !(out.irq_pending.to_uint() & opposite),
          "real terminal IRQ, no opposite event");
    check(!h.pending() && h.accepted == h.completed, "terminal checked after memory drain");
}
void verifySuccess(SystemTransport& h, rt::Runtime& runtime) {
    const auto completion = runtime.wait();
    check(completion.status == 6 && (completion.pending & MODULAR_CSR_IRQ_DONE) &&
          completion.polls > 0 && completion.polls <= poll_budget, "runtime completion from real CSR reads");
    verifyTerminal(h, hw::CORE_OK, sentinel_words);
    check(h.accepted == 12 && h.completed == 12 && h.fetches == sentinel_words &&
          h.word(0) == sentinel && h.word(1) == sentinel,
          "compiled execution: seven fetches/retirements, twelve requests/ACKs, both words 0x1123");
    check(runtime.snapshot().value == sentinel_words, "actual terminal Snapshot64 low/high reconstruction");
}
void reset(rt::Runtime& runtime, SystemTransport& h) {
    const auto commands = h.loader_commands;
    runtime.softReset();
    check(!runtime.needsReset() && !runtime.uncertain() && !h.output().status[0] &&
          !h.output().status[1] && h.output().status.range(127, 64) == 0 &&
          h.output().irq_pending == 0, "explicit soft reset reaches real core and CSR");
    check(h.loader_commands == commands && h.read32(aperture + loader_status).data == 1 &&
          h.read32(aperture + loader_entry).data == 0 &&
          h.read32(aperture + loader_words).data == sentinel_words,
          "soft reset preserves committed instruction RAM and metadata");
    enableIrq(h);
}

void integration(const std::vector<std::uint32_t>& image, std::uint32_t data_base) {
    SystemTransport h(data_base);
    rt::Config config;
    config.poll_budget = poll_budget;
    rt::Runtime runtime(h, aperture, config);
    const auto found = runtime.discover();
    check(found.id == MODULAR_CSR_ID_VALUE && found.capabilities == 15 &&
          found.loader_id == 0x4c445231 && found.loader_status == 0 &&
          found.status == 0 && found.pending == 0 && found.ack == 0,
          "Runtime.discover reads actual restricted system identity/capabilities");
    runtime.load(image, 0);
    check(h.loader_commands == image.size() + 2 &&
          h.read32(aperture + loader_words).data == image.size(),
          "Runtime.load writes actual compiled words through BEGIN/WRITE/COMMIT");
    enableIrq(h);
    h.beginLaunch(1); h.hold_first_ack = true;
    runtime.start();
    for (unsigned i = 0; i < 512 && !h.pending(); ++i) h.tick();
    check(h.pending() && h.accepted == 1 && h.completed == 0 && h.word(0) == sentinel &&
          h.output().status[0] && h.output().status[11], "first store committed; ACK held indefinitely");
    const auto writes = h.writes, reads = h.reads, ticks = h.ticks;
    expectError(rt::Error::Timeout, [&] { runtime.wait(); });
    check(h.writes == writes && h.reads - reads == 3 * poll_budget + 1 &&
          h.ticks - ticks == (3 * poll_budget + 1) * (2 * io_padding + 1),
          "wait timeout is bounded read-only polling plus ownership read, advancing real core");
    check(runtime.needsReset() && !runtime.uncertain() && h.pending() && h.completed == 0,
          "timeout neither cancels nor resets outstanding memory work");
    const auto snapshot = runtime.snapshot();
    check(snapshot.value == first_store_retired && snapshot.sequence != 0 &&
          h.output().status.range(127, 64) == first_store_retired && h.pending(),
          "real stable Snapshot64 at first store is three, without private-state rollover forcing");
    const auto busy_writes = h.writes;
    expectError(rt::Error::Busy, [&] { runtime.softReset(); });
    check(h.writes == busy_writes && h.pending() && h.accepted == 1 && h.completed == 0,
          "busy Runtime.softReset refuses with ZERO transport writes, retains ACK");
    const auto stage = h.read32(aperture + stage_data).data;
    check(h.write32(aperture + stage_data, 0, 0) == 0 &&
          h.write32(aperture + stage_data, 0, 15) == 2 &&
          h.read32(aperture + stage_data).data == stage &&
          h.write32(aperture + loader_command, 0) == 2,
          "busy loader rejects mutation atomically but permits zero strobes");
    h.hold_first_ack = false;
    verifySuccess(h, runtime);
    std::puts("PASS runtime SYSTEM epoch=1 held-ACK Timeout/snapshot/zero-write Busy/retry completion");

    reset(runtime, h);
    const auto loaded = h.loader_commands;
    h.beginLaunch(2); runtime.start(); verifySuccess(h, runtime);
    check(h.loader_commands == loaded, "epoch two relaunch uses same image WITHOUT reload");
    std::puts("PASS runtime SYSTEM epoch=2 no-reload relaunch, twelve exact all-lane tags");

    // A separate drained load/fault case: do not patch a live core or its RAM.
    reset(runtime, h);
    auto corrupted = image;
    corrupted[0] = 0xffffffffu;
    runtime.load(corrupted, 0);
    h.beginLaunch(3); runtime.start();
    expectError(rt::Error::Fault, [&] { runtime.wait(); });
    verifyTerminal(h, hw::CORE_ILLEGAL, 0);
    check(h.fetches == 1 && h.accepted == 0 && h.completed == 0 && runtime.needsReset(),
          "corrupted instruction zero executes real ILLEGAL, no memory requests or false DONE");
    const auto blocked_writes = h.writes;
    expectError(rt::Error::Fault, [&] { runtime.start(); });
    check(h.writes == blocked_writes, "fault cannot be silently cleared/relaunched");
    reset(runtime, h);
    runtime.load(image, 0);
    h.beginLaunch(4); runtime.start(); verifySuccess(h, runtime);
    std::puts("PASS runtime SYSTEM epoch=3 actual ILLEGAL/IRQFAULT; epoch=4 explicit reset/reload recovery");

    // Optional directed tag fault, using the same real core and runtime. Send
    // the old epoch first, retain its correct ACK, then drain before faulting.
    reset(runtime, h);
    h.beginLaunch(5); h.inject_stale = true;
    runtime.start();
    expectError(rt::Error::Fault, [&] { runtime.wait(); });
    verifyTerminal(h, hw::CORE_PROTOCOL, first_store_retired);
    check(h.stale_sent && h.stale_responses == 1 && h.accepted == 1 && h.completed == 1,
          "stale epoch cannot finish request; correct old-tag ACK drains before protocol fault");
    h.inject_stale = false;
    reset(runtime, h);
    h.beginLaunch(6); runtime.start(); verifySuccess(h, runtime);
    check(!h.trap, "integration transport remained trap-free");
    std::printf("PASS runtime SYSTEM epoch=5 stale/drain fault; epoch=6 recovery; %llu ticks, %llu reads, %llu writes\n",
                static_cast<unsigned long long>(h.ticks), static_cast<unsigned long long>(h.reads),
                static_cast<unsigned long long>(h.writes));
}

std::vector<std::uint32_t> readHex(const char* path) {
    std::ifstream input(path);
    if (!input) throw std::runtime_error("cannot open compiled HEX artifact");
    std::vector<std::uint32_t> words;
    std::string token;
    while (input >> token) {
        if (words.size() == capacity || token.size() != 8)
            throw std::runtime_error("HEX requires at most 256 eight-digit words");
        std::uint32_t word = 0;
        for (char c : token) {
            unsigned digit;
            if (c >= '0' && c <= '9') digit = unsigned(c - '0');
            else if (c >= 'a' && c <= 'f') digit = unsigned(c - 'a') + 10;
            else if (c >= 'A' && c <= 'F') digit = unsigned(c - 'A') + 10;
            else throw std::runtime_error("invalid HEX digit");
            word = (word << 4) | digit;
        }
        words.push_back(word);
    }
    if (!input.eof() || words.size() != sentinel_words)
        throw std::runtime_error("expected checked seven-word compiled sentinel");
    return words;
}
} // namespace

int main(int argc, char** argv) {
    try {
        if (argc > 3) throw std::runtime_error("usage: runtime_system_tb [compiled.hex [data_base]]");
        const char* hex = argc > 1 ? argv[1] : "build/modular_sentinel/modular_sentinel.hex";
        std::uint32_t data_base = 0x1000;
        if (argc > 2) {
            const std::string argument(argv[2]);
            std::size_t used = 0;
            const auto value = std::stoull(argument, &used, 0);
            if (argument.empty() || argument[0] == '-' || used != argument.size() ||
                value > 0xfffffff8ULL || (value & 3))
                throw std::runtime_error("data_base must be aligned uint32 with space for two words");
            data_base = static_cast<std::uint32_t>(value);
        }
        const auto image = readHex(hex); // Syntax only; runner MUST check provenance first.
        apertureTests(data_base);
        integration(image, data_base);
        std::printf("PASS modular runtime SYSTEM: %llu checks; HEX=%s data_base=0x%08x\n",
                    static_cast<unsigned long long>(checks), hex, data_base);
        return 0;
    } catch (const std::exception& e) {
        std::fprintf(stderr, "FAIL runtime SYSTEM: %s\n", e.what());
        return 1;
    }
}