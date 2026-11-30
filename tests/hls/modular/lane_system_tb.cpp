// Real singleCoreSystemTick/core, behavioral finite ROM + delayed memory peer.
// NOT RTL/AXI, physical DDR, or lane-distinct proof. No register seeding.
#include "../../../driver/src/modular_board_lane.h"
#include "modular/single_core_system.h"
#include <array>
#include <cstdio>
#include <cstdlib>

namespace hw = riscv_gpgpu_hls::modular;
namespace lane = modular_lane;
namespace {
unsigned checks = 0, total_requests = 0, total_ticks = 0;
void check(bool v, const char* why) {
    ++checks; if (!v) { std::fprintf(stderr,"FAIL lane SYSTEM: %s\n",why); std::abort(); }
}
class Peer {
    hw::SingleCoreSystemState state;
    hw::SingleCoreSystemOutputs out;
    bool fetch_pending = false, memory_pending = false;
    unsigned fetch_word = 0, delay = 0, accepted = 0, completed = 0, fetches = 0;
    unsigned run = 0, mask = 0, epoch = 0;
    hw::RequestBits saved = 0;
    unsigned response_data = 0;
    std::array<unsigned,14> memory {};
    std::array<unsigned,12> lanes {};
    unsigned population = 0;
public:
    Peer() {
        hw::SingleCoreSystemInputs in; in.hard_reset = true;
        out = hw::singleCoreSystemTick(state,in);
        for (unsigned l = 0; l < 4; ++l) for (unsigned r = 0; r < 32; ++r)
            check(state.core.registers[l][r] == 0,"all GPRs zero, NO lane-ID initialization");
    }
    void tick(bool valid = false, bool write = false, unsigned address = 0, unsigned data = 0) {
        check(++total_ticks < 50000,"finite watchdog");
        hw::SingleCoreSystemInputs in;
        in.csr_valid = valid; in.csr_write = write; in.csr_address = address;
        in.csr_data = data; in.csr_strobes = 15;
        const bool delivering_fetch = fetch_pending;
        const bool responding = memory_pending && !delay;
        in.instruction_valid = delivering_fetch; in.instruction = fetch_word;
        in.memory_ready = !memory_pending; in.response_valid = responding;
        // Construct slices from saved accepted request, not current core output.
        hw::ResponseBits response = 0;
        response.range(31,0) = response_data;
        response.range(47,32) = saved.range(79,64);
        response.range(63,48) = saved.range(95,80);
        response.range(71,64) = saved.range(103,96);
        response.range(87,72) = saved.range(119,104);
        response.range(95,88) = saved.range(127,120);
        in.response = response;
        out = hw::singleCoreSystemTick(state,in);
        check(bool(out.csr_response[34]) == valid,"CSR response validity");
        if (valid) check(out.csr_response.range(33,32) == 0,"CSR operation accepted");
        if (delivering_fetch) fetch_pending = false;
        if (out.fetch_valid && !delivering_fetch) {
            unsigned pc = out.fetch_address.to_uint();
            check(fetches < lane::program.size() && pc == fetches*4,"exact bounded vector fetch");
            fetch_word = lane::program[fetches++]; fetch_pending = true;
        }
        if (memory_pending && delay) --delay;
        if (responding && out.response_ready) { memory_pending = false; ++completed; }
        if (out.memory_valid && in.memory_ready) accept(out.memory_request);
        check(accepted >= completed && accepted - completed <= 1,"one outstanding, response conservation");
    }
    unsigned csr(unsigned address, bool write = false, unsigned data = 0) {
        tick(true,write,address,data); return out.csr_response.range(31,0).to_uint();
    }
    void command(unsigned seq, unsigned op) {
        csr(0x14,true,(seq<<16)|op);
        check(csr(0x18) == seq<<16,"exact successful sequence ACK");
    }
    void launch(unsigned n) {
        check(!state.core.running && !memory_pending && !fetch_pending,"drained boundary");
        run = n; mask = lane::masks[n]; epoch = n+1;
        command(6+3*n,5);
        check(csr(0xc) == 0 && csr(0x20) == 0 && csr(0x38) == 0,"clean soft reset");
        check(state.core.retired == 0,"retired reset");
        for (unsigned l = 0; l < 4; ++l) for (unsigned r = 0; r < 32; ++r)
            check(state.core.registers[l][r] == 0,"no lane configuration/seed introduced");
        population = 0;
        for (unsigned l = 0; l < 4; ++l) if (mask & (1u<<l)) lanes[population++] = l;
        accepted = completed = fetches = 0;
        for (unsigned i = 0; i < 14; ++i) memory[i] = i < 2 ? 0x1123 : lane::poison(n,i);
        csr(0x24,true,0); csr(0x28,true,0); csr(0x2c,true,mask); csr(0x10,true,1);
        csr(0x20,true,15); command(7+3*n,1);
        unsigned ticks = 0;
        while (state.core.running && ++ticks < 10000) tick();
        check(ticks < 10000 && state.core.halted && state.core.fault == hw::CORE_OK,"clean bounded HALT");
        check(!fetch_pending && !memory_pending,"no pending peers at completion");
        check(csr(0xc) == 6 && csr(0x20) == 1,"exact terminal before snapshot");
        check(accepted == 3*population && completed == accepted,"SW/LW/SW for EACH active lane only");
        check(fetches == 8 && state.core.retired == 8,"eight warp instructions retired, not lane count");
        check(state.core.requests == accepted && state.core.responses == accepted &&
              state.core.bad_responses == 0,"core packet counters");
        for (unsigned i = 0; i < 14; ++i) check(memory[i] == lane::expected(n,i),"old words, results, untouched slots and guards");
        for (unsigned l = 0; l < 4; ++l) {
            bool active = mask & (1u<<l);
            check(state.core.registers[l][12] == (active ? 0x322u : 0u),"LW roundtrip plus ADDI, inactive GPR unchanged");
        }
        command(8+3*n,6);
        check(csr(0x38) == 8+3*n && csr(0x30) == 8 && csr(0x34) == 0 &&
              csr(0x38) == 8+3*n && csr(0x20) == 9,"coherent snapshot exact retired and pending");
        std::printf("PASS lane SYSTEM mask=%u requests=%u retired=8 snapshot=%u shared-address-only\n",mask,accepted,8+3*n);
    }
private:
    void accept(const hw::RequestBits& p) {
        check(!memory_pending && accepted < 3*population,"bounded request scoreboard");
        const unsigned group = accepted/population, index = accepted%population;
        const unsigned lane_id = lanes[index];
        const unsigned address = group == 2 ? 0x60000140 : 0x60000100;
        const bool store = group != 1;
        const unsigned value = group == 0 ? 0x321 : group == 2 ? 0x322 : 0;
        check(p.range(31,0) == address && p.range(63,32) == value && bool(p[128]) == store &&
              p.range(132,129) == 15 && p.range(134,133) == 2 && p.range(159,135) == 0,
              "exact SW/LW raw packet address/data/size/strobes/reserved");
        check(p.range(79,64) == accepted && p.range(95,80) == epoch &&
              p.range(103,96) == 0 && p.range(119,104) == 0 && p.range(127,120) == lane_id,
              "transaction/epoch/CU/warp/exact active lane order, no inactive requests");
        check(mask & (1u<<lane_id),"request lane is active");
        const unsigned slot = group == 2 ? 10 : 6;
        if (store) memory[slot] = value;
        response_data = store ? 0 : memory[slot];
        if (!store) check(response_data == 0x321,"LW sees preceding SW");
        saved = p; memory_pending = true; delay = 1 + ((accepted + run) % 7);
        ++accepted; ++total_requests;
    }
};
}
int main() {
    Peer p; for (unsigned n = 0; n < lane::masks.size(); ++n) p.launch(n);
    std::printf("PASS lane SYSTEM 7 masks, %u checks, %u tagged requests, %u ticks; no lane-ID intrinsic\n",
                checks,total_requests,total_ticks);
}