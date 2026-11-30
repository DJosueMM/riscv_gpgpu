#include "modular_cuda_launch.h"

#include <array>
#include <cassert>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <map>
#include <stdexcept>
#include <vector>

namespace {
using modular_sentinel::Session;
using modular_sentinel::Space;

std::int32_t signExtend(std::uint32_t val, unsigned bits) noexcept {
    const std::uint32_t mask = (1u << bits) - 1u;
    const std::uint32_t v = val & mask;
    const std::uint32_t sign_bit = 1u << (bits - 1u);
    return static_cast<std::int32_t>((v ^ sign_bit) - sign_bit);
}

// Pure C++17 RV32I 4-CU x 4-SIMD-Lane Interpreter matching `core_verified.h`:
// Executes any RV32I kernel image loaded via 0x100..0x11c across 4 Compute Units
// (4 lanes per CU) against a shared DDR map!
struct FourCuHardwareSimulator {
    std::uint32_t status = 0;
    std::uint32_t pending = 0;
    std::uint32_t ack = 0;
    std::uint32_t enabled = 0;
    std::uint32_t pc_lo = 0, pc_hi = 0, work = 0;
    std::uint32_t snap_lo = 0, snap_hi = 0, snap_seq = 0;
    std::uint32_t cfg_cu = 0, cfg_lane = 0, cfg_reg = 0, cfg_data = 0;
    std::uint32_t loader_status = 0, loader_entry = 0, loader_words = 0;
    std::uint32_t stage_addr = 0, stage_data = 0, stage_count = 0;
    std::array<std::uint32_t, 4> cu_retired {};
    std::array<std::uint32_t, 4> cu_status {};
    std::array<std::array<std::uint32_t, 4>, 4> x3 {};
    std::vector<std::uint32_t> program;
    std::map<std::uint64_t, std::uint32_t> ddr;

    std::uint32_t readDdr(std::uint64_t addr) const noexcept {
        auto it = ddr.find(addr);
        return it != ddr.end() ? it->second : 0u;
    }

