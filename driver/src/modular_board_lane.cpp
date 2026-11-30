#include "modular_board_lane.h"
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
    PhysicalSession(int fd, modular_linux::Mapping m, unsigned timeout) : transport_(fd, m, timeout) {}
    modular_runtime::Read32 read32(std::uint64_t a) noexcept override { return transport_.read32(a); }
    std::uint8_t write32(std::uint64_t a, std::uint32_t v, std::uint8_t s) noexcept override {
        return transport_.write32(a, v, s);
    }
    bool mayHaveOutstanding() const noexcept override { return transport_.mayHaveOutstanding(); }
    bool uncertain() const noexcept override { return transport_.uncertain(); }
    long workerPid() const noexcept override { return transport_.workerPid(); }
};
void descriptor(int fd, bool ddr) {
    const int flags = ::fcntl(fd, F_GETFL); struct stat s {};
    if (flags < 0 || ::fstat(fd, &s) ||
        !modular_sentinel::descriptorAccepted(flags, S_ISCHR(s.st_mode), ddr))
        throw std::invalid_argument("borrowed RW character descriptors required; DDR requires full O_SYNC");
}
}
int main(int argc, char** argv) {
    if (argc == 2 && !std::strcmp(argv[1], "--help")) {
        std::puts("Usage: modular_board_lane --control-fd N --ddr-fd N --timeout-ms N --poll-budget N\n"
                  "MASK-ONLY fallback, NOT lane-distinct proof. Fixed built-in vector, no image loading.\n"
                  "Only exact physical relaunch PASS: status6 pending9 ACK5 snapshot5 retired7 DDR1123.\n"
                  "External exclusive ownership/cache safety/recovery plan required; no device opens.");
        return 0;
    }
    modular_lane::Result r; int exit_code = 2;
    try {
        r.phase = "arguments";
        const auto o = modular_lane::parseOptions(argc, argv);
        r.phase = "descriptors";
        descriptor(o.control_fd, false); descriptor(o.ddr_fd, true);
        exit_code = 3;
        r = modular_lane::run(o.poll_budget, [&](modular_sentinel::Space space)
                -> std::unique_ptr<modular_sentinel::Session> {
            if (space == modular_sentinel::Space::Control)
                return std::make_unique<PhysicalSession>(o.control_fd,
                    modular_linux::Mapping{0, 0x10000, modular_sentinel::control_base}, o.timeout_ms);
            return std::make_unique<PhysicalSession>(o.ddr_fd,
                modular_linux::Mapping{0x60000000, 4096, modular_sentinel::ddr_base}, o.timeout_ms);
        });
    } catch (const std::exception& e) {
        r.error = "preflight_failure"; std::fprintf(stderr, "Mask-only preflight: %s\n", e.what());
    }
    std::puts(modular_lane::json(r).c_str()); return r.ok ? 0 : exit_code;
}