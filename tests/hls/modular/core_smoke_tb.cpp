#include "core_smoke_top.h"
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <map>
#include <vector>
using namespace riscv_gpgpu_hls::modular;
namespace {
unsigned checks = 0, ticks = 0;
void check(bool condition, const char* message) {
    ++checks;
    if (!condition) { std::fprintf(stderr, "FAIL tick %u: %s\n", ticks, message); std::exit(1); }
}
uint32_t I(unsigned op, unsigned rd, unsigned f3, unsigned rs, int imm) {
    return (uint32_t(imm) & 4095) << 20 | rs << 15 | f3 << 12 | rd << 7 | op;
}
uint32_t R(unsigned rd, unsigned f3, unsigned a, unsigned b, unsigned f7 = 0) {
    return f7 << 25 | b << 20 | a << 15 | f3 << 12 | rd << 7 | 0x33;
}
uint32_t S(unsigned base, unsigned data, int offset) {
    const uint32_t v = uint32_t(offset) & 4095;
    return (v >> 5) << 25 | data << 20 | base << 15 | 2 << 12 | (v & 31) << 7 | 0x23;
}
uint32_t S_COND(unsigned base, unsigned data, int offset = 0) {
    const uint32_t v = uint32_t(offset) & 4095;
    return (v >> 5) << 25 | data << 20 | base << 15 | 2 << 12 | (v & 31) << 7 | 0x2b;
}
uint32_t B(unsigned f3, unsigned a, unsigned b, int offset) {
    const uint32_t v = uint32_t(offset) & 8191;
    return ((v >> 12) & 1) << 31 | ((v >> 5) & 63) << 25 | b << 20 |
           a << 15 | f3 << 12 | ((v >> 1) & 15) << 8 | ((v >> 11) & 1) << 7 | 0x63;
}
uint32_t J(unsigned rd, int offset) {
    const uint32_t v = uint32_t(offset) & 0x1fffff;
    return ((v >> 20) & 1) << 31 | ((v >> 1) & 1023) << 21 |
           ((v >> 11) & 1) << 20 | ((v >> 12) & 255) << 12 | rd << 7 | 0x6f;
}
struct Ports {
    bool fetch = false, request = false, response_ready = false;
    ap_uint<32> address = 0, reg = 0, events = 0;
    RequestBits packet = 0;
    ap_uint<128> status = 0;
    ap_uint<512> snapshot = 0;
};
struct Harness {
    Ports p;
    std::map<uint32_t, uint32_t> program, memory;
    bool pending = false, injected = false, injection_done = false;
    bool busy_controls_checked = false, held = false;
    int bad_tag = -1;
    bool bus_fault = false, reserved_fault = false, invalid_fault = false;
    unsigned fault_after = 0;
    bool snapshot_pending = false;
    ap_uint<128> busy_snapshot_status = 0;
    RequestBits held_packet = 0;
    MemoryRequest pending_request;
    unsigned due = 0, accepted = 0, acknowledged = 0, writes = 0;
    unsigned epoch = 19, warp = 23, cu = 7, mask = 15, req_mask = 0;
    unsigned expected_lane = 0;
    uint64_t last_retired = 0;
    unsigned max_wait = 0, waiting_ticks = 0;
    Ports call(ap_uint<256> control = 0, bool iv = false, uint32_t instruction = 0,
               bool instruction_fault = false, bool ready = false,
               bool rv = false, ResponseBits response = 0) {
        modular_core_tick(control, iv, instruction, instruction_fault, ready, rv, response,
            p.fetch, p.address, p.request, p.packet, p.response_ready, p.status, p.reg,
            p.events, p.snapshot);
        ++ticks;
        const unsigned stages = p.status.range(10, 6).to_uint();
        check((stages & (stages - 1)) == 0, "at most one occupied stage");
        check(!(p.request && p.response_ready), "issue/wait mutually exclusive");
        return p;
    }
    void reset() {
        ap_uint<256> c = 1;
        call(c); check(p.events[0], "stopped reset acknowledged");
        call(); check(p.status == 0, "reset state is stopped and zero");
    }
    void config(unsigned lane, unsigned reg, uint32_t value) {
        ap_uint<256> c = 4; c.range(143, 136) = lane; c.range(148, 144) = reg;
        c.range(191, 160) = value;
        call(c); check(p.events[4], "configuration acknowledged");
    }
    uint32_t read(unsigned lane, unsigned reg) {
        ap_uint<256> c = 0; c.range(143, 136) = lane; c.range(148, 144) = reg;
        call(c); return p.reg.to_uint();
    }
    void load(const std::vector<uint32_t>& words, unsigned base = 64) {
        for (unsigned n = 0; n < words.size(); ++n) program[base + n * 4] = words[n];
    }
    void start(unsigned pc = 64) {
        ap_uint<256> c = 2; c.range(63, 32) = pc; c.range(95, 64) = mask;
        c.range(111, 96) = epoch; c.range(119, 112) = cu; c.range(135, 120) = warp;
        call(c); check(p.events[2], "start acknowledged");
    }
    void step() {
        const bool iv = p.fetch && (ticks % 4 == 0);
        const auto it = program.find(p.address.to_uint());
        const bool instruction_fault = iv && it == program.end();
        const uint32_t instruction = it == program.end() ? 0 : it->second;
        const bool ready = ticks % 5 == 0;
        const bool rv = pending && ticks >= due;
        MemoryResponse response;
        bool sending_bad = false;
        if (rv) {
            response = responseFor(pending_request);
            response.data = memory[pending_request.address.to_uint()];
            if (bus_fault && acknowledged >= fault_after) response.fault = MEMORY_BUS_ERROR;
            if (invalid_fault) response.fault = 15;
            if (bad_tag >= 0 && !injection_done) {
                sending_bad = true;
                switch (bad_tag) {
                case 0: response.transaction ^= ap_uint<16>(1); break;
                case 1: response.epoch ^= ap_uint<16>(1); break;
                case 2: response.cu ^= ap_uint<8>(1); break;
                case 3: response.warp ^= ap_uint<16>(1); break;
                case 4: response.lane ^= ap_uint<8>(1); break;
                }
            }
        }
        ResponseBits rb = packResponse(response);
        if (reserved_fault && rv) rb[127] = true;
        ap_uint<256> control = 0;
        const bool test_controls = pending && !busy_controls_checked;
        if (test_controls) {
            control[0] = true; control[1] = true; control[2] = true;
            control[3] = true; control.range(207, 192) = 91;
        }
        call(control, iv, instruction, instruction_fault, ready, rv, rb);
        if (snapshot_pending) {
            check(p.snapshot.range(127,0) == busy_snapshot_status &&
                  p.snapshot.range(399,384) == 91, "snapshot progresses during memory stall");
            snapshot_pending = false;
        }
        if (test_controls) {
            check(p.events[1] && p.events[3] && p.events[5] && p.events[6],
                  "busy reset/start/config rejected; snapshot serviced");
            busy_controls_checked = true;
            snapshot_pending = true; busy_snapshot_status = p.status;
        }
        if (held) check(p.request && p.packet == held_packet, "request stable under backpressure");
        held = p.request && !ready; held_packet = p.packet;
        if (p.request && ready) {
            check(!pending, "single outstanding request");
            pending_request = unpackRequest(p.packet);
            check(p.packet.range(159, 135) == 0, "reserved request bits zero");
            check(pending_request.byte_enable == 15 && pending_request.size_log2 == 2,
                  "full word byte enables and size");
            check(pending_request.address.range(1, 0) == 0, "aligned request");
            check(pending_request.cu == cu && pending_request.warp == warp &&
                  pending_request.epoch == epoch, "request identity");
            const unsigned eff_mask = req_mask ? req_mask : mask;
            while (expected_lane < 4 && !(eff_mask & (1u << expected_lane))) ++expected_lane;
            check(pending_request.lane == expected_lane, "sequential active lanes");
            ++expected_lane;
            if (expected_lane == 4 || (eff_mask >> expected_lane) == 0) expected_lane = 0;
            check(pending_request.transaction == accepted, "unique sequential transactions");
            ++accepted; pending = true; due = ticks + 11;
            last_retired = p.status.range(127, 64).to_uint64();
            waiting_ticks = 0;
            if (pending_request.write) {
                memory[pending_request.address.to_uint()] = pending_request.data.to_uint(); ++writes;
            }
        }
        if (pending) {
            ++waiting_ticks;
            check(p.status.range(127, 64).to_uint64() == last_retired,
                  "no load/store retirement before response completion");
            if (waiting_ticks > max_wait) max_wait = waiting_ticks;
        }
        if (rv && p.response_ready) {
            if (sending_bad) {
                injection_done = true; injected = true; due = ticks + 9;
            } else { pending = false; ++acknowledged; }
        }
    }
    void run(CoreFault expected = CORE_OK) {
        bool done = false;
        for (unsigned n = 0; n < 6000; ++n) {
            step();
            if (!p.status[0]) { done = true; break; }
        }
        check(done, "bounded completion timeout");
        check(p.status.range(5, 2) == expected, "expected terminal fault");
        check(bool(p.status[1]) == (expected == CORE_OK), "HALT distinct from fault");
        check(!pending && !p.request && !p.response_ready, "all accepted work drained");
        check(accepted == acknowledged, "all stores and loads acknowledged");
    }
};
void alu_program() {
    Harness h; h.reset();
    std::vector<uint32_t> p = {
        0x800000b7, 0x00001117, I(0x13,3,0,0,-1), I(0x13,0,0,0,99), I(0x13,4,0,0,7),
        R(5,0,4,4), R(6,0,4,5,32), R(7,7,3,4), R(8,6,1,4), R(9,4,3,1),
        R(10,2,3,4), R(11,3,3,4), R(12,1,4,4), R(13,5,1,4), R(14,5,1,4,32),
        I(0x13,15,7,3,0x55), I(0x13,16,6,4,0x80), I(0x13,17,4,3,0x55),
        I(0x13,18,2,3,0), I(0x13,19,3,4,-1), I(0x13,21,1,4,3),
        I(0x13,22,5,1,4), I(0x13,23,5,1,0x404)
    };
    // Each taken branch skips an illegal instruction. All six conditions,
    // signed/unsigned distinction, and byte (not word) offsets are checked.
    for (uint32_t branch : {B(0,4,4,8), B(1,4,5,8), B(4,3,4,8),
                            B(5,4,3,8), B(6,4,3,8), B(7,3,4,8)}) {
        p.push_back(branch); p.push_back(0xffffffff);
    }
    p.push_back(B(1,4,4,8)); // Not taken: dependent ADDI must execute.
    p.push_back(I(0x13,24,0,4,1));
    p.push_back(I(0x13,20,0,0,3));
    p.push_back(I(0x13,20,0,20,-1)); p.push_back(B(1,20,0,-4));
    const unsigned jal_pc = 64 + 4 * p.size();
    p.push_back(J(25,8)); p.push_back(0xffffffff);
    const unsigned jalr_pc = 64 + 4 * (p.size() + 1);
    p.push_back(I(0x13,26,0,0,jalr_pc + 9)); // JALR clears bit zero.
    p.push_back(I(0x67,27,0,26,0)); p.push_back(0xffffffff);
    p.push_back(0x302b);
    h.load(p); h.start(); h.run();
    const uint32_t expected[] = {0,0x80000000,0x1044,0xffffffff,7,14,0xfffffff9,7,
        0x80000007,0x7fffffff,1,0,896,0x01000000,0xff000000,0x55,0x87,
        0xffffffaa,1,1,0,56,0x08000000,0xf8000000,8};
    for (unsigned lane = 0; lane < 4; ++lane) {
        for (unsigned reg = 0; reg < 25; ++reg)
            check(h.read(lane,reg) == expected[reg], "independent ALU register expectation");
        check(h.read(lane,25) == jal_pc + 4, "JAL link byte PC");
        check(h.read(lane,27) == jalr_pc + 4, "JALR link byte PC");
    }
    // 23 initial + 6 branches + not-taken branch/ADDI + loop setup/6
    // loop instructions + JAL/setup/JALR/HALT = 42 instructions retired.
    check(h.p.status.range(127,64) == 42, "exact instruction retirement including HALT");
    std::puts("PASS ALU, x0, all branch conditions, backward loop, JAL/JALR");
}
void memory_program(unsigned mask) {
    Harness h; h.mask = mask; h.reset();
    for (unsigned l = 0; l < 4; ++l) {
        h.config(l,1,0x100 + l * 16); h.config(l,2,0x10203040 + l);
        h.config(l,0,0xdeadbeef);
    }
    h.load({S(1,2,0), I(0x03,3,2,1,0), I(0x13,4,0,3,9), S(1,4,4), 0x302b});
    h.start(); h.run();
    unsigned active = 0;
    for (unsigned l = 0; l < 4; ++l) {
        const bool enabled = (mask >> l) & 1;
        check(h.read(l,0) == 0, "x0 configuration ignored");
        check(h.read(l,3) == (enabled ? 0x10203040 + l : 0), "load per-lane value");
        check(h.read(l,4) == (enabled ? 0x10203049 + l : 0), "dependent load ALU result");
        if (enabled) {
            ++active;
            check(h.memory[0x104 + l * 16] == 0x10203049 + l, "correct sentinel write");
        }
    }
    check(h.accepted == active * 3 && h.writes == active * 2, "exact lane request/store counts");
    check(h.p.status.range(127,64) == 5 && h.max_wait >= 10, "stall-safe HALT retirement");
    // Snapshot captures old state, appears on next call, remains stable.
    ap_uint<256> c = 8; c.range(207,192) = 123;
    const ap_uint<128> old_status = h.p.status;
    h.call(c); check(h.p.events[6], "snapshot accepted when stopped");
    h.call(); const ap_uint<512> snapshot = h.p.snapshot;
    check(snapshot.range(127,0) == old_status && snapshot.range(399,384) == 123,
          "snapshot old-state status and sequence");
    check(snapshot.range(255,192) == h.accepted && snapshot.range(319,256) == h.acknowledged,
          "snapshot memory counters");
    h.call(); check(h.p.snapshot == snapshot, "snapshot persists");
    // Restart without resetting registers or counters. All prior stores have
    // completed, and transaction tags continue rather than aliasing immediately.
    h.start(); h.run();
    check(h.accepted == active * 6 && h.p.status.range(127,64) == 10,
          "restart preserves transaction and retirement counters");
    std::printf("PASS stalled LW/SW, sentinel, mask 0x%x, busy controls, snapshot\n", mask);
}
void arithmetic_edges() {
    Harness h; h.reset();
    h.load({I(0x13,1,0,0,-1), I(0x13,2,0,0,32), R(3,1,1,2),
        I(0x13,2,0,0,63), R(4,5,1,2), R(5,5,1,2,32),
        0x80000337, I(0x13,6,0,6,-1), I(0x13,7,0,6,1),
        I(0x13,8,0,0,260), I(0x13,9,0,0,-123), S(8,9,-4),
        I(0x03,10,2,8,-4), 0x302b});
    h.start(); h.run();
    for (unsigned l = 0; l < 4; ++l) {
        check(h.read(l,3) == 0xffffffffu, "register shift masks bit 5");
        check(h.read(l,4) == 1 && h.read(l,5) == 0xffffffffu, "register shift masks to 31");
        check(h.read(l,6) == 0x7fffffffu && h.read(l,7) == 0x80000000u,
              "32-bit add wraps without signed C++ overflow");
        check(h.read(l,10) == uint32_t(-123), "negative signed load/store offsets");
    }
    // AUIPC + a negative JAL immediate cross the unsigned byte-PC wrap point.
    Harness wrap; wrap.reset();
    wrap.load({0x00000097, J(2,-8)}, 0xfffffff8u);
    wrap.program[0xfffffff4u] = 0x302b;
    wrap.start(0xfffffff8u); wrap.run();
    check(wrap.read(0,1) == 0xfffffff8u && wrap.read(0,2) == 0,
          "AUIPC high PC and wrapping JAL link");
    // RV32M (f7=1): MUL, MULH, MULHSU, MULHU, DIV, DIVU, REM, REMU + RISC-V corner cases
    Harness mext; mext.reset();
    for (unsigned l = 0; l < 4; ++l) {
        mext.config(l, 1, -7);              // x1 = -7 (0xfffffff9)
        mext.config(l, 2, 100 + l);         // x2 = 100 + l
        mext.config(l, 3, 0x80000000u);     // x3 = INT32_MIN
        mext.config(l, 4, 0xffffffffu);     // x4 = -1
        mext.config(l, 5, 29);              // x5 = 29
        mext.config(l, 6, 6);               // x6 = 6
    }
    mext.load({
        R(7,  0, 1, 2, 1), // MUL    x7,  x1, x2 -> -7 * (100+l)
        R(8,  1, 1, 2, 1), // MULH   x8,  x1, x2 -> -1 (0xffffffff)
        R(9,  2, 1, 4, 1), // MULHSU x9,  x1, x4 -> upper((-7) * 0xffffffffu) = 0xfffffff9
        R(10, 3, 4, 2, 1), // MULHU  x10, x4, x2 -> upper(0xffffffffu * (100+l)) = 99+l
        R(11, 4, 5, 6, 1), // DIV    x11, x5, x6 -> 29 / 6 = 4
        R(12, 6, 5, 6, 1), // REM    x12, x5, x6 -> 29 % 6 = 5
        R(13, 4, 5, 0, 1), // DIV    x13, x5, x0 -> divide by zero = -1 (0xffffffff)
        R(14, 5, 5, 0, 1), // DIVU   x14, x5, x0 -> divide by zero = 0xffffffff
        R(15, 6, 1, 0, 1), // REM    x15, x1, x0 -> rem by zero = dividend (-7)
        R(16, 7, 1, 0, 1), // REMU   x16, x1, x0 -> remu by zero = dividend (0xfffffff9)
        R(17, 4, 3, 4, 1), // DIV    x17, x3, x4 -> INT32_MIN / -1 = INT32_MIN (0x80000000)
        R(18, 6, 3, 4, 1), // REM    x18, x3, x4 -> INT32_MIN % -1 = 0
        0x302b
    });
    mext.start(); mext.run();
    for (unsigned l = 0; l < 4; ++l) {
        check(mext.read(l, 7)  == uint32_t(-7 * int32_t(100 + l)), "RV32M MUL per lane");
        check(mext.read(l, 8)  == 0xffffffffu, "RV32M MULH negative high word");
        check(mext.read(l, 9)  == 0xfffffff9u, "RV32M MULHSU signed*unsigned high word");
        check(mext.read(l, 10) == 99u + l, "RV32M MULHU unsigned high word");
        check(mext.read(l, 11) == 4u && mext.read(l, 12) == 5u, "RV32M DIV/REM normal");
        check(mext.read(l, 13) == 0xffffffffu && mext.read(l, 14) == 0xffffffffu, "RV32M DIV/DIVU by zero");
        check(mext.read(l, 15) == 0xfffffff9u && mext.read(l, 16) == 0xfffffff9u, "RV32M REM/REMU by zero");
        check(mext.read(l, 17) == 0x80000000u && mext.read(l, 18) == 0u, "RV32M INT32_MIN / -1 overflow");
    }
    // P3: Predicated Conditional Lane Store (SW.COND, op == 0x2B, f3 == 2)
    // Lanes 0 and 2 have rs1 == 0 (skipped); lanes 1 and 3 have valid addresses.
    Harness cstore; cstore.req_mask = 0xAu; cstore.reset();
    cstore.config(0, 1, 0);          cstore.config(0, 2, 0xbad00000u);
    cstore.config(1, 1, 0x200);      cstore.config(1, 2, 0x11112222u);
    cstore.config(2, 1, 0);          cstore.config(2, 2, 0xbad00002u);
    cstore.config(3, 1, 0x208);      cstore.config(3, 2, 0x33334444u);
    cstore.load({
        S_COND(1, 2, 4), // lanes 1,3 write to 0x204, 0x20c; lanes 0,2 skipped
        S_COND(0, 2, 0), // all 4 lanes have rs1 == x0 == 0 -> 0 memory requests
        0x302b
    });
    cstore.start(); cstore.run();
    check(cstore.accepted == 2 && cstore.writes == 2, "SW.COND issues writes only for non-zero base lanes");
    check(cstore.memory[0x204] == 0x11112222u && cstore.memory[0x20c] == 0x33334444u,
          "SW.COND writes exact enabled lane payloads with offset");
    check(cstore.memory.count(0) == 0 && cstore.memory.count(4) == 0,
          "SW.COND skipped lanes do not touch memory");
    std::puts("PASS shift/wrap edges, negative memory offsets, high byte PC, RV32M, SW.COND");
}
void faults() {
    const std::vector<std::vector<uint32_t>> programs = {
        {0xffffffff}, {I(0x13,1,0,0,257), I(0x03,2,2,1,0)},
        {I(0x13,1,0,0,257), S(1,2,0)}, {B(0,0,0,2)}, {J(1,2)},
        {I(0x13,1,0,0,66), I(0x67,2,0,1,0)}, {I(0x03,1,0,0,0)},
        {R(1,0,0,0,2)}, {I(0x13,1,1,0,0x401)}
    };
    for (unsigned k = 0; k < programs.size(); ++k) {
        Harness h; h.reset(); h.load(programs[k]); h.start();
        h.run(k >= 6 || k == 0 ? CORE_ILLEGAL : CORE_ALIGNMENT);
        check(h.accepted == 0, "local fault produces no external side effects");
    }
    { Harness h; h.reset(); h.start(66); h.run(CORE_ALIGNMENT); }
    { Harness h; h.reset(); h.start(); h.run(CORE_FETCH); }
    { Harness h; h.reset(); h.config(1,1,1); h.load({B(0,1,0,8),0x302b,0x302b});
      h.start(); h.run(CORE_DIVERGENCE); }
    // A misaligned later lane must prevent *all* stores in the instruction.
    { Harness h; h.reset(); h.config(3,1,1); h.load({S(1,0,0)});
      h.start(); h.run(CORE_ALIGNMENT); check(h.writes == 0, "prevalidate all lane addresses"); }
    for (int tag = 0; tag < 5; ++tag) {
        Harness h; h.bad_tag = tag; h.reset(); h.load({I(0x03,1,2,0,0),0x302b});
        h.start(); h.run(CORE_PROTOCOL);
        check(h.injected && h.accepted == 1 && h.acknowledged == 1,
              "each mismatched tag consumed without dropping real request");
        check(h.read(0,1) == 0 && h.p.status.range(127,64) == 0,
              "protocol fault cannot writeback or retire load");
    }
    for (unsigned mode = 0; mode < 3; ++mode) {
        Harness h; h.bus_fault = mode == 0; h.reserved_fault = mode == 1;
        h.invalid_fault = mode == 2;
        h.reset(); h.load({S(0,0,0),0x302b}); h.start();
        h.run(mode == 0 ? CORE_MEMORY : CORE_PROTOCOL);
        check(h.p.status.range(127,64) == 0, "failed store not retired");
    }
    { Harness h; h.bus_fault = true; h.fault_after = 1; h.reset();
      h.config(0,1,0xfeedbeef); h.config(1,1,0xfeedbeef);
      h.memory[0] = 123; h.load({I(0x03,1,2,0,0),0x302b}); h.start(); h.run(CORE_MEMORY);
      check(h.accepted == 2 && h.read(0,1) == 0xfeedbeefu && h.read(1,1) == 0xfeedbeefu,
            "later lane fault suppresses whole load writeback"); }
    { Harness h; h.mask = 0; h.reset();
      ap_uint<256> c = 2; h.call(c); check(h.p.events[3], "empty mask start rejected"); }
    std::puts("PASS illegal/alignment/fetch/divergence, five tag mismatches, bus/protocol faults");
}
void lanes32() {
    // Template-level check; the co-sim top deliberately remains four lanes.
    CoreState<32> s, n;
    CoreInputs<32> in;
    in.start = true; in.active_mask = 0xffffffffu;
    coreTick(s,n,in); s = n;
    for (unsigned t = 0; t < 15 && !s.halted; ++t) {
        in.start = false; in.instruction_valid = true; in.instruction = 0x302b;
        coreTick(s,n,in); s = n;
    }
    check(s.halted && s.retired == 1 && s.mask == 0xffffffffu, "32-lane full mask instantiation");
    std::puts("PASS 32-lane template HALT (native only)");
}
}
int main() {
    alu_program(); memory_program(15); memory_program(10); arithmetic_edges(); faults();
#ifndef CORE_SMOKE_COSIM
    lanes32();
#endif
    std::printf("PASS modular core: %u checks, %u top transactions\n", checks, ticks);
    return 0;
}
