#include "multi_core_smoke_top.h"
#include <cstdint>
#include <cstdio>
#include <cstdlib>

using namespace riscv_gpgpu_hls::modular;

static unsigned checks = 0;

static void check(bool v, const char* m) {
    ++checks;
    if (!v) { std::fprintf(stderr, "FAIL %s\n", m); std::exit(1); }
}

struct TopOutputs {
    ap_uint<4> done = 0;
    ap_uint<4> fault = 0;
    bool memory_valid = false;
    RequestBits memory_request = 0;
    bool response_ready = false;
    ap_uint<4> fetch_valid = 0;
    ap_uint<128> fetch_address = 0;
    ap_uint<512> status = 0;
    ap_uint<32> barrier_generation = 0;
    ap_uint<4> barrier_arrivals = 0;
    ap_uint<3> rr_ptr = 0;
};

static TopOutputs invoke_top(const VerifiedMultiCoreInputs& in) {
    TopOutputs out;
    modular_multi_core_tick(
        in.hard_reset,
        in.soft_reset,
        in.launch_valid,
        in.launch_pcs,
        in.launch_masks,
        in.config_valid,
        in.config_lane,
        in.config_register,
        in.config_data,
        in.instruction_valid,
        in.instruction,
        in.instruction_fault,
        in.memory_ready,
        in.response_valid,
        in.response,
        in.barrier_valid,
        in.barrier_id,
        out.done,
        out.fault,
        out.memory_valid,
        out.memory_request,
        out.response_ready,
        out.fetch_valid,
        out.fetch_address,
        out.status,
        out.barrier_generation,
        out.barrier_arrivals,
        out.rr_ptr);
    return out;
}