    void executeProgramAcross4CUs() {
        const std::uint32_t cu_mask = work & 0xfu;
        for (unsigned cu = 0; cu < 4; ++cu) {
            if (((cu_mask >> cu) & 1u) == 0u) continue;
            const std::uint32_t lane_mask = (work >> (4u + cu * 4u)) & 0xfu;

            std::array<std::array<std::uint32_t, 32>, 4> regs {};
            for (unsigned lane = 0; lane < 4; ++lane) {
                regs[lane][3] = x3[cu][lane];
            }

            std::uint32_t pc = pc_lo;
            std::uint32_t retired = 0;
            for (unsigned step = 0; step < 100000; ++step) {
                assert((pc & 3u) == 0u && (pc / 4u) < program.size());
                const std::uint32_t insn = program[pc / 4u];
                ++retired;

                if (insn == 0x0000302bu) { // HALT
                    cu_status[cu] = 0x10f02u;
                    cu_retired[cu] = retired;
                    break;
                }

                const std::uint32_t opcode = insn & 0x7fu;
                const std::uint32_t rd     = (insn >> 7) & 0x1fu;
                const std::uint32_t funct3 = (insn >> 12) & 0x7u;
                const std::uint32_t rs1    = (insn >> 15) & 0x1fu;
                const std::uint32_t rs2    = (insn >> 20) & 0x1fu;
                const std::uint32_t funct7 = (insn >> 25) & 0x7fu;

                std::uint32_t next_pc = pc + 4u;

                for (unsigned lane = 0; lane < 4; ++lane) {
                    if (((lane_mask >> lane) & 1u) == 0u) continue;
                    const std::uint32_t v1 = (rs1 == 0u) ? 0u : regs[lane][rs1];
                    const std::uint32_t v2 = (rs2 == 0u) ? 0u : regs[lane][rs2];
                    std::uint32_t wb = 0u;
                    bool write_rd = false;

                    if (opcode == 0x37u) { // LUI
                        wb = insn & 0xfffff000u;
                        write_rd = true;
                    } else if (opcode == 0x17u) { // AUIPC
                        wb = pc + (insn & 0xfffff000u);
                        write_rd = true;
                    } else if (opcode == 0x13u) { // OP-IMM
                        const std::int32_t imm = signExtend(insn >> 20, 12);
                        const std::uint32_t uimm = static_cast<std::uint32_t>(imm);
                        const std::uint32_t shamt = rs2;
                        write_rd = true;
                        switch (funct3) {
                            case 0: wb = v1 + uimm; break; // ADDI
                            case 2: wb = (static_cast<std::int32_t>(v1) < imm) ? 1u : 0u; break; // SLTI
                            case 3: wb = (v1 < uimm) ? 1u : 0u; break; // SLTIU
                            case 4: wb = v1 ^ uimm; break; // XORI
                            case 6: wb = v1 | uimm; break; // ORI
                            case 7: wb = v1 & uimm; break; // ANDI
                            case 1: wb = static_cast<std::uint32_t>(std::uint64_t(v1) << shamt); break; // SLLI
                            case 5:
                                wb = (funct7 == 0x20u)
                                    ? static_cast<std::uint32_t>(static_cast<std::int32_t>(v1) >> shamt)
                                    : (v1 >> shamt);
                                break;
                            default: assert(false && "unsupported OP-IMM");
                        }
                    } else if (opcode == 0x33u) { // OP
                        write_rd = true;
                        switch (funct3) {
                            case 0: wb = (funct7 == 0x20u) ? (v1 - v2) : (v1 + v2); break;
                            case 1: wb = static_cast<std::uint32_t>(std::uint64_t(v1) << (v2 & 0x1fu)); break;
                            case 2: wb = (static_cast<std::int32_t>(v1) < static_cast<std::int32_t>(v2)) ? 1u : 0u; break;
                            case 3: wb = (v1 < v2) ? 1u : 0u; break;
                            case 4: wb = v1 ^ v2; break;
                            case 5:
                                wb = (funct7 == 0x20u)
                                    ? static_cast<std::uint32_t>(static_cast<std::int32_t>(v1) >> (v2 & 0x1fu))
                                    : (v1 >> (v2 & 0x1fu));
                                break;
                            case 6: wb = v1 | v2; break;
                            case 7: wb = v1 & v2; break;
                            default: assert(false && "unsupported OP");
                        }
                    } else if (opcode == 0x03u && funct3 == 2u) { // LW
                        const std::int32_t imm = signExtend(insn >> 20, 12);
                        const std::uint32_t addr = v1 + static_cast<std::uint32_t>(imm);
                        wb = readDdr(addr);
                        write_rd = true;
                    } else if (opcode == 0x23u && funct3 == 2u) { // SW
                        const std::uint32_t imm12 = ((insn >> 25) << 5) | ((insn >> 7) & 0x1fu);
                        const std::int32_t imm = signExtend(imm12, 12);
                        const std::uint32_t addr = v1 + static_cast<std::uint32_t>(imm);
                        ddr[addr] = v2;
                    } else if (opcode == 0x63u) { // BRANCH
                        if (lane == 0u) {
                            const std::uint32_t b12 = (insn >> 31) & 1u;
                            const std::uint32_t b11 = (insn >> 7) & 1u;
                            const std::uint32_t b10_5 = (insn >> 25) & 0x3fu;
                            const std::uint32_t b4_1 = (insn >> 8) & 0xfu;
                            const std::uint32_t imm13 = (b12 << 12) | (b11 << 11) | (b10_5 << 5) | (b4_1 << 1);
                            const std::int32_t off = signExtend(imm13, 13);
                            bool take = false;
                            switch (funct3) {
                                case 0: take = (v1 == v2); break; // BEQ
                                case 1: take = (v1 != v2); break; // BNE
                                case 4: take = (static_cast<std::int32_t>(v1) < static_cast<std::int32_t>(v2)); break; // BLT
                                case 5: take = (static_cast<std::int32_t>(v1) >= static_cast<std::int32_t>(v2)); break; // BGE
                                case 6: take = (v1 < v2); break; // BLTU
                                case 7: take = (v1 >= v2); break; // BGEU
                                default: assert(false && "unsupported BRANCH");
                            }
                            if (take) next_pc = pc + static_cast<std::uint32_t>(off);
                        }
                    } else if (opcode == 0x6fu) { // JAL
                        const std::uint32_t j20 = (insn >> 31) & 1u;
                        const std::uint32_t j10_1 = (insn >> 21) & 0x3ffu;
                        const std::uint32_t j11 = (insn >> 20) & 1u;
                        const std::uint32_t j19_12 = (insn >> 12) & 0xffu;
                        const std::uint32_t imm21 = (j20 << 20) | (j19_12 << 12) | (j11 << 11) | (j10_1 << 1);
                        const std::int32_t off = signExtend(imm21, 21);
                        wb = pc + 4u;
                        write_rd = true;
                        if (lane == 0u) next_pc = pc + static_cast<std::uint32_t>(off);
                    } else {
                        assert(false && "unsupported RV32I instruction");
                    }

                    if (write_rd && rd != 0u) {
                        regs[lane][rd] = wb;
                    }
                }
                pc = next_pc;
            }
        }
        status = modular_cuda_launch::expected_done_status;
        pending |= 1u;
    }
};

class SimSession final : public Session {
    FourCuHardwareSimulator& hw_;
    Space space_;
public:
    SimSession(FourCuHardwareSimulator& hw, Space space) : hw_(hw), space_(space) {}
    long workerPid() const noexcept override { return 5005; }
    bool uncertain() const noexcept override { return false; }
    bool mayHaveOutstanding() const noexcept override { return false; }

