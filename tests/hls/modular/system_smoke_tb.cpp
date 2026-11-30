#include "system_smoke_top.h"
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <initializer_list>
using namespace riscv_gpgpu_hls::modular;
namespace {
unsigned checks = 0, ticks = 0;
void check(bool value, const char* why) {
    ++checks;
    if (!value) {
        std::fprintf(stderr, "FAIL tick %u: %s\n", ticks, why);
        std::exit(1);
    }
}
constexpr uint32_t PC = 0x40, ADDRESS = 0x1000, SENTINEL = 0x1123;
// LUI x1,1; ADDI x2,x1,0x123; SW x2,0(x1); HALT.
// A raw four-word program, no toolchain/reference executor dependency.
const uint32_t program[] = {0x000010b7, 0x12308113, 0x0020a023, 0x0000302b};
struct Harness {
    bool fetch = false, request = false, response_ready = false, irq = false;
    ap_uint<32> fetch_address = 0;
    RequestBits packet = 0;
    ap_uint<35> csr_response = 0;
    ap_uint<4> pending_irq = 0;
    ap_uint<128> status = 0;
    bool pending = false, held = false, inject_bus_fault = false;
    bool inject_stale = false, stale_sent = false, illegal = false, fetch_fault = false;
    MemoryRequest accepted_request;
    RequestBits held_packet = 0;
    unsigned request_stalls = 0, response_stalls = 0, due = 0;
    unsigned accepted = 0, completed = 0, writes = 0, epoch = 0, sequence = 0;
    uint32_t memory = 0xdeadbeef;
    // All model storage and searches are independently bounded: one word,
    // one outstanding request, a fixed ROM, no map or wait-until loops.
    void tick(bool valid = false, bool write = false, unsigned address = 0,
              uint32_t data = 0, unsigned strobes = 15, bool reset = false) {
        bool instruction_valid = false, instruction_error = false;
        uint32_t instruction = 0;
        // Feed only the exact old fetch address. On newly asserted fetch the
        // next invocation supplies it; repeated word/address is harmless.
        if (fetch && ticks % 3 != 0) {
            instruction_valid = true;
            const unsigned a = fetch_address.to_uint();
            instruction_error = fetch_fault || a < PC || a >= PC + sizeof(program) || (a & 3);
            if (!instruction_error) instruction = illegal ? 0xffffffffu : program[(a - PC) / 4];
        }
        const bool ready = request_stalls >= 20;
        const bool rv = pending && ticks >= due;
        MemoryResponse response = responseFor(accepted_request);
        response.data = memory;
        if (inject_bus_fault) response.fault = MEMORY_BUS_ERROR;
        const bool sending_stale = rv && inject_stale && !stale_sent;
        if (sending_stale) response.epoch = epoch - 1;
        modular_system_tick(reset, valid, write, address, data, strobes,
            instruction_valid, instruction, instruction_error, ready, rv,
            packResponse(response), csr_response, fetch, fetch_address, request,
            packet, response_ready, irq, pending_irq, status);
        ++ticks;
        if (reset) {
            check(!csr_response && !request && !fetch && !irq && status == 0,
                  "hard reset dominates transaction and clears outputs");
            held = pending = false;
            return;
        }
        check(bool(csr_response[34]) == valid, "CSR response valid matches transaction");
        check(!(request && response_ready), "issue and wait exclusive");
        const unsigned stages = status.range(10, 6).to_uint();
        check((stages & (stages - 1)) == 0, "single occupied pipeline stage");
        if (held) check(request && packet == held_packet, "request stable under 20-tick backpressure");
        held = request && !ready;
        held_packet = packet;
        if (request && !ready) ++request_stalls;
        if (request && ready) {
            check(!pending, "model accepts only one outstanding request");
            accepted_request = unpackRequest(packet);
            check(packet.range(159, 135) == 0 && accepted_request.write &&
                  accepted_request.address == ADDRESS && accepted_request.data == SENTINEL &&
                  accepted_request.byte_enable == 15 && accepted_request.size_log2 == 2,
                  "exact sentinel store and typed wire format");
            check(accepted_request.epoch == epoch && accepted_request.transaction == accepted &&
                  accepted_request.lane == accepted && accepted_request.cu == 0 &&
                  accepted_request.warp == 0, "epoch, transaction and four sequential lanes");
            ++accepted; pending = true; due = ticks + 20;
        }
        if (pending && !rv) ++response_stalls;
        if (rv && response_ready) {
            if (sending_stale) {
                stale_sent = true; due = ticks + 3;
                check(status[0] && status[11], "stale epoch does not complete new request");
            } else {
                if (!inject_bus_fault && !inject_stale) {
                    memory = accepted_request.data.to_uint(); ++writes;
                }
                pending = false; ++completed;
            }
        }
    }
    unsigned error() const { return csr_response.range(33, 32).to_uint(); }
    uint32_t read(unsigned address) {
        tick(true, false, address);
        check(error() == MODULAR_CSR_OK, "CSR read succeeds");
        return csr_response.range(31, 0).to_uint();
    }
    void write(unsigned address, uint32_t data, unsigned expected = MODULAR_CSR_OK,
               unsigned strobes = 15) {
        tick(true, true, address, data, strobes);
        check(error() == expected, "CSR write result");
    }
    void command(unsigned opcode, unsigned expected = MODULAR_CSR_OK) {
        const unsigned seq = ++sequence;
        write(MODULAR_CSR_COMMAND, (seq << 16) | opcode, expected);
        check(read(MODULAR_CSR_ACK) == ((seq << 16) | expected), "fresh sequence ACK exact");
    }
    void prepare() {
        command(MODULAR_CSR_CMD_SOFTRESET);
        check(!status[0] && !status[1] && status.range(127, 64) == 0,
              "soft reset reaches actual core inputs and clears counters/halt");
        check(read(MODULAR_CSR_ENABLE) == 0 && read(MODULAR_CSR_PC_LO) == 0 &&
              read(MODULAR_CSR_WORK) == 0 && read(MODULAR_CSR_IRQ_PENDING) == 0 &&
              read(MODULAR_CSR_SNAP_SEQ) == 0, "soft reset clears CSR state");
        write(MODULAR_CSR_ENABLE, 1);
        write(MODULAR_CSR_PC_LO, PC);
        write(MODULAR_CSR_PC_HI, 0);
        write(MODULAR_CSR_WORK, 15);
        write(MODULAR_CSR_IRQ_MASK, 15);
        accepted = completed = writes = request_stalls = response_stalls = 0;
        memory = 0xdeadbeef; stale_sent = false;
    }
    void launch() {
        ++epoch;
        command(MODULAR_CSR_CMD_START);
        check(status[0] && !status[1], "accepted START is not lost; busy already committed");
        check((read(MODULAR_CSR_STATUS) & 7) == 5, "CSR reports actual running enabled core");
    }
    void wait_for_response() {
        for (unsigned n = 0; n < 300; ++n) {
            if (pending) return;
            tick();
        }
        check(false, "bounded arrival at memory WAIT");
    }
    void finish(unsigned fault = CORE_OK) {
        bool stopped = false;
        for (unsigned n = 0; n < 600; ++n) {
            tick();
            if (!status[0]) { stopped = true; break; }
        }
        check(stopped && status.range(5, 2) == fault, "bounded expected terminal result");
        check(bool(status[1]) == (fault == CORE_OK), "HALT and fault remain distinct");
        check(!pending && accepted == completed, "all accepted transactions drained");
        const unsigned event = fault == CORE_OK ? MODULAR_CSR_IRQ_DONE : MODULAR_CSR_IRQ_FAULT;
        check(irq && (pending_irq.to_uint() & event), "terminal event visible immediately");
        check(!(pending_irq.to_uint() & (fault == CORE_OK ? MODULAR_CSR_IRQ_FAULT : MODULAR_CSR_IRQ_DONE)),
              "no opposite terminal IRQ");
        write(MODULAR_CSR_IRQ_PENDING, 15);
        for (unsigned n = 0; n < 8; ++n) tick();
        check(!irq && pending_irq == 0, "terminal IRQ fires once, not each idle tick");
        check((read(MODULAR_CSR_STATUS) & 7) == (fault == CORE_OK ? 6u : 4u),
              "CSR terminal busy/halted authoritative");
    }
};
void normal_runs(Harness& h) {
    for (unsigned run = 0; run < 2; ++run) {
        h.prepare(); h.launch();
        h.wait_for_response();
        check(h.request_stalls == 20 && h.status[11], "20 request stalls followed by WAIT");
        const uint64_t retired = h.status.range(127, 64).to_uint64();
        check(retired == 2, "only LUI/ADDI retired before store response");
        h.command(MODULAR_CSR_CMD_SNAPSHOT);
        check(h.read(MODULAR_CSR_SNAP_LO) == 2 && h.read(MODULAR_CSR_SNAP_HI) == 0 &&
              h.read(MODULAR_CSR_SNAP_SEQ) == h.sequence, "retired64 snapshot CSR during WAIT");
        check(h.pending && h.status[11] && h.irq &&
              (h.pending_irq.to_uint() & MODULAR_CSR_IRQ_SNAPSHOT), "snapshot serviced without memory progress");
        h.write(MODULAR_CSR_IRQ_PENDING, MODULAR_CSR_IRQ_SNAPSHOT);
        h.command(MODULAR_CSR_CMD_HALT, MODULAR_CSR_ERR_REJECTED);
        h.command(MODULAR_CSR_CMD_SOFTRESET, MODULAR_CSR_ERR_REJECTED);
        h.command(MODULAR_CSR_CMD_START, MODULAR_CSR_ERR_REJECTED);
        h.write(MODULAR_CSR_PC_LO, PC + 4, MODULAR_CSR_ERR_REJECTED);
        h.write(MODULAR_CSR_WORK, 1, MODULAR_CSR_ERR_REJECTED);
        h.finish();
        check(h.memory == SENTINEL && h.writes == 4 && h.accepted == 4 &&
              h.response_stalls >= 80 && h.status.range(127, 64) == 4,
              "four lanes exact sentinel and retirement after delayed ACKs");
        check(h.read(MODULAR_CSR_SNAP_LO) == 2, "snapshot stable across execution");
        h.command(MODULAR_CSR_CMD_SNAPSHOT);
        check(h.read(MODULAR_CSR_SNAP_LO) == 4 && h.read(MODULAR_CSR_SNAP_HI) == 0,
              "completed snapshot includes HALT");
        h.command(MODULAR_CSR_CMD_START, MODULAR_CSR_ERR_REJECTED);
        h.command(MODULAR_CSR_CMD_RESUME, MODULAR_CSR_ERR_REJECTED);
        h.command(MODULAR_CSR_CMD_STEP, MODULAR_CSR_ERR_REJECTED);
        check(!h.status[0] && h.status[1], "unsupported commands never resume or ACK no-op");
        std::printf("PASS sentinel launch epoch=%u stores=%u retired=4\n", h.epoch, h.writes);
    }
}
void bad_commands(Harness& h) {
    h.prepare();
    h.write(MODULAR_CSR_ENABLE, 0);
    h.command(MODULAR_CSR_CMD_START, MODULAR_CSR_ERR_REJECTED);
    h.write(MODULAR_CSR_ENABLE, 1);
    h.write(MODULAR_CSR_PC_HI, 1);
    h.command(MODULAR_CSR_CMD_START, MODULAR_CSR_ERR_REJECTED);
    check(h.read(MODULAR_CSR_PC_HI) == 1 && !h.status[0], "high pointer rejected, never truncated");
    h.write(MODULAR_CSR_PC_HI, 0);
    h.write(MODULAR_CSR_PC_LO, PC + 2);
    h.command(MODULAR_CSR_CMD_START, MODULAR_CSR_ERR_REJECTED);
    h.write(MODULAR_CSR_PC_LO, PC);
    for (unsigned mask : {0u, 16u, 0x8000000fu}) {
        h.write(MODULAR_CSR_WORK, mask);
        h.command(MODULAR_CSR_CMD_START, MODULAR_CSR_ERR_REJECTED);
        check(!h.status[0], "invalid lane mask cannot launch");
    }
    h.write(MODULAR_CSR_WORK, 15);
    h.command(0x77, MODULAR_CSR_ERR_REJECTED);
    h.command(MODULAR_CSR_CMD_HALT, MODULAR_CSR_ERR_REJECTED);
    h.command(MODULAR_CSR_CMD_RESUME, MODULAR_CSR_ERR_REJECTED);
    h.command(MODULAR_CSR_CMD_STEP, MODULAR_CSR_ERR_REJECTED);
    const uint32_t ack = h.read(MODULAR_CSR_ACK);
    h.write(MODULAR_CSR_COMMAND, (h.sequence << 16) | MODULAR_CSR_CMD_START,
            MODULAR_CSR_ERR_REJECTED);
    h.write(MODULAR_CSR_COMMAND, MODULAR_CSR_CMD_START, MODULAR_CSR_ERR_REJECTED);
    h.write(MODULAR_CSR_COMMAND, ((h.sequence + 1) << 16) | MODULAR_CSR_CMD_START,
            MODULAR_CSR_ERR_ACCESS, 1);
    check(h.read(MODULAR_CSR_ACK) == ack && !h.status[0], "bad/duplicate sequence or strobe has no launch");
    h.write(MODULAR_CSR_COMMAND, (++h.sequence << 16) | 0x100 | MODULAR_CSR_CMD_START,
            MODULAR_CSR_ERR_REJECTED);
    h.write(MODULAR_CSR_PC_LO, PC, MODULAR_CSR_OK, 0);
    h.write(MODULAR_CSR_ID, 0, MODULAR_CSR_ERR_ACCESS);
    h.write(0x10000024, PC, MODULAR_CSR_ERR_ADDRESS);
    h.tick(true, false, MODULAR_CSR_PC_LO + 1);
    check(h.error() == MODULAR_CSR_ERR_ADDRESS, "unaligned address rejected");
    std::puts("PASS launch configuration and unsupported command rejection");
}
void fault_runs(Harness& h) {
    h.prepare(); h.inject_bus_fault = true; h.launch(); h.finish(CORE_MEMORY);
    check(h.accepted == 1 && h.writes == 0 && h.status.range(127, 64) == 2,
          "bus fault terminates without retirement or sentinel success");
    h.command(MODULAR_CSR_CMD_START, MODULAR_CSR_ERR_REJECTED);
    h.inject_bus_fault = false;
    h.prepare(); h.inject_stale = true; h.launch(); h.finish(CORE_PROTOCOL);
    check(h.stale_sent && h.accepted == 1 && h.completed == 1,
          "previous-epoch response consumed but real ACK drained before protocol fault");
    h.inject_stale = false;
    h.prepare(); h.illegal = true; h.launch(); h.finish(CORE_ILLEGAL);
    check(h.accepted == 0, "illegal instruction never touches memory");
    h.illegal = false;
    h.prepare(); h.fetch_fault = true; h.launch(); h.finish(CORE_FETCH);
    h.fetch_fault = false;
    std::puts("PASS bus, stale epoch, illegal instruction and fetch faults");
}
// A local state test supplements top-level port tests for rare boundary values
// without 65,535 launches. It also checks exact old/next event/read ordering.
void boundary_tests() {
    SingleCoreSystemState s;
    SingleCoreSystemInputs in;
    s.csr.enabled = 1; s.csr.pc_lo = PC; s.csr.work = 15;
    s.launch_epoch = 65535;
    in.csr_valid = in.csr_write = true; in.csr_address = MODULAR_CSR_COMMAND;
    in.csr_strobes = 15; in.csr_data = (1u << 16) | MODULAR_CSR_CMD_START;
    auto o = singleCoreSystemTick(s, in);
    check(o.csr_response.range(33, 32) == MODULAR_CSR_ERR_REJECTED &&
          !s.core.running && s.launch_epoch == 65535, "epoch exhaustion fails closed");
    s = SingleCoreSystemState();
    s.core.running = true; s.core.wb_stage.valid = true; s.core.wb_stage.halt = true;
    s.core.retired = 0x12345678ffffffffULL;
    s.csr.mask = 15;
    in.csr_address = MODULAR_CSR_IRQ_PENDING; in.csr_data = 15;
    o = singleCoreSystemTick(s, in);
    check(o.irq && o.irq_pending == MODULAR_CSR_IRQ_DONE && o.status[1] &&
          !o.status[0], "HALT event dominates same-tick W1C");
    in.csr_address = MODULAR_CSR_COMMAND;
    in.csr_data = (2u << 16) | MODULAR_CSR_CMD_SNAPSHOT;
    singleCoreSystemTick(s, in);
    check(s.csr.snapshot == 0x1234567900000000ULL, "full 64-bit snapshot carry");
    s = SingleCoreSystemState();
    s.core.running = true; s.core.wb_stage.valid = true; s.core.wb_stage.halt = true;
    s.core.retired = 7;
    singleCoreSystemTick(s, in);
    check(s.csr.snapshot == 7 && s.core.retired == 8, "snapshot samples old, status commits next");
    s = SingleCoreSystemState();
    s.core.running = true; s.core.wb_stage.valid = true; s.core.wb_stage.halt = true;
    in.csr_write = false; in.csr_address = MODULAR_CSR_STATUS;
    o = singleCoreSystemTick(s, in);
    check(o.csr_response.range(31, 0) == 1 && !o.status[0] && o.status[1],
          "CSR read old busy while exported status next halted");
    std::puts("PASS epoch exhaustion, set-dominant event and old/next boundaries");
}
} // namespace
int main() {
    Harness h;
    h.tick(true, true, MODULAR_CSR_ENABLE, 1, 15, true);
    check(h.read(MODULAR_CSR_ID) == MODULAR_CSR_ID_VALUE &&
          h.read(MODULAR_CSR_CAPS) == 15, "identity and restricted capabilities");
    bad_commands(h);
    normal_runs(h);
    fault_runs(h);
    boundary_tests();
    std::printf("PASS modular SYSTEM: %u checks, %u bounded logical ticks\n", checks, ticks);
    return 0;
}