int main() {
    // 1. DirectVerifiedMultiCoreState composition checks (fast native checks)
    VerifiedMultiCoreState s;
    VerifiedMultiCoreInputs in;
    in.hard_reset = true;
    verifiedMultiCoreTick(s, in);

    in.hard_reset = false;
    in.launch_valid = 15;
    in.launch_masks = 0;
    for (unsigned cu = 0; cu < 4; ++cu) {
        in.launch_masks.range(cu * 4 + 3, cu * 4) = 1;
        in.launch_pcs.range(cu * 32 + 31, cu * 32) = cu * 4;
        in.config_valid[cu] = 1;
        in.config_lane.range(cu * 8 + 7, cu * 8) = 0;
        in.config_register.range(cu * 5 + 4, cu * 5) = 3;
        in.config_data.range(cu * 32 + 31, cu * 32) = 100 + cu;
    }

    VerifiedMultiCoreOutputs o = verifiedMultiCoreTick(s, in);
    check(o.barrier_generation == 0, "initial barrier generation");
    check(s.launch_epoch[0] == 1 && s.launch_epoch[3] == 1, "four CU launch epochs");
    for (unsigned cu = 0; cu < 4; ++cu) check(s.core[cu].running, "all four CUs running");

    in.launch_valid = 0;
    in.config_valid = 0;
    in.instruction_valid = 15;
    for (unsigned cu = 0; cu < 4; ++cu)
        in.instruction.range(cu * 32 + 31, cu * 32) = 0x0000302bu;

    unsigned halted = 0;
    for (unsigned n = 0; n < 20; ++n) {
        o = verifiedMultiCoreTick(s, in);
        for (unsigned cu = 0; cu < 4; ++cu) halted += o.done[cu] ? 1 : 0;
    }
    check(halted >= 4, "four independent CUs can halt");

    VerifiedMultiCoreState memory;
    VerifiedMultiCoreInputs mi;
    mi.hard_reset = true;
    verifiedMultiCoreTick(memory, mi);
    mi.hard_reset = false;
    mi.memory_ready = true;
    for (unsigned cu = 0; cu < 4; ++cu) {
        memory.core[cu].running = true;
        memory.core[cu].waiting_response = false;
        memory.core[cu].mem_stage.valid = true;
        memory.core[cu].mem_stage.memory = true;
        memory.core[cu].mem_stage.store = true;
        memory.core[cu].mem_stage.address[0] = 0x60000000u + cu * 16;
        memory.core[cu].mem_stage.value[0] = 0x1000u + cu;
        memory.core[cu].lane = 0;
        memory.core[cu].transaction = cu;
        memory.core[cu].epoch = cu + 1;
        memory.core[cu].warp = cu;
        memory.core[cu].cu = cu;
    }
    mi.response_valid = true;
    MemoryResponse mr;
    mr.transaction = 2;
    mr.epoch = 3;
    mr.cu = 2;
    mr.warp = 2;
    mr.lane = 0;
    mr.fault = MEMORY_OK;
    mi.response = packResponse(mr);
    VerifiedMultiCoreOutputs mo = verifiedMultiCoreTick(memory, mi);
    check(mo.request_valid, "selected CU memory request valid");
    MemoryRequest mq = unpackRequest(mo.memory_request);
    check(mq.address == 0x60000000u && mq.cu == 0 && mq.lane == 0,
          "first RR request keeps CU0 exact tag");

    mi.response_valid = false;
    mi.memory_ready = false;
    mo = verifiedMultiCoreTick(memory, mi);
    check(mo.router_valid == 4, "response reaches exact CU2 output after retained admission");

    VerifiedMultiCoreInputs reset;
    reset.hard_reset = true;
    verifiedMultiCoreTick(s, reset);
    check(s.cycles == 0 && s.requests == 0 && s.responses == 0, "hard reset clears counters");

    // 2. Synthesizable top-function (modular_multi_core_tick) C/RTL cosim suite:
    // Executes 4 CUs x 4 lanes = 16 parallel threads storing distinct thread-ID words
    // across round-robin arbitrated memory requests and routed responses, plus barriers.
    {
        VerifiedMultiCoreInputs tin;
        tin.hard_reset = true;
        TopOutputs tout = invoke_top(tin);
        check(tout.done == 0 && tout.fault == 0 && !tout.memory_valid &&
              tout.fetch_valid == 0 && tout.barrier_generation == 0 && tout.rr_ptr == 0,
              "top hard reset clears all outputs");

        // Seed gp (x3) for all 4 CUs x 4 lanes with distinct thread ID = cu * 4 + lane
        for (unsigned lane = 0; lane < 4; ++lane) {
            VerifiedMultiCoreInputs cfg;
            cfg.config_valid = 15;
            for (unsigned cu = 0; cu < 4; ++cu) {
                cfg.config_lane.range(cu * 8 + 7, cu * 8) = lane;
                cfg.config_register.range(cu * 5 + 4, cu * 5) = 3; // x3 (gp)
                cfg.config_data.range(cu * 32 + 31, cu * 32) = cu * 4 + lane;
            }
            tout = invoke_top(cfg);
            check(tout.done == 0 && tout.fault == 0, "stopped lane seeding succeeds across 4 CUs");
        }

        // Program for all 4 CUs (16 threads total):
        //   0x00: LUI  x1, 0x60000      (0x600000b7) -> x1 = 0x60000000
        //   0x04: SLLI x2, x3, 2        (0x00219113) -> x2 = tid * 4
        //   0x08: ADD  x1, x1, x2       (0x002080b3) -> x1 = 0x60000000 + tid * 4
        //   0x0c: ADDI x4, x3, 0x500    (0x50018213) -> x4 = 0x500 + tid
        //   0x10: SW   x4, 0(x1)        (0x0040a023) -> mem[0x60000000 + tid * 4] = 0x500 + tid
        //   0x14: HALT                  (0x0000302b)
        const uint32_t prog[6] = {
            0x600000b7u,
            0x00219113u,
            0x002080b3u,
            0x50018213u,
            0x0040a023u,
            0x0000302bu
        };

        // Launch all 4 CUs simultaneously at PC=0 with active_mask=0xF (all 4 lanes)
        VerifiedMultiCoreInputs launch;
        launch.launch_valid = 15;
        for (unsigned cu = 0; cu < 4; ++cu) {
            launch.launch_pcs.range(cu * 32 + 31, cu * 32) = 0;
            launch.launch_masks.range(cu * 4 + 3, cu * 4) = 15;
        }
        tout = invoke_top(launch);
        for (unsigned cu = 0; cu < 4; ++cu) {
            check(tout.status[cu * 128 + 0] == 1, "CU running after simultaneous launch");
        }

        uint32_t mem_words[16] = {};
        bool pending_rsp = false;
        MemoryRequest inflight_req;
        unsigned store_Dynamic_count = 0;
        unsigned cu_stores[4] = {};

        for (unsigned step = 0; step < 250 && tout.done != 15; ++step) {
            VerifiedMultiCoreInputs step_in;
            for (unsigned cu = 0; cu < 4; ++cu) {
                if (tout.fetch_valid[cu]) {
                    uint32_t pc = tout.fetch_address.range(cu * 32 + 31, cu * 32).to_uint();
                    check((pc & 3u) == 0 && (pc / 4) < 6, "aligned valid fetch PC");
                    step_in.instruction_valid[cu] = 1;
                    step_in.instruction.range(cu * 32 + 31, cu * 32) = prog[pc / 4];
                }
            }
            step_in.memory_ready = !pending_rsp;
            if (pending_rsp) {
                MemoryResponse rsp = responseFor(inflight_req);
                rsp.data = 0;
                step_in.response_valid = true;
                step_in.response = packResponse(rsp);
            }

            TopOutputs next_out = invoke_top(step_in);
            check(next_out.fault == 0, "no CU fault during 16-thread parallel run");

            if (pending_rsp && next_out.response_ready) {
                pending_rsp = false;
            }
            if (next_out.memory_valid && step_in.memory_ready) {
                inflight_req = unpackRequest(next_out.memory_request);
                unsigned cu = inflight_req.cu.to_uint();
                unsigned lane = inflight_req.lane.to_uint();
                unsigned tid = cu * 4 + lane;
                check(cu < 4 && lane < 4 && inflight_req.write, "valid 4-CU store request");
                check(inflight_req.address == 0x60000000u + tid * 4, "thread-distinct store address");
                check(inflight_req.data == 0x500u + tid, "thread-distinct store payload");
                check(inflight_req.epoch == 1 && inflight_req.warp == cu, "epoch and warp tags preserved");
                mem_words[tid] = inflight_req.data.to_uint();
                ++cu_stores[cu];
                ++store_Dynamic_count;
                pending_rsp = true;
            }
            tout = next_out;
        }

        check(tout.done == 15 && tout.fault == 0, "all 4 CUs halted cleanly");
        check(store_Dynamic_count == 16, "all 16 threads across 4 CUs completed stores");
        for (unsigned cu = 0; cu < 4; ++cu) {
            check(cu_stores[cu] == 4, "each CU executed exactly 4 lane stores");
            uint64_t retired = tout.status.range(cu * 128 + 127, cu * 128 + 64).to_uint64();
            check(retired == 6, "each CU retired all 6 instructions");
        }
        for (unsigned tid = 0; tid < 16; ++tid) {
            check(mem_words[tid] == 0x500u + tid, "final memory matches all 16 parallel threads");
        }

        // Verify multi-CU barrier arrival and generation advancement via top
        VerifiedMultiCoreInputs bar1;
        bar1.barrier_valid = 0x3; // CU0 and CU1 arrive at generation 0
        tout = invoke_top(bar1);
        check(tout.barrier_generation == 0 && tout.barrier_arrivals == 0x3,
              "partial barrier arrivals recorded without early release");

        VerifiedMultiCoreInputs bar2;
        bar2.barrier_valid = 0xC; // CU2 and CU3 arrive at generation 0
        tout = invoke_top(bar2);
        check(tout.barrier_generation == 1 && tout.barrier_arrivals == 0,
              "barrier generation advances when all 4 active CUs arrive");

        // Verify per-CU soft reset and hard reset via top
        VerifiedMultiCoreInputs srst;
        srst.soft_reset = 15;
        tout = invoke_top(srst);
        check(tout.done == 0 && tout.fault == 0, "soft reset clears halted state on all 4 CUs");

        VerifiedMultiCoreInputs hrst;
        hrst.hard_reset = true;
        tout = invoke_top(hrst);
        check(tout.barrier_generation == 0 && tout.rr_ptr == 0 && tout.done == 0,
              "final hard reset restores initial state");
    }

    std::printf("PASS multi-core native & HLS top composition (%u checks): 4 CUs x 4 lanes = 16 parallel threads, RR arbitration, router, barriers, reset\n", checks);
    return 0;
}
