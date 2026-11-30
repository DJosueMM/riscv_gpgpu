#include "router_smoke_top.h"
#include "modular/response_router.h" // I/O types only; NOT the scoreboard oracle.
#include <cstdint>
#include <deque>
#include <iostream>
using namespace riscv_gpgpu_hls::modular;

// Deliberately populate every bit, including reserved bits and all tag fields.
static ResponseBits packet(unsigned id, unsigned cu) {
    ResponseBits b = 0;
    b.range(31, 0) = 0x9e3779b9u * (id + 1);
    b.range(47, 32) = id * 37 + 0x1234;
    b.range(63, 48) = id * 13 + 0xabcd;
    b.range(71, 64) = cu;
    b.range(87, 72) = id * 19 + 0x9876;
    b.range(95, 88) = id * 7 + 0x80;
    b.range(99, 96) = id & 15;
    b.range(127, 100) = 0xabcdef0u ^ (id * 101);
    return b;
}

int main() {
    unsigned tick = 0, errors = 0;
    std::deque<ResponseBits> pending;
    uint64_t cycles = 0, accepted = 0, delivered = 0, blocked = 0;
    uint64_t invalid = 0, rejected = 0, per_cu[4] = {};
    uint64_t total_in = 0, total_out = 0, total_invalid = 0, total_discarded = 0;
    unsigned last_invalid = 0;
    bool fault = false;
    ap_uint<768> shadow = 0;
    ap_uint<16> shadow_sequence = 0;
    auto check = [&](bool ok, const char* why) {
        if (!ok) {
            if (errors < 30) std::cerr << "FAIL router tick=" << tick << " " << why << '\n';
            ++errors;
        }
    };
    auto step = [&](ResponseRouterInputs in) {
        ++tick;
        in.snapshot_sequence = tick * 17;
        ResponseRouterOutputs out;
        modular_router_tick(in.soft_reset, in.force_reset, in.enable,
            in.input_valid, in.input_data, in.ready_bus, in.snapshot_request,
            in.snapshot_sequence, out.input_ready, out.valid_bus, out.data_bus,
            out.reset_ack, out.reset_rejected, out.reset_discarded, out.snapshot_ack,
            out.snapshot_sequence, out.snapshot, out.status);
        const bool reset = in.force_reset || (in.soft_reset && pending.empty());
        check(out.reset_ack == reset, "reset acceptance from old occupancy");
        check(out.reset_rejected == (in.soft_reset && !reset), "busy reset rejection");
        check(out.reset_discarded == (reset && !pending.empty()), "explicit local discard");
        if (reset) {
            total_discarded += pending.size();
            pending.clear();
            cycles = accepted = delivered = blocked = invalid = rejected = 0;
            for (unsigned cu = 0; cu < 4; ++cu) per_cu[cu] = 0;
            fault = false; last_invalid = 0;
            shadow = 0; shadow_sequence = 0;
        }
        ap_uint<64> expected_status = 0;
        expected_status[0] = !pending.empty(); expected_status[1] = fault;
        if (!pending.empty()) expected_status.range(15, 8) = pending.front().range(71, 64);
        expected_status.range(23, 16) = last_invalid;
        check(out.status == expected_status, "pre-tick status / sticky invalid fault");
        check(out.snapshot_ack == in.snapshot_request, "snapshot independent acknowledgement");
        if (in.snapshot_request) {
            shadow = 0;
            shadow.range(63, 0) = cycles; shadow.range(127, 64) = accepted;
            shadow.range(191, 128) = delivered; shadow.range(255, 192) = blocked;
            shadow.range(319, 256) = invalid; shadow.range(383, 320) = rejected;
            for (unsigned cu = 0; cu < 4; ++cu)
                shadow.range((cu + 7) * 64 - 1, (cu + 6) * 64) = per_cu[cu];
            shadow.range(703, 640) = expected_status;
            shadow_sequence = in.snapshot_sequence;
        }
        check(out.snapshot == shadow, "coherent pre-tick snapshot / stable shadow");
        check(out.snapshot_sequence == shadow_sequence, "snapshot sequence retained");
        ap_uint<4> expected_valid = 0;
        ap_uint<512> expected_data = 0;
        bool drain = false;
        if (!pending.empty()) {
            const unsigned cu = pending.front().range(71, 64).to_uint();
            check(cu < 4, "invalid ID never queued");
            if (cu < 4) {
                expected_valid[cu] = 1;
                expected_data = ap_uint<512>(pending.front()) << (cu * 128);
                drain = in.ready_bus[cu];
            }
        }
        check(out.valid_bus == expected_valid, "one-hot exact destination, independent ready");
        check(out.data_bus == expected_data, "all 128 bits stable, tags/fault/reserved opaque");
        const bool admit = !reset && in.enable && (pending.empty() || drain);
        check(out.input_ready == admit, "only accept with capacity, enable and no reset");
        if (!reset) {
            ++cycles;
            if (in.soft_reset) ++rejected;
            if (!pending.empty() && !drain) ++blocked;
            if (drain) {
                ++per_cu[pending.front().range(71, 64).to_uint()];
                pending.pop_front(); ++delivered; ++total_out;
            }
            if (in.input_valid && out.input_ready) {
                ++accepted; ++total_in;
                const unsigned cu = in.input_data.range(71, 64).to_uint();
                if (cu < 4) pending.push_back(in.input_data);
                else { ++invalid; ++total_invalid; fault = true; last_invalid = cu; }
            }
        }
        check(pending.size() <= 1, "single response capacity");
        check(accepted == delivered + invalid + pending.size(), "epoch conservation");
        check(total_in == total_out + total_invalid + total_discarded + pending.size(),
              "global conservation including explicit force-reset discard");
        return out;
    };
    ResponseRouterInputs in;
    in.soft_reset = true; in.snapshot_request = true;
    step(in);

    // Every CU: stable blocked packet, hostile changing input, independent
    // ready bits, snapshots on every blocked tick, reset rejection, then drain
    // with admission disabled. No bypass from input to output.
    for (unsigned cu = 0; cu < 4; ++cu) {
        in = ResponseRouterInputs(); in.input_valid = true;
        in.input_data = packet(cu + 1, cu); step(in);
        for (unsigned stall = 0; stall < 12; ++stall) {
            in.ready_bus = 15 ^ (1u << cu);
            in.input_data = packet(100 + stall, (cu + 1) % 4);
            in.enable = (stall % 3) != 0;
            in.soft_reset = stall == 5;
            in.snapshot_request = true;
            step(in);
        }
        in = ResponseRouterInputs(); in.enable = false; in.ready_bus = 15;
        in.snapshot_request = true; step(in);
        in.ready_bus = 0; in.snapshot_request = false; step(in);
    }

    // Exhaust all representable invalid IDs, not just IDs whose low bits are 0.
    for (unsigned cu = 4; cu < 256; ++cu) {
        in = ResponseRouterInputs(); in.input_valid = true;
        in.input_data = packet(300 + cu, cu); in.snapshot_request = cu % 2;
        step(in);
    }
    // A blocked head cannot accept even an invalid input. On a drain+invalid
    // handshake the old response is delivered and the register becomes empty.
    in = ResponseRouterInputs(); in.input_valid = true;
    in.input_data = packet(700, 2); step(in);
    in.input_data = packet(701, 254); in.snapshot_request = true; step(in);
    in.ready_bus = 1 << 2; step(in);
    in = ResponseRouterInputs(); step(in);

    // Busy soft reset still rejects on a drain/replacement tick.
    in.input_valid = true; in.input_data = packet(710, 0); step(in);
    in.soft_reset = true; in.ready_bus = 15; in.input_data = packet(711, 3);
    in.snapshot_request = true; step(in);
    // Force reset wins over soft reset and suppresses simultaneous transfers.
    in.force_reset = true; step(in);
    in = ResponseRouterInputs(); in.ready_bus = 15; step(in);
    in.soft_reset = true; in.input_valid = true; in.input_data = packet(712, 1);
    in.snapshot_request = true; step(in); // idle reset does not admit new data

    // Real finite output-capacity queues with independently stalled consumers.
    // Fixed xorshift seed: reproducible randomness. Every seventh tick each
    // consumer drains, so stalls are finite; router fairness is not assumed.
    uint32_t rng = 0x6d2b79f5;
    auto random = [&]() -> uint32_t {
        rng ^= rng << 13; rng ^= rng >> 17; rng ^= rng << 5; return rng;
    };
    std::deque<ResponseBits> sinks[4];
    unsigned sink_count[4] = {}, source = 0, consumed = 0, generated_valid = 0;
    const unsigned capacities[4] = {1, 3, 2, 4};
    bool finished = false;
    for (unsigned t = 0; t < 6000; ++t) {
        for (unsigned cu = 0; cu < 4; ++cu) {
            if (!sinks[cu].empty() && (t % 7 == cu || (random() & 3) == 0)) {
                sinks[cu].pop_front(); ++sink_count[cu]; ++consumed;
            }
        }
        in = ResponseRouterInputs();
        in.enable = t % 13 != 0;
        in.snapshot_request = (random() & 3) == 0;
        for (unsigned cu = 0; cu < 4; ++cu)
            in.ready_bus[cu] = sinks[cu].size() < capacities[cu];
        in.input_valid = source < 1200;
        const unsigned dest = source % 17 == 0 ? 128 + source % 128 : (source * 13 + source / 4) % 4;
        in.input_data = packet(1000 + source, dest); // held until handshake
        const auto out = step(in);
        for (unsigned cu = 0; cu < 4; ++cu) {
            if (out.valid_bus[cu] && in.ready_bus[cu]) {
                check(sinks[cu].size() < capacities[cu], "sink never overflows");
                const ResponseBits sink_packet = out.data_bus >> (cu * 128);
                sinks[cu].push_back(sink_packet);
            }
        }
        if (out.input_ready && in.input_valid) {
            if (dest < 4) ++generated_valid;
            ++source;
        }
        if (source == 1200 && pending.empty() && consumed == generated_valid) {
            finished = true; break;
        }
    }
    check(finished, "finite stalls drain every accepted valid response within bound");
    for (unsigned cu = 0; cu < 4; ++cu) check(sink_count[cu] > 100, "random capacity covers every CU");
    in = ResponseRouterInputs(); in.snapshot_request = true; step(in);
    for (unsigned idle = 0; idle < 8; ++idle) {
        in.snapshot_request = false; in.ready_bus = 15; step(in);
    }
    check(total_invalid >= 252, "all invalid CU IDs consumed and fault counted");
    check(total_discarded == 1, "only explicit force reset drops one retained packet");
    if (errors) { std::cerr << "FAIL: " << errors << " router checks\n"; return 1; }
    std::cout << "PASS: modular router " << tick << " logical ticks, accepted=" << total_in
              << " delivered=" << total_out << " invalid=" << total_invalid
              << " forced_discard=" << total_discarded << '\n';
    return 0;
}