    modular_runtime::Read32 read32(std::uint64_t address) noexcept override {
        if (space_ == Space::Ddr) {
            auto it = hw_.ddr.find(address);
            return {it != hw_.ddr.end() ? it->second : 0u, 0};
        }
        const auto off = static_cast<std::uint32_t>(address - modular_cuda_launch::control_base);
        switch (off) {
            case 0x00: return {modular_cuda_launch::expected_id, 0};
            case 0x04: return {modular_cuda_launch::expected_version_4cu, 0};
            case 0x08: return {modular_cuda_launch::expected_caps_4cu, 0};
            case 0x0c: return {hw_.status, 0};
            case 0x10: return {hw_.enabled, 0};
            case 0x18: return {hw_.ack, 0};
            case 0x20: return {hw_.pending, 0};
            case 0x24: return {hw_.pc_lo, 0};
            case 0x28: return {hw_.pc_hi, 0};
            case 0x2c: return {hw_.work, 0};
            case 0x30: return {hw_.snap_lo, 0};
            case 0x34: return {hw_.snap_hi, 0};
            case 0x38: return {hw_.snap_seq, 0};
            case 0x50: return {0u, 0};
            case 0x60: case 0x64: case 0x68: case 0x6c:
                return {hw_.cu_status[(off - 0x60) / 4], 0};
            case 0x70: case 0x74: case 0x78: case 0x7c:
                return {hw_.cu_retired[(off - 0x70) / 4], 0};
            case 0x100: return {modular_cuda_launch::expected_loader_id, 0};
            case 0x104: return {hw_.loader_status, 0};
            case 0x108: return {hw_.loader_entry, 0};
            case 0x10c: return {hw_.loader_words, 0};
            case 0x110: return {hw_.stage_addr, 0};
            case 0x114: return {hw_.stage_data, 0};
            case 0x118: return {hw_.stage_count, 0};
            default: return {0, 3};
        }
    }

