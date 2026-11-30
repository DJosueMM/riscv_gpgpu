#ifndef RISCV_GPGPU_MODULAR_LINUX_TRANSPORT_H
#define RISCV_GPGPU_MODULAR_LINUX_TRANSPORT_H

#include "modular_runtime.h"

#include <cstddef>
#include <cstdint>
#include <sys/types.h>

namespace modular_linux {

// Supplied by an external owner. No path lookup, device open, reservation check,
// cache-attribute selection, or hardware/address-width discovery is performed.
struct Mapping {
    std::uint64_t offset; // mmap file offset, NOT inferred from bus_base
    std::size_t bytes;
    std::uint64_t bus_base;
};

// UNSAFE/BLOCKING: a volatile load/store or barrier can hang indefinitely.
// Deliberately NOT a modular_runtime::Transport. Exclusive single owner only.
class BlockingMmioAccess final {
public:
    BlockingMmioAccess(int already_open_fd, Mapping mapping);
    ~BlockingMmioAccess();
    BlockingMmioAccess(const BlockingMmioAccess&) = delete;
    BlockingMmioAccess& operator=(const BlockingMmioAccess&) = delete;
    BlockingMmioAccess(BlockingMmioAccess&&) = delete;
    BlockingMmioAccess& operator=(BlockingMmioAccess&&) = delete;

    modular_runtime::Read32 read32(std::uint64_t address) noexcept;
    std::uint8_t write32(std::uint64_t address, std::uint32_t value,
                         std::uint8_t strobes = 15) noexcept;
private:
    Mapping mapping_;
    void* memory_;
};

// Parent-deadline adapter. A bounded error return is NOT a completed/drained
// hardware transaction; the runtime poisons itself and records this uncertainty.
// Success means the worker completed the CPU access/barriers, not an AXI ACK.
// Error can leave a worker/MMIO transaction outstanding: consult
// mayHaveOutstanding(), retire the entire ownership domain, never retry/reset.
// Create before threads; externally serialize; no locks or cancellation.
class SupervisedTransport final : public modular_runtime::Transport {
public:
    SupervisedTransport(int already_open_fd, Mapping mapping,
                        unsigned timeout_ms); // finite 1..1000; no default
    ~SupervisedTransport() override;
    SupervisedTransport(const SupervisedTransport&) = delete;
    SupervisedTransport& operator=(const SupervisedTransport&) = delete;
    SupervisedTransport(SupervisedTransport&&) = delete;
    SupervisedTransport& operator=(SupervisedTransport&&) = delete;

    modular_runtime::Read32 read32(std::uint64_t address) noexcept override;
    std::uint8_t write32(std::uint64_t address, std::uint32_t value,
                         std::uint8_t strobes = 15) noexcept override;
    bool uncertain() const noexcept { return uncertain_; }
    bool mayHaveOutstanding() const noexcept override { return outstanding_; }
    pid_t workerPid() const noexcept { return worker_; } // observer, no ownership transfer
private:
    Mapping mapping_;
    unsigned timeout_ms_;
    int socket_ = -1;
    pid_t worker_ = -1;
    std::uint64_t sequence_ = 0;
    bool uncertain_ = false;
    bool outstanding_ = false;
    modular_runtime::Read32 transact(std::uint64_t address, std::uint32_t value,
                                     std::uint8_t strobes, bool write) noexcept;
    modular_runtime::Read32 poison() noexcept;
};

} // namespace modular_linux
#endif
