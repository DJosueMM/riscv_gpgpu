#ifndef RISCV_GPGPU_EXPERIMENTAL_MODULAR_RUNTIME_H
#define RISCV_GPGPU_EXPERIMENTAL_MODULAR_RUNTIME_H

#include <cstdint>
#include <stdexcept>
#include <vector>

namespace modular_runtime {

// Synchronous, ordered calls. Successful completion semantics are documented by
// the transport; errors may leave hardware work outstanding. Implementations
// must bound each call themselves; polling cannot interrupt a hung syscall.
struct Read32 { std::uint32_t data = 0; std::uint8_t error = 0; };
class Transport {
public:
    virtual ~Transport() = default;
    virtual Read32 read32(std::uint64_t address) noexcept = 0;
    virtual std::uint8_t write32(std::uint64_t address, std::uint32_t value,
                                 std::uint8_t strobes = 15) noexcept = 0;
    // Conservative default: a failed physical access is not proof of drain.
    virtual bool mayHaveOutstanding() const noexcept { return true; }
};

enum class Error {
    InvalidArgument, NotDiscovered, Identity, Capabilities, Transport,
    Uncertain, Ownership, SequenceExhausted, Busy, NeedsReset, NoImage,
    Metadata, Readback, CommandRejected, AckMismatch, SnapshotMismatch,
    Fault, Rejected, ContradictoryTerminal, Timeout, NotRunning
};
struct Diagnostic {
    std::uint64_t last_address = 0;
    std::uint8_t transport_error = 0;
    std::uint32_t status = 0, pending = 0, ack = 0;
    bool status_valid = false, pending_valid = false, ack_valid = false;
    bool uncertain = false;
    bool may_have_outstanding = false;
};
class RuntimeError : public std::runtime_error {
public:
    RuntimeError(Error code, const char* message, Diagnostic diagnostic);
    Error code() const noexcept { return code_; }
    const Diagnostic& diagnostic() const noexcept { return diagnostic_; }
private:
    Error code_;
    Diagnostic diagnostic_;
};

struct Config {
    std::uint32_t program_base = 0;
    std::uint32_t capacity_words = 256;
    std::uint32_t poll_budget = 1000;
};
struct Discovery {
    std::uint32_t id = 0, version = 0, capabilities = 0, loader_id = 0;
    std::uint32_t status = 0, pending = 0, ack = 0;
    std::uint32_t loader_status = 0, entry = 0, words = 0;
};
struct Snapshot { std::uint64_t value = 0; std::uint16_t sequence = 0; };
struct Completion { std::uint32_t status = 0, pending = 0, polls = 0; };

// Exclusive single owner, including threads/processes/debuggers. No locking or
// cancellation. Not copyable/movable: a second sequence owner is unsafe.
class Runtime {
public:
    static constexpr std::uint32_t max_poll_budget = 1000000;
    explicit Runtime(Transport& transport, std::uint64_t csr_base,
                     Config config = {});
    Runtime(const Runtime&) = delete;
    Runtime& operator=(const Runtime&) = delete;
    Discovery discover();
    void load(const std::vector<std::uint32_t>& words, std::uint32_t entry);
    void start(std::uint32_t active_mask = 15);
    Completion wait();
    void softReset();
    Snapshot snapshot();
    const Diagnostic& diagnostic() const noexcept { return diagnostic_; }
    bool needsReset() const noexcept { return needs_reset_; }
    bool uncertain() const noexcept { return diagnostic_.uncertain; }
private:
    Transport& transport_;
    std::uint64_t base_;
    Config config_;
    Diagnostic diagnostic_;
    bool discovered_ = false, sealed_ = false, needs_reset_ = false;
    bool running_ = false;
    std::uint32_t entry_ = 0, words_ = 0, expected_ack_ = 0;
    std::uint16_t sequence_ = 0;
    [[noreturn]] void fail(Error code, const char* message);
    void ready();
    std::uint32_t read(std::uint32_t offset);
    void write(std::uint32_t offset, std::uint32_t value);
    void checkedWrite(std::uint32_t offset, std::uint32_t value);
    void owner();
    void sequenceAvailable();
    void idle(bool allow_pending);
    void metadata();
    std::uint16_t command(std::uint32_t opcode);
};
} // namespace modular_runtime
#endif