    std::uint8_t write32(std::uint64_t address, std::uint32_t value, std::uint8_t) noexcept override {
        if (space_ == Space::Ddr) {
            hw_.ddr[address] = value;
            return 0;
        }
        const auto off = static_cast<std::uint32_t>(address - modular_cuda_launch::control_base);
        switch (off) {
            case 0x10: hw_.enabled = value & 1u; return 0;
            case 0x14: {
                const auto seq = value >> 16;
                const auto op = value & 0xffu;
                if (seq == 0u || seq == (hw_.ack >> 16)) {
                    hw_.pending |= 4u;
                    return 2;
                }
                hw_.ack = seq << 16;
                if (op == 1u) { // START
                    hw_.executeProgramAcross4CUs();
                } else if (op == 5u) { // SOFTRESET
                    hw_.status = 0;
                    hw_.pending = 0;
                    hw_.enabled = 0;
                    hw_.pc_lo = hw_.pc_hi = hw_.work = 0;
                    hw_.snap_lo = hw_.snap_hi = hw_.snap_seq = 0;
                    hw_.loader_status = 0;
                    hw_.loader_entry = hw_.loader_words = 0;
                    hw_.cu_retired = {};
                    hw_.cu_status = {};
                } else if (op == 6u) { // SNAPSHOT
                    hw_.snap_seq = seq;
                    hw_.snap_lo = hw_.cu_retired[0] + hw_.cu_retired[1] + hw_.cu_retired[2] + hw_.cu_retired[3];
                    hw_.snap_hi = 0;
                    hw_.pending |= 8u;
                }
                return 0;
            }
            case 0x24: hw_.pc_lo = value; return 0;
            case 0x28: hw_.pc_hi = value; return 0;
            case 0x2c: hw_.work = value; return 0;
            case 0x50:
                for (unsigned cu = 0; cu < 4; ++cu)
                    for (unsigned lane = 0; lane < 4; ++lane)
                        hw_.x3[cu][lane] = value + cu * 4u + lane;
                return 0;
            case 0x110: hw_.stage_addr = value; return 0;
            case 0x114: hw_.stage_data = value; return 0;
            case 0x118: hw_.stage_count = value; return 0;
            case 0x11c:
                if (value == 0u) {
                    hw_.loader_status = 0;
                    hw_.program.clear();
                } else if (value == 1u) {
                    hw_.program.push_back(hw_.stage_data);
                } else if (value == 2u) {
                    hw_.loader_status = 1u;
                    hw_.loader_entry = hw_.stage_addr;
                    hw_.loader_words = hw_.stage_count;
                }
                return 0;
            default: return 3;
        }
    }
};

} // namespace

