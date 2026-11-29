// CORE-ONLY native HLS model test. NOT a singleCoreSystem/physical launch ABI.
// gp/x3 is seeded using EXISTING direct core config inputs, before start.
#include "modular/rv_core.h"
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <map>
#include <string>
#include <vector>
using namespace riscv_gpgpu_hls::modular;
namespace {
unsigned checks = 0;
void check(bool ok, const char* message) {
    ++checks;
    if (!ok) { std::fprintf(stderr, "FAIL: %s\n", message); std::exit(1); }
}
constexpr uint32_t PARAM = 0x60000300, A = 0x60000400, B = 0x60000500, C = 0x60000600;
const uint32_t av[4] = {0, 1, 0xffffffffu, 0x80000000u};
const uint32_t bv[4] = {7, 100, 1, 0x80000000u};
const uint32_t result[4] = {7, 101, 0, 0};

void run(const std::vector<uint32_t>& words, unsigned n, bool seed = true) {
    CoreState<4> s, next;
    auto tick = [&](const CoreInputs<4>& in) {
        CoreOutputs out = coreTick(s, next, in);
        s = next;
        return out;
    };
    for (unsigned lane = 0; lane < 4; ++lane) {
        CoreInputs<4> in;
        in.config_valid = true; in.config_lane = lane;
        in.config_register = 3; in.config_data = seed ? lane : 0;
        check(tick(in).events[4], "test-only lane config accepted");
    }
    std::map<uint32_t, uint32_t> mem;
    mem[PARAM] = A; mem[PARAM + 4] = B; mem[PARAM + 8] = C; mem[PARAM + 12] = n;
    for (unsigned lane = 0; lane < 4; ++lane) {
        mem[A + 4 * lane] = av[lane]; mem[B + 4 * lane] = bv[lane];
        mem[C + 4 * lane] = 0xdeadbeefu;
    }
    CoreInputs<4> start;
    start.start = true; start.start_pc = 0; start.active_mask = 15;
    start.epoch = 19; start.warp = 23; start.cu = 7;
    check(tick(start).events[2], "start accepted at PC zero");
    unsigned param_count[4] = {}, global_count[4] = {}, accepted = 0, acknowledged = 0;
    unsigned store_count[4] = {}, load_a[4] = {}, load_b[4] = {};
    unsigned param_seen[4][4] = {};
    unsigned retired_at_request = 0, due = 0;
    bool pending = false, held = false;
    RequestBits held_packet = 0;
    MemoryRequest request;
    unsigned guard = words.size();
    for (unsigned i = 0; i < words.size(); ++i)
        if ((words[i] & 0x707f) == 0x7063) guard = i;
    unsigned ticks = 0;
    for (; ticks < 10000 && s.running; ++ticks) {
        CoreInputs<4> in;
        // Delayed instruction fetch, request backpressure, delayed load/store ACK.
        if (s.if_stage.valid && ticks % 3 == 0) {
            unsigned pc = s.if_stage.pc.to_uint();
            check(pc % 4 == 0 && pc / 4 < words.size(), "bounded aligned instruction fetch");
            in.instruction_valid = true; in.instruction = words[pc / 4];
        }
        in.memory_ready = ticks % 5 == 0;
        if (pending && ticks >= due) {
            MemoryResponse rsp = responseFor(request);
            rsp.data = mem.at(request.address.to_uint());
            in.response_valid = true; in.response = packResponse(rsp);
            check(matches(request, unpackResponse(in.response)), "all five response tags exact");
        }
        uint64_t before_retired = s.retired.to_uint64();
        CoreOutputs out = tick(in);
        check(s.mask == 15, "all four lanes remain active, no masked execution");
        if (held) check(out.memory_valid && out.memory_request == held_packet, "held request stable");
        held = out.memory_valid && !in.memory_ready;
        held_packet = out.memory_request;
        if (pending) check(s.retired == retired_at_request, "no memory retirement before final lane ACK/writeback");
        if (out.memory_valid && in.memory_ready) {
            check(!pending, "one outstanding memory request");
            request = unpackRequest(out.memory_request);
            unsigned lane = request.lane.to_uint();
            uint32_t address = request.address.to_uint();
            check(lane < 4 && lane == accepted % 4, "request lane tags in exact 0..3 order");
            check(request.transaction == accepted && request.epoch == 19 &&
                  request.cu == 7 && request.warp == 23, "transaction/epoch/CU/warp tags exact");
            check(out.memory_request.range(159, 135) == 0 && request.byte_enable == 15 &&
                  request.size_log2 == 2 && (address & 3) == 0, "aligned full-word protocol");
            check(mem.count(address) == 1, "no unexpected memory address");
            if (address >= PARAM && address < PARAM + 16) {
                check(!request.write, "parameter block read-only");
                ++param_count[lane]; ++param_seen[lane][(address - PARAM) / 4];
            } else {
                check(n != 3, "divergent guard must fault BEFORE all global accesses");
                unsigned index = seed ? lane : 0;
                check(address == A + 4 * index || address == B + 4 * index ||
                      address == C + 4 * index, "lane tag binds exact independent address");
                ++global_count[lane];
                if (request.write) {
                    check(address == C + 4 * index && load_a[lane] == 1 && load_b[lane] == 1,
                          "one store after both dependent loads");
                    check(request.data == result[index], "modulo-32-bit store result");
                    ++store_count[lane];
                } else {
                    check(address != C + 4 * index, "only A/B global loads");
                    if (address == A + 4 * index) ++load_a[lane]; else ++load_b[lane];
                }
            }
            ++accepted; pending = true; due = ticks + 7;
            retired_at_request = before_retired;
        }
        if (in.response_valid && out.response_ready) {
            // Store becomes visible at the acknowledged transaction boundary.
            if (request.write) mem[request.address.to_uint()] = request.data.to_uint();
            pending = false; ++acknowledged;
        }
    }
    check(ticks < 10000 && !pending && !held, "bounded stop with all work drained");
    check(accepted == acknowledged && s.requests == accepted && s.responses == acknowledged &&
          s.bad_responses == 0, "exact request/response counters, no bad tags");
    const bool divergent = n == 3;
    check(s.fault == (divergent ? CORE_DIVERGENCE : CORE_OK) && s.halted == !divergent,
          "n3 divergence fault distinct from n4 HALT");
    check(s.retired == (divergent ? guard : words.size()), "independently counted exact machine retirement");
    for (unsigned lane = 0; lane < 4; ++lane) {
        check(param_count[lane] == 4, "four uniform argument loads per lane");
        for (unsigned p = 0; p < 4; ++p) check(param_seen[lane][p] == 1, "each parameter loaded exactly once per lane");
        check(global_count[lane] == (divergent ? 0 : 3) &&
              store_count[lane] == (divergent ? 0 : 1), "exact THREE global requests per lane (plus four parameter reads)");
        uint32_t expected = divergent || (!seed && lane != 0) ? 0xdeadbeefu : result[lane];
        check(mem.at(C + lane * 4) == expected, "four distinct output words / unseeded negative control");
        check(s.registers[lane][3] == (seed ? lane : 0), "gp lane seed preserved");
        // x0 is architecturally hardwired in decode, not its backing storage.
        CoreInputs<4> read_zero;
        read_zero.config_lane = lane; read_zero.config_register = 0;
        check(tick(read_zero).register_data == 0, "architectural x0 reads zero");
    }
    std::printf("CORE_ONLY_PTX_MODEL_PASS n=%u seed=%s mask=F retired=%llu param_requests=%u global_requests=%u total=%u ticks=%u\n",
                n, seed ? "TEST_CONFIG" : "ZERO_GP_NEGATIVE_CONTROL", s.retired.to_uint64(),
                16u, divergent ? 0u : 12u, accepted, ticks);
}
}
int main(int argc, char** argv) {
    check(argc == 2, "provide generated hex path");
    std::ifstream input(argv[1]);
    check(bool(input), "open generated machine hex");
    std::vector<uint32_t> words;
    std::string line;
    while (std::getline(input, line)) {
        check(line.size() == 8 && line.find_first_not_of("0123456789abcdef") == std::string::npos,
              "strict hex format");
        words.push_back(static_cast<uint32_t>(std::stoul(line, nullptr, 16)));
    }
    check(!words.empty() && words.size() < 256 && words.back() == 0x302b, "generated bounded HALT program");
    run(words, 4); run(words, 3); run(words, 4, false);
    std::printf("PASS %u checks; actual coreTick/ap_int model ONLY; no integrated-system ABI or hardware proof\n", checks);
}