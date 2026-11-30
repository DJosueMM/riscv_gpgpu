#include "csr_smoke_top.h"
#include <cstdint>
#include <cstdlib>
#include <iostream>

// Expectations intentionally use numeric v1 offsets/fields, NOT generated macros,
// csrByteMask, or the bank's decoder. This catches a consistently wrong map.
namespace {
unsigned checks = 0;
void check(bool ok, const char* message) {
    ++checks;
    if (!ok) {
        std::cerr << "FAIL check " << checks << ": " << message << '\n';
        std::exit(1);
    }
}
struct Harness {
    ap_uint<35> response = 0;
    ap_uint<5> pulses = 0;
    ap_uint<96> config = 0;
    bool enabled = false, irq = false;
    unsigned status = 0, events = 0;
    uint64_t live = 0;
    unsigned code = 0;
    uint32_t value = 0;

    void tick(bool valid, bool write, uint32_t address = 0,
              uint32_t data = 0, unsigned strobes = 15, bool reset = false) {
        modular_csr_tick(reset, valid, write, address, data, strobes,
            status, events, live, response, pulses, enabled, config, irq);
        check(bool(response[34]) == (valid && !reset), "response valid");
        code = response.range(33, 32).to_uint();
        value = response.range(31, 0).to_uint();
        if (!valid || reset) check(response == 0, "idle/reset response zero");
        if (write || code) check(value == 0, "write/error data zero");
    }
    void reset() {
        status = 0; events = 0; live = 0;
        tick(true, true, 16, 1, 15, true);
        check(!enabled && config == 0 && !irq && pulses == 0, "reset outputs");
    }
    uint32_t read(uint32_t address, unsigned expected = 0) {
        tick(true, false, address, 0, 0);
        check(code == expected, "read result");
        check(pulses == 0, "reads never pulse");
        return value;
    }
    void write(uint32_t address, uint32_t data, unsigned strobes = 15,
               unsigned expected = 0) {
        tick(true, true, address, data, strobes);
        check(code == expected, "write result");
    }
    void command(unsigned sequence, unsigned opcode, unsigned expected = 0,
                 unsigned expected_pulse = 0) {
        write(20, (sequence << 16) | opcode, 15, expected);
        check(pulses == expected_pulse, "command pulse encoding");
    }
};

uint32_t mergeBytes(uint32_t before, uint32_t data, unsigned strobes) {
    uint32_t result = before;
    // Deliberately arithmetic byte reference, independent of HLS mask logic.
    uint64_t place = 1;
    for (unsigned lane = 0; lane != 4; ++lane, place *= 256) {
        if ((strobes / (1u << lane)) % 2) {
            const unsigned old_byte = (before / place) % 256;
            const unsigned new_byte = (data / place) % 256;
            result = uint32_t(uint64_t(result) - old_byte * place + new_byte * place);
        }
    }
    return result;
}

void addressAndLanes(Harness& h) {
    h.reset();
    const uint32_t immutable[] = {0x4d435301, 0x10000, 31, 0};
    for (unsigned i = 0; i < 4; ++i)
        check(h.read(i * 4) == immutable[i], "numeric ID/version/caps/status");
    // All low address bits, including historical dropped bits 2 and 3:
    // different adjacent registers retain independent values on every lane mask.
    uint32_t expected[3] = {0, 0, 0};
    for (unsigned round = 0; round < 8; ++round) {
        for (unsigned s = 0; s != 16; ++s) {
            for (unsigned reg = 0; reg != 3; ++reg) {
                const uint32_t data = 0x9385b7e1u ^ (0x18273645u * (round * 3 + reg));
                h.write(36 + 4 * reg, data, s);
                check(h.pulses == 0, "config no pulse");
                expected[reg] = mergeBytes(expected[reg], data, s);
                for (unsigned other = 0; other != 3; ++other)
                    check(h.read(36 + 4 * other) == expected[other], "independent byte lanes/address decode");
                check(h.config.range(31, 0) == expected[0] &&
                      h.config.range(63, 32) == expected[1] &&
                      h.config.range(95, 64) == expected[2], "packed config ordering");
            }
        }
    }
    // Every address bit is toggled for every mapped word. Mapped aliases must
    // decode to their own contents; unaligned/unmapped addresses must error.
    h.write(16, 1); h.write(28, 9);
    uint32_t words[15] = {0x4d435301, 0x10000, 31, 4, 1, 0, 0, 9, 0,
                          expected[0], expected[1], expected[2], 0, 0, 0};
    for (unsigned base = 0; base < 60; base += 4) {
        for (unsigned bit = 0; bit < 32; ++bit) {
            const uint32_t addr = base ^ (uint32_t(1) << bit);
            const bool mapped = addr <= 56 && addr % 4 == 0;
            if (mapped) {
                const uint32_t data = h.read(addr, addr == 20 ? 2 : 0);
                if (addr != 20) check(data == words[addr / 4], "all address bits read independently");
            } else {
                h.read(addr, 1);
                h.write(addr, 0xffffffff, 15, 1);
                check(h.pulses == 0 && h.enabled, "bad address no command/enable effects");
            }
        }
    }
    for (unsigned addr = 0; addr < 256; ++addr) {
        if (addr > 56 || addr % 4) {
            h.read(addr, 1); h.write(addr, 0xffffffff, 0, 1);
        }
    }
    for (unsigned i = 0; i < 3; ++i)
        check(h.read(36 + i * 4) == expected[i], "invalid writes preserve config");
    // Every mapped RO word rejects writes regardless of WSTRB.
    for (unsigned addr : {0u, 4u, 8u, 12u, 24u, 48u, 52u, 56u})
        for (unsigned s = 0; s < 16; ++s) h.write(addr, 0xffffffff, s, 2);
    // Subword writes to bit-zero-only ENABLE and four-bit mask.
    for (unsigned s = 0; s < 16; ++s) {
        h.write(16, 0); h.write(28, 0);
        h.write(16, 0xffffffff, s); h.write(28, 0xffffffff, s);
        check(h.read(16) == (s & 1 ? 1u : 0u), "enable low lane only");
        check(h.read(28) == (s & 1 ? 15u : 0u), "mask low lane only");
    }
}

void commandsAndSnapshot(Harness& h) {
    // Exhaust every opcode/state/enable combination using an independent table.
    for (unsigned enabled = 0; enabled < 2; ++enabled) {
        for (unsigned status = 0; status < 4; ++status) {
            for (unsigned op = 0; op < 9; ++op) {
                h.reset(); h.write(16, enabled); h.status = status;
                const bool busy = status & 1, halted = status & 2;
                bool accept = op == 6 || (op == 5 && !busy);
                accept |= enabled && ((op == 1 && !busy && !halted) ||
                    (op == 2 && busy && !halted) ||
                    ((op == 3 || op == 4) && !busy && halted));
                const unsigned code = accept ? 0 : 3;
                const unsigned pulse = accept && op < 6 ? 1u << (op - 1) : 0;
                h.command(42, op, code, pulse);
                check(h.read(24) == ((42u << 16) | code), "fresh ACK includes rejection");
                h.command(42, op, 3);
                check(h.read(24) == ((42u << 16) | code), "duplicate leaves ACK intact");
                h.command(0, op, 3);
                check(h.read(24) == ((42u << 16) | code), "zero sequence leaves ACK intact");
                h.tick(false, false);
                check(h.pulses == 0, "pulse clears next invocation");
            }
        }
    }
    h.reset(); h.write(16, 1);
    for (unsigned s = 0; s < 15; ++s) {
        h.write(20, 0x12340001, s, 2);
        check(h.pulses == 0 && h.read(24) == 0, "partial command atomic rejection");
    }
    h.command(1, 0x101, 3); // reserved bits cannot sneak a START pulse through
    h.command(65535, 1, 0, 1);
    h.command(1, 1, 0, 1); // sequence wrap, only immediate equality deduplicates
    h.write(36, 0x13579bdf); h.write(40, 0x2468ace0);
    h.write(44, 0xfeedbeef); h.write(28, 15);
    h.status = 1;
    const uint32_t old_ack = h.read(24);
    for (unsigned addr : {16u, 36u, 40u, 44u}) {
        h.write(addr, 0xffffffff, 15, 3);
        check(h.pulses == 0, "busy config rejects without pulses");
        h.write(addr, 0xffffffff, 0);
    }
        check(h.enabled && h.read(36) == 0x13579bdf && h.read(40) == 0x2468ace0 &&
            h.read(44) == 0xfeedbeef && h.read(24) == old_ack, "busy config preserves state/ACK");
    h.command(2, 1, 3); // START busy rejection
    h.command(3, 5, 3); // safe reset busy rejection
        check(h.read(28) == 15 && (h.read(32) & 4) && h.irq && h.enabled &&
            h.read(36) == 0x13579bdf && h.read(40) == 0x2468ace0 &&
            h.read(44) == 0xfeedbeef, "busy reset preserves nonzero bank state");
    h.live = 0x12345678abcdef01ULL;
    h.command(4, 6); // busy snapshot, no enabled/idle gating
    check(h.read(48) == 0xabcdef01 && h.read(56) == 4, "busy snapshot low and sequence");
    h.live = 0xfedcba9876543210ULL;
    h.events = 3; h.tick(false, false); h.events = 0;
    check(h.read(52) == 0x12345678 && h.read(48) == 0xabcdef01, "stable high/low despite live change/events");
    h.command(5, 5, 3);
    check(h.read(48) == 0xabcdef01 && h.enabled, "busy reset preserves snapshot/enable");
    h.status = 0; h.command(6, 1, 0, 1);
    check(h.read(52) == 0x12345678, "start preserves shadow");
    h.write(36, 0xdeadbeef); h.write(28, 15);
    h.events = 2; h.command(7, 5, 0, 16); h.events = 0;
    check(!h.enabled && h.config == 0 && !h.irq, "idle softreset clears config/mask");
    check(h.read(32) == 2 && h.read(28) == 0 && h.read(24) == (7u << 16), "reset event survives and ACK retained");
    check(h.read(48) == 0 && h.read(52) == 0 && h.read(56) == 0, "idle reset clears shadows");
    h.status = 3; h.command(8, 6); // disabled+busy+halted snapshot still allowed
    check(h.read(56) == 8, "snapshot independent of all engine state");
    h.events = 15;
    h.tick(true, true, 20, 0x00090001, 15, true);
    h.events = 0; h.status = 0;
    check(h.pulses == 0 && !h.enabled && !h.irq && h.config == 0, "hard reset dominates command/events");
    check(h.read(24) == 0 && h.read(32) == 0 && h.read(56) == 0, "hard reset clears ACK/events/snapshot");
}

void interrupts(Harness& h) {
    // Native: exhaust all combinations. RTL smoke: zero, each one-hot, all
    // bits, and strobe equivalence classes; not exhaustive combined masks.
#ifdef CSR_SMOKE_COSIM
    const unsigned masks[] = {0, 1, 2, 4, 8, 15};
    const unsigned strobes[] = {0, 1, 2, 15};
#else
    const unsigned masks[] = {0, 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15};
    const unsigned strobes[] = {0, 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15};
#endif
    for (unsigned old : masks) {
        for (unsigned event : masks) {
            for (unsigned clear : masks) {
                for (unsigned s : strobes) {
                    h.reset(); h.write(28, 15);
                    h.events = old; h.tick(false, false); h.events = event;
                    h.write(32, 0xffffff00u | clear, s); h.events = 0;
                    const unsigned expected = (old & ~(s & 1 ? clear : 0u)) | event;
                    check(h.irq == (expected != 0), "post-write IRQ set dominance");
                    check(h.read(32) == expected, "W1C lane/event reference");
                    check(h.read(32) == expected, "pending not read-to-clear");
                }
            }
        }
    }
    h.reset(); h.status = 1;
    h.events = 15; h.tick(false, false); h.events = 0;
    check(!h.irq, "mask defaults disabled despite pending");
    for (unsigned mask = 0; mask < 16; ++mask) {
        h.write(28, mask);
        check(h.irq == (mask != 0) && h.read(32) == 15, "busy-safe mask never clears pending");
    }
    h.write(32, 15); check(!h.irq && h.read(32) == 0, "W1C deasserts IRQ");
    h.command(1, 1, 3); check(h.irq && h.read(32) == 4, "local rejection IRQ");
    h.write(32, 15);
    h.events = 1; h.read(0xffffffff, 1); h.events = 0;
    check(h.read(32) == 1, "external event survives bad transaction");
    h.write(32, 15); h.command(2, 6);
    check(h.read(32) == 8, "local snapshot IRQ");
}
} // namespace

int main() {
    Harness h;
    addressAndLanes(h);
    commandsAndSnapshot(h);
    interrupts(h);
    std::cout << "PASS modular CSR smoke: " << checks
              << " checks (full address bits, all WSTRB, controls, snapshot, IRQ)\n";
#ifdef CSR_SMOKE_COSIM
    std::cout << "CSR coverage: bounded RTL IRQ mask/strobe classes; native remains exhaustive\n";
#else
    std::cout << "CSR coverage: exhaustive native IRQ masks and strobes\n";
#endif
    return 0;
}
