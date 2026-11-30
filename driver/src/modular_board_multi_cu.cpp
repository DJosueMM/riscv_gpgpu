#include "modular_board_multi_cu.h"
#include "modular_linux_transport.h"

#include <fcntl.h>
#include <sys/stat.h>

#include <cstdio>
#include <cstring>
#include <stdexcept>

namespace {
class PhysicalSession final : public modular_sentinel::Session {
    modular_linux::SupervisedTransport transport_;
public:
    PhysicalSession(int fd, modular_linux::Mapping m, unsigned timeout)
        : transport_(fd, m, timeout) {}
    modular_runtime::Read32 read32(std::uint64_t a) noexcept override {
        return transport_.read32(a);
    }
    std::uint8_t write32(std::uint64_t a, std::uint32_t v, std::uint8_t s) noexcept override {
        return transport_.write32(a, v, s);
    }
    bool mayHaveOutstanding() const noexcept override { return transport_.mayHaveOutstanding(); }
    bool uncertain() const noexcept override { return transport_.uncertain(); }
    long workerPid() const noexcept override { return static_cast<long>(transport_.workerPid()); }
};

void checkDescriptor(int fd, bool ddr) {
    const int flags = ::fcntl(fd, F_GETFL);
    struct stat s {};
    if (flags < 0 || ::fstat(fd, &s) != 0 ||
        !modular_sentinel::descriptorAccepted(flags, S_ISCHR(s.st_mode), ddr)) {
        throw std::invalid_argument("borrowed RW character descriptors required; DDR requires full O_SYNC");
    }
}
} // namespace

int main(int argc, char** argv) {
    if (argc == 2 && std::strcmp(argv[1], "--help") == 0) {
        std::puts("Usage: modular_board_multi_cu --control-fd N --ddr-fd N --timeout-ms N --poll-budget N\n"
                  "Physical 4-CU (16-thread) Kria KV260 runner:\n"
                  "  1) 16-Thread Parallel Sentinel Store across 4 CUs x 4 lanes (24 retired, DDR 0x500..0x50F)\n"
                  "  2) 16-Thread Compiled CUDA vector_add across 4 CUs x 4 lanes (96 retired, C[0..15] = A[0..15] + B[0..15])\n"
                  "  3) 16-Thread 64-Element Grid-Stride 1D 3-Tap Stencil across 4 CUs x 4 lanes (220 retired, 268 AXI4 ops)\n"
                  "  4) 16-Thread 64-Element Nested-Loop 4-Round XORShift32/Hash across 4 CUs x 4 lanes (752 retired)\n"
                  "Borrowed device fds only; no device opens.");
        return 0;
    }
    modular_multi_cu::Result r;
    int exit_code = 2;
    try {
        r.phase = "arguments";
        const auto o = modular_multi_cu::parseOptions(argc, argv);
        r.phase = "descriptors";
        checkDescriptor(o.control_fd, false);
        checkDescriptor(o.ddr_fd, true);
        exit_code = 3;
        r = modular_multi_cu::run(o.poll_budget, [&](modular_sentinel::Space space)
                -> std::unique_ptr<modular_sentinel::Session> {
            if (space == modular_sentinel::Space::Control) {
                return std::make_unique<PhysicalSession>(o.control_fd,
                    modular_linux::Mapping{0, 0x10000, modular_multi_cu::control_base},
                    o.timeout_ms);
            }
            return std::make_unique<PhysicalSession>(o.ddr_fd,
                modular_linux::Mapping{0x60000000, 4096, modular_multi_cu::ddr_base},
                o.timeout_ms);
        });
    } catch (const std::exception& e) {
        r.error = "preflight_failure";
        std::fprintf(stderr, "4-CU board runner preflight: %s\n", e.what());
    }
    std::puts(modular_multi_cu::json(r).c_str());
    return r.ok ? 0 : exit_code;
}
