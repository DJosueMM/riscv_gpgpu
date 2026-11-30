#include "lsu_smoke_top.h"
#include "modular/lsu.h" // Types only; never call lsuTick as a test oracle.
#include <cstdint>
#include <iostream>
using namespace riscv_gpgpu_hls::modular;

int main() {
    int tick = 0, errors = 0;
    bool busy = false, outstanding = false, completion_pending = false, tag_fault = false;
    RequestBits active_command = 0;
    ResponseBits expected_completion = 0;
    uint64_t cycles = 0, commands = 0, requests = 0, responses = 0;
    uint64_t completions = 0, wait_cycles = 0, bad_responses = 0;
    unsigned first_fault = 0;
    ap_uint<512> shadow = 0;
    ap_uint<16> shadow_sequence = 0;
    auto check = [&](bool ok, const char* reason) {
        if (!ok) { std::cerr << "FAIL LSU tick=" << tick << " " << reason << '\n'; ++errors; }
    };

    auto step = [&](LsuInputs in) {
        ++tick;
        in.snapshot_sequence = tick * 17;
        LsuOutputs out;
        modular_lsu_tick(in.soft_reset, in.enable, in.command_valid, in.command,
            in.memory_ready, in.response_valid, in.response, in.completion_ready,
            in.snapshot_request, in.snapshot_sequence, out.command_ready,
            out.memory_valid, out.memory_request, out.response_ready,
            out.completion_valid, out.completion, out.reset_ack, out.reset_rejected,
            out.snapshot_ack, out.snapshot_sequence, out.snapshot, out.status);
        check(out.reset_ack == (in.soft_reset && !busy), "reset only acknowledges idle");
        check(out.reset_rejected == (in.soft_reset && busy), "busy reset rejected");
        if (out.reset_ack) {
            check(!out.command_ready && !out.memory_valid && !out.response_ready &&
                  !out.completion_valid, "reset suppresses all transfers");
            busy = outstanding = completion_pending = tag_fault = false;
            cycles = commands = requests = responses = completions = wait_cycles = bad_responses = 0;
            first_fault = 0;
            shadow = 0; shadow_sequence = 0;
        }
        const unsigned phase = !busy ? 0 : (completion_pending ? 3 : (outstanding ? 2 : 1));
        check(out.status.range(7, 0) == phase, "explicit FSM state");
        check(bool(out.status[8]) == outstanding, "pending request visible");
        check(out.status.range(15, 12) == first_fault, "first fault remains sticky");
        check(out.snapshot_ack == in.snapshot_request, "snapshot independent acknowledgement");
        if (in.snapshot_request) {
            ap_uint<512> expected = 0;
            expected.range(63, 0) = cycles; expected.range(127, 64) = commands;
            expected.range(191, 128) = requests; expected.range(255, 192) = responses;
            expected.range(319, 256) = completions; expected.range(383, 320) = wait_cycles;
            expected.range(447, 384) = bad_responses; expected.range(511, 448) = out.status;
            shadow = expected; shadow_sequence = in.snapshot_sequence;
        }
        check(out.snapshot == shadow, "coherent pre-tick snapshot / retained shadow");
        check(out.snapshot_sequence == shadow_sequence, "snapshot sequence");
        if (!out.reset_ack) {
            check(out.command_ready == (!busy && in.enable), "command admission");
            check(out.memory_valid == (busy && !outstanding && !completion_pending), "request valid");
            check(out.response_ready == outstanding, "response only accepted while outstanding");
            check(out.completion_valid == completion_pending, "completion only after response/local fault");
            if (out.memory_valid) check(out.memory_request == active_command, "request retained while stalled");
            if (out.completion_valid) check(out.completion == expected_completion, "completion data/tags/fault retained");
            ++cycles;
            if (outstanding) ++wait_cycles;
            if (out.completion_valid && in.completion_ready) {
                check(busy && !outstanding, "retire exactly once after memory completion");
                ++completions; busy = completion_pending = false;
            }
            if (out.command_ready && in.command_valid) {
                check(!busy, "one command in flight");
                active_command = in.command;
                busy = true; tag_fault = false; ++commands;
                const MemoryRequest p = unpackRequest(in.command);
                MemoryResponse result = responseFor(p);
                if (in.command.range(159, 135) != 0 || p.size_log2 != 2 || p.byte_enable != 15)
                    result.fault = MEMORY_UNSUPPORTED;
                else if (p.address.range(1, 0) != 0) result.fault = MEMORY_ALIGNMENT_ERROR;
                if (result.fault != MEMORY_OK) {
                    completion_pending = true; expected_completion = packResponse(result);
                    if (!first_fault) first_fault = result.fault.to_uint();
                }
            }
            if (out.memory_valid && in.memory_ready) {
                check(!outstanding, "at most one external request");
                outstanding = true; ++requests;
            }
            if (out.response_ready && in.response_valid) {
                // Explicit wire-slice identity comparison, independent of matches().
                const bool correct =
                    in.response.range(47, 32) == active_command.range(79, 64) &&
                    in.response.range(63, 48) == active_command.range(95, 80) &&
                    in.response.range(71, 64) == active_command.range(103, 96) &&
                    in.response.range(87, 72) == active_command.range(119, 104) &&
                    in.response.range(95, 88) == active_command.range(127, 120);
                if (!correct) {
                    ++bad_responses; tag_fault = true;
                    if (!first_fault) first_fault = MEMORY_PROTOCOL_ERROR;
                } else {
                    ++responses; outstanding = false; completion_pending = true;
                    MemoryResponse result = responseFor(unpackRequest(active_command));
                    const auto received = unpackResponse(in.response);
                    result.fault = tag_fault || in.response.range(127, 100) != 0 ||
                                   received.fault > MEMORY_BUS_ERROR
                                   ? ap_uint<4>(MEMORY_PROTOCOL_ERROR) : received.fault;
                    if (!active_command[128] && result.fault == MEMORY_OK) result.data = received.data;
                    expected_completion = packResponse(result);
                    if (!first_fault && result.fault != MEMORY_OK) first_fault = result.fault.to_uint();
                }
            }
        }
        return out;
    };

    // Fixed packed bit positions and zero reserved fields, not struct layout.
    MemoryRequest packet;
    packet.address = 0x10203040; packet.data = 0xa5b6c7d8;
    packet.transaction = 0x1234; packet.epoch = 0x5678;
    packet.cu = 0x9a; packet.warp = 0xbcde; packet.lane = 0xf0; packet.write = true;
    RequestBits packed = packRequest(packet);
    check(packed.range(31, 0) == 0x10203040 && packed.range(63, 32) == 0xa5b6c7d8 &&
          packed.range(79, 64) == 0x1234 && packed.range(95, 80) == 0x5678 &&
          packed.range(103, 96) == 0x9a && packed.range(119, 104) == 0xbcde &&
          packed.range(127, 120) == 0xf0 && packed[128] &&
          packed.range(132, 129) == 15 && packed.range(134, 133) == 2 &&
          packed.range(159, 135) == 0, "request wire layout");
    check(packRequest(unpackRequest(packed)) == packed, "request round trip");
    MemoryResponse response_packet = responseFor(packet);
    response_packet.data = 0x87654321; response_packet.fault = MEMORY_BUS_ERROR;
    const auto response_bits = packResponse(response_packet);
    check(response_bits.range(31, 0) == 0x87654321 && response_bits.range(47, 32) == 0x1234 &&
          response_bits.range(63, 48) == 0x5678 && response_bits.range(71, 64) == 0x9a &&
          response_bits.range(87, 72) == 0xbcde && response_bits.range(95, 88) == 0xf0 &&
          response_bits.range(99, 96) == 1 && response_bits.range(127, 100) == 0,
          "response wire layout");
    check(packResponse(unpackResponse(response_bits)) == response_bits, "response round trip");
    LsuInputs reset;
    reset.soft_reset = true; reset.snapshot_request = true;
    step(reset);

    auto run = [&](MemoryRequest p, bool wrong_tags, unsigned bus_fault,
                   bool reserved_request, bool reserved_response) {
        LsuInputs in;
        in.command_valid = true; in.command = packRequest(p);
        if (reserved_request) in.command[159] = 1;
        step(in);
        const bool local_fault = reserved_request || p.size_log2 != 2 ||
                                 p.byte_enable != 15 || p.address.range(1, 0) != 0;
        if (!local_fault) {
            for (int i = 0; i < 12; ++i) {
                in = LsuInputs(); in.enable = false; in.command_valid = true;
                in.command = 0; in.snapshot_request = (i % 3) == 0;
                in.soft_reset = i == 4; step(in);
            }
            in = LsuInputs(); in.memory_ready = true; step(in);
            for (int i = 0; i < 48; ++i) {
                in = LsuInputs(); in.enable = false;
                in.snapshot_request = (i % 3) == 0;
                in.soft_reset = i == 17; step(in);
            }
            if (wrong_tags) {
                for (int field = 0; field < 5; ++field) {
                    auto bad = responseFor(p);
                    if (field == 0) bad.transaction ^= 1;
                    if (field == 1) bad.epoch ^= 1;
                    if (field == 2) bad.cu ^= 1;
                    if (field == 3) bad.warp ^= 1;
                    if (field == 4) bad.lane ^= 1;
                    in = LsuInputs(); in.response_valid = true;
                    in.response = packResponse(bad); in.snapshot_request = true;
                    step(in);
                }
            }
            auto good = responseFor(p);
            good.data = 0xcafebabe; good.fault = bus_fault;
            in = LsuInputs(); in.response_valid = true; in.response = packResponse(good);
            if (reserved_response) in.response[127] = 1;
            step(in);
        }
        for (int i = 0; i < 8; ++i) {
            in = LsuInputs(); in.enable = false; in.snapshot_request = (i % 3) == 0;
            in.soft_reset = i == 4; step(in);
        }
        in = LsuInputs(); in.completion_ready = true; step(in);
        // Duplicate/unsolicited response cannot complete a second instruction.
        in = LsuInputs(); in.response_valid = true; in.response = packResponse(responseFor(p));
        in.snapshot_request = true; step(in);
    };

    packet.address = 0x10000; packet.cu = 2; packet.warp = 7; packet.lane = 3;
    packet.write = true; run(packet, false, MEMORY_OK, false, false); // SW needs ACK
    packet.write = false; ++packet.transaction;
    run(packet, false, MEMORY_OK, false, false); // LW data
    ++packet.transaction; run(packet, true, MEMORY_OK, false, false); // all tag fields
    ++packet.transaction; run(packet, false, MEMORY_BUS_ERROR, false, false);
    ++packet.transaction; run(packet, false, MEMORY_OK, false, true); // malformed response
    ++packet.transaction; run(packet, false, MEMORY_UNSUPPORTED, false, false); // illegal response status
    packet.address += 2; run(packet, false, MEMORY_OK, false, false); // alignment
    packet.address -= 2; packet.size_log2 = 1;
    run(packet, false, MEMORY_OK, false, false);
    packet.size_log2 = 2; packet.byte_enable = 7;
    run(packet, false, MEMORY_OK, false, false);
    packet.byte_enable = 15; run(packet, false, MEMORY_OK, true, false);
    step(reset); // safe reset after drained faulted epochs clears first-fault record
    ++packet.transaction; run(packet, false, MEMORY_OK, false, false);
    LsuInputs idle; idle.enable = false; idle.snapshot_request = true; step(idle);
    check(!busy && !outstanding && !completion_pending, "all work drained within budget");
    check(tick < 1000, "bounded test budget");
    if (errors) return 1;
    std::cout << "PASS: modular LSU smoke: " << tick
              << " ticks, tags/LW/SW/stalls/snapshots/safe reset/faults\n";
    return 0;
}