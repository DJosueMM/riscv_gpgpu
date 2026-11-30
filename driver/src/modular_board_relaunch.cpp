#include "modular_board_relaunch.h"
#include "modular_linux_transport.h"

#include <fcntl.h>
#include <sys/stat.h>

#include <cstdio>
#include <cstring>
#include <fstream>
#include <stdexcept>

namespace {
class PhysicalSession final : public modular_sentinel::Session {
public:
    PhysicalSession(int fd, modular_linux::Mapping mapping, unsigned timeout)
        : transport_(fd, mapping, timeout) {}
    modular_runtime::Read32 read32(std::uint64_t address) noexcept override {
        return transport_.read32(address);
    }
    std::uint8_t write32(std::uint64_t address, std::uint32_t value,
                         std::uint8_t strobes) noexcept override {
        return transport_.write32(address, value, strobes);
    }
    bool mayHaveOutstanding() const noexcept override { return transport_.mayHaveOutstanding(); }
    bool uncertain() const noexcept override { return transport_.uncertain(); }
    long workerPid() const noexcept override { return static_cast<long>(transport_.workerPid()); }
private:
    modular_linux::SupervisedTransport transport_;
};
void descriptor(int fd, bool ddr) {
    const int flags = ::fcntl(fd, F_GETFL);
    struct stat status {};
    if (flags < 0 || ::fstat(fd, &status) != 0 ||
        !modular_sentinel::descriptorAccepted(flags, S_ISCHR(status.st_mode), ddr))
        throw std::invalid_argument("preopened read/write character device required; DDR requires O_SYNC (F_GETFL)");
}
} // namespace

int main(int argc, char** argv) {
    if (argc == 2 && std::strcmp(argv[1], "--help") == 0) {
        std::fputs("Usage: modular_board_relaunch --control-fd N --ddr-fd N --image PATH "
                   "--timeout-ms N --poll-budget N\n"
                   "ONLY exact prior sentinel PASS: status6 pending9 ACKseq2 snapshot2/count7 DDR1123.\n"
                   "One explicit idle reset and relaunch; borrowed fds, no device opens.\n"
                   "External exclusive ownership/cache safety/recovery plan required.\n", stderr);
        return 0;
    }
    modular_relaunch::Result result;
    int failure_exit = 2;
    try {
        result.phase = "arguments";
        const auto options = modular_sentinel::parseOptions(argc, argv);
        result.phase = "image";
        std::ifstream file(options.image);
        if (!file) throw std::invalid_argument("cannot read image");
        const auto image = modular_sentinel::parseImage(file);
        file.close();
        result.phase = "descriptors";
        descriptor(options.control_fd, false);
        descriptor(options.ddr_fd, true);
        failure_exit = 3;
        result = modular_relaunch::run(image, options.poll_budget,
            [&](modular_sentinel::Space space) -> std::unique_ptr<modular_sentinel::Session> {
                if (space == modular_sentinel::Space::Control)
                    return std::make_unique<PhysicalSession>(options.control_fd,
                        modular_linux::Mapping{0, 0x10000, modular_sentinel::control_base},
                        options.timeout_ms);
                return std::make_unique<PhysicalSession>(options.ddr_fd,
                    modular_linux::Mapping{0x60000000, 4096, modular_sentinel::ddr_base},
                    options.timeout_ms);
            });
    } catch (const std::exception& e) {
        result.error = "preflight_failure";
        std::fprintf(stderr, "Relaunch preflight: %s\n", e.what());
    }
    std::puts(modular_relaunch::json(result).c_str());
    return result.ok ? 0 : failure_exit;
}