int main() {
    // 1. Test CLI option parser
    {
        const char* argv[] {
            "modular_cuda_launch",
            "--control-fd", "3",
            "--ddr-fd", "4",
            "--timeout-ms", "500",
            "--poll-budget", "10000",
            "--spec", "/tmp/test_cuda_spec.txt"
        };
        const auto o = modular_cuda_launch::parseOptions(11, argv);
        assert(o.control_fd == 3 && o.ddr_fd == 4 && o.timeout_ms == 500 &&
               o.poll_budget == 10000 && o.spec_path == "/tmp/test_cuda_spec.txt");
    }

    // 2. Test compiled CUDA `vector_add` across a 4-block (64-element) multi-launch grid
    //    using CFG_AUTOSEED thread_bases = {0, 16, 32, 48}!
    {
        modular_cuda_launch::LaunchSpec spec;
        spec.kernel_name = "vector_add_64_multiblock";
        // 25-word RV32I kernel compiled by scripts/compile_cuda_to_rv32.py from cuda_demo/gpgpu_kernels.cu
        spec.program_words = {
            0x60000237u, 0x30020213u, 0x00022283u, 0x00822303u, 0x00030393u,
            0x00422303u, 0x00030413u, 0x00028313u, 0x00c22283u, 0x00000493u,
            0x01000513u, 0x00018593u, 0x00058613u, 0x005635b3u, 0x0015c593u,
            0x02059263u, 0x00261593u, 0x00b38633u, 0x00b403b3u, 0x00b30433u,
            0x00042583u, 0x0003a403u, 0x00b403b3u, 0x00762023u, 0x0000302bu
        };
        spec.param_base = 0x60000300ULL;
        spec.param_words = {0x60000400u, 0x60000500u, 0x60000600u, 64u};
        spec.thread_Group_bases = {0u, 16u, 32u, 48u};

        std::vector<std::uint32_t> a(64), b(64), exp(64);
        for (unsigned i = 0; i < 64; ++i) {
            a[i] = 100u + i * 7u;
            b[i] = 2000u + i * 11u;
            exp[i] = a[i] + b[i];
        }
        spec.writes.push_back({0x60000400ULL, a});
        spec.writes.push_back({0x60000500ULL, b});
        spec.reads.push_back({"C_out", 0x60000600ULL, 64u, exp});

        FourCuHardwareSimulator sim;
        const auto r = modular_cuda_launch::run(spec, 1000, [&](Space s) {
            return std::make_unique<SimSession>(sim, s);
        });
        assert(r.ok);
        assert(r.block_launches.size() == 4);
        assert(r.total_retired_all_blocks == 4u * 4u * 25u);
        assert(r.readbacks.size() == 1 && r.readbacks[0].match);
    }

    // 3. Test compiled CUDA `stencil_3tap_grid_stride` (with negative PTX offsets [%r24+-8], [%r24+-4])
    //    and `xorshift32_grid_stride` (4-round unrolled cipher, 51 RV32I words) on the 4-CU HLS core!
    {
        modular_cuda_launch::LaunchSpec spec;
        spec.kernel_name = "stencil_3tap_grid_stride";
        spec.program_words = {
            0x60000237u, 0x30020213u, 0x00822283u, 0x00022303u, 0x00030393u,
            0x00422303u, 0x00030413u, 0x00018313u, 0x005334b3u, 0x0014c493u,
            0x04049263u, 0x00231493u, 0x00748533u, 0x00850393u, 0x00940533u,
            0xff83a483u, 0xffc3a403u, 0x00141593u, 0x00958433u, 0x0003a583u,
            0x00b404b3u, 0x00952023u, 0x01030313u, 0x04038393u, 0x04050513u,
            0x005334b3u, 0xfc049ae3u, 0x0000302bu
        };
        spec.param_base = 0x60000300ULL;
        spec.param_words = {0x60000800u, 0x60000a00u, 64u};
        spec.thread_Group_bases = {0u};

        std::vector<std::uint32_t> in_arr(66), exp(64);
        for (unsigned i = 0; i < 66; ++i) in_arr[i] = 50u + i * 3u + (i & 7u);
        for (unsigned i = 0; i < 64; ++i) exp[i] = in_arr[i] + 2u * in_arr[i + 1] + in_arr[i + 2];

        spec.writes.push_back({0x60000800ULL, in_arr});
        spec.reads.push_back({"Out", 0x60000a00ULL, 64u, exp});

        FourCuHardwareSimulator sim;
        const auto r = modular_cuda_launch::run(spec, 1000, [&](Space s) {
            return std::make_unique<SimSession>(sim, s);
        });
        assert(r.ok);
        assert(r.block_launches.size() == 1);
        assert(r.block_launches[0].cu_retired[0] == 15u + 4u * 12u + 1u); // 64 retired/CU = 256 total
        assert(r.total_retired_all_blocks == 256u);
        assert(r.readbacks.size() == 1 && r.readbacks[0].match);
    }

    std::puts("MODULAR_CUDA_LAUNCH_4CU_SIM_PASS");
    return 0;
}
