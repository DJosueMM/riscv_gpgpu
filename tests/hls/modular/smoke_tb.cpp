// Same bounded scoreboard drives native C++, HLS csim and Vivado XSim cosim.
// Does not invoke the implementation transition model as its own oracle.
#include "smoke_tops.h"
#include <cstdint>
#include <deque>
#include <iostream>
#ifdef SMOKE_STAGE
constexpr int Sources = 1;
#else
constexpr int Sources = 4;
#endif

int main() {
    std::deque<uint64_t> expected;
    unsigned sequence[Sources] = {}, grants[Sources] = {};
    bool pending[Sources] = {};
    unsigned accepted_count = 0, delivered_count = 0, blocked_count = 0;
    int priority = 0, errors = 0;
    bool held = false;
    uint64_t held_data = 0;
    uint32_t rng = 0x5eed1234u;
    auto check = [&](bool ok, int tick, const char* label) {
        if (!ok) {
            std::cerr << "FAIL tick=" << tick << " " << label << '\n';
            ++errors;
        }
    };
    // Reset while pending tests local flush. Final 16 ticks drain bounded queues.
    for (int tick = 0; tick < 420; ++tick) {
        const bool reset = tick == 0 || tick == 211;
        rng ^= rng << 13; rng ^= rng >> 17; rng ^= rng << 5;
        const bool enable = tick >= 404 || tick < 64 || (rng & 3u) != 0;
        const bool output_ready = tick >= 404 ||
            (tick < 64 ? true : (tick >= 180 && tick <= 211 ? false : (rng & 7u) == 0));
        ap_uint<Sources> valid = 0;
        ap_uint<Sources * 64> data = 0;
        for (int i = 0; i < Sources; ++i) {
            if (reset) pending[i] = false;
            if (tick < 404 && (tick < 64 || tick >= 180 || ((rng >> (i + 8)) & 1)))
                pending[i] = true;
            valid[i] = pending[i];
            data.range((i + 1) * 64 - 1, i * 64) =
                (uint64_t(i + 1) << 48) | sequence[i];
        }
        ap_uint<Sources> ready;
        bool out_valid;
        ap_uint<64> out_data;
        ap_uint<32> accepted, delivered, blocked;
#ifdef SMOKE_STAGE
        modular_stage_tick(reset, enable, bool(valid[0]), data, output_ready,
            ready, out_valid, out_data, accepted, delivered, blocked);
#else
        modular_arbiter_tick(reset, enable, valid, data, output_ready,
            ready, out_valid, out_data, accepted, delivered, blocked);
#endif
        if (reset) {
            check(!out_valid && ready == 0, tick, "reset suppresses transfers");
            expected.clear();
            accepted_count = delivered_count = blocked_count = 0;
            priority = 0;
            held = false;
        } else {
            check(out_valid == !expected.empty(), tick, "registered valid / no bypass");
            if (out_valid && !expected.empty())
                check(out_data.to_uint64() == expected.front(), tick, "payload/order");
            if (held) check(out_valid && out_data.to_uint64() == held_data,
                            tick, "stable under backpressure");
            const bool capacity = expected.empty() || output_ready;
            int chosen = -1;
            for (int offset = 0; offset < Sources; ++offset) {
                const int i = (priority + offset) % Sources;
                if (chosen < 0 && valid[i]) chosen = i;
            }
            ap_uint<Sources> expected_ready = 0;
            if (enable && capacity && chosen >= 0) expected_ready[chosen] = 1;
#ifdef SMOKE_STAGE
            expected_ready[0] = enable && capacity;
#endif
            check(ready == expected_ready, tick, "capacity/priority/admission");
            if (out_valid && output_ready) {
                if (!expected.empty()) expected.pop_front();
                ++delivered_count;
            }
            if (out_valid && !output_ready) ++blocked_count;
            for (int i = 0; i < Sources; ++i) {
                if (ready[i] && valid[i]) {
                    ap_uint<64> payload = data.range((i + 1) * 64 - 1, i * 64);
                    expected.push_back(payload.to_uint64());
                    ++sequence[i]; ++grants[i]; ++accepted_count;
                    pending[i] = false;
                    priority = (i + 1) % Sources;
                }
            }
            held = out_valid && !output_ready;
            held_data = out_data.to_uint64();
            check(expected.size() <= 1, tick, "bounded capacity");
        }
        check(accepted == accepted_count, tick, "accepted counter (post tick)");
        check(delivered == delivered_count, tick, "delivered counter (post tick)");
        check(blocked == blocked_count, tick, "counter progresses while stalled");
        if (tick == 63) {
            for (int i = 0; i < Sources; ++i)
                check(grants[i] == unsigned((63 + Sources - 1 - i) / Sources),
                      tick, "fairness under continuous demand");
        }
    }
    check(expected.empty(), 420, "bounded drain completes");
    for (int i = 0; i < Sources; ++i) check(!pending[i], 420, "producer drains");
    if (errors) return 1;
    std::cout << "PASS: modular " << (Sources == 1 ? "stage" : "arbiter")
              << " smoke: 420 ticks, backpressure/reset/order/counters\n";
    return 0;
}