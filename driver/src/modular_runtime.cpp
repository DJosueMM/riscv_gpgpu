#include "modular_runtime.h"
#include "../../software/common/modular_csr_offsets.h"

#include <limits>

namespace modular_runtime {
namespace {
// Loader offsets are defined by modular_host_backend.v, not the CSR generator.
constexpr std::uint32_t loader_id = 0x100, loader_status = 0x104;
constexpr std::uint32_t loader_entry = 0x108, loader_words = 0x10c;
constexpr std::uint32_t stage_address = 0x110, stage_data = 0x114;
constexpr std::uint32_t stage_count = 0x118, loader_command = 0x11c;
constexpr std::uint32_t busy = 1, halted = 2;
constexpr std::uint32_t bad_pending = MODULAR_CSR_IRQ_FAULT | MODULAR_CSR_IRQ_REJECTED;
}

RuntimeError::RuntimeError(Error code, const char* message, Diagnostic diagnostic)
    : std::runtime_error(message), code_(code), diagnostic_(diagnostic) {}

Runtime::Runtime(Transport& transport, std::uint64_t csr_base, Config config)
    : transport_(transport), base_(csr_base), config_(config) {
    // The entire 64 KiB aperture must fit; generic transports can use >32 bits.
    if ((base_ & 0xffff) != 0 ||
        base_ > std::numeric_limits<std::uint64_t>::max() - 0xffff ||
        (config_.program_base & 3) != 0 || config_.capacity_words == 0 ||
        config_.capacity_words > 256 || config_.poll_budget == 0 ||
        config_.poll_budget > max_poll_budget ||
        std::uint64_t(config_.program_base) + 4ull * config_.capacity_words >
            (1ull << 32))
        fail(Error::InvalidArgument, "invalid aperture, program window or poll budget");
}

[[noreturn]] void Runtime::fail(Error code, const char* message) {
    throw RuntimeError(code, message, diagnostic_);
}
void Runtime::ready() {
    if (diagnostic_.uncertain) fail(Error::Uncertain, "transport/ownership state uncertain; no automatic recovery");
    if (!discovered_) fail(Error::NotDiscovered, "discover first");
}
std::uint32_t Runtime::read(std::uint32_t offset) {
    diagnostic_.last_address = base_ + offset;
    const auto response = transport_.read32(diagnostic_.last_address);
    diagnostic_.transport_error = response.error;
    if (response.error != 0) {
        diagnostic_.uncertain = true;
        diagnostic_.may_have_outstanding = transport_.mayHaveOutstanding();
        sealed_ = false;
        fail(Error::Transport, "read transport failure (AXI 0/2/3 expected)");
    }
    if (offset == MODULAR_CSR_STATUS) {
        diagnostic_.status = response.data; diagnostic_.status_valid = true;
    } else if (offset == MODULAR_CSR_IRQ_PENDING) {
        diagnostic_.pending = response.data; diagnostic_.pending_valid = true;
    } else if (offset == MODULAR_CSR_ACK) {
        diagnostic_.ack = response.data; diagnostic_.ack_valid = true;
    }
    return response.data;
}
void Runtime::write(std::uint32_t offset, std::uint32_t value) {
    diagnostic_.last_address = base_ + offset;
    diagnostic_.transport_error = transport_.write32(diagnostic_.last_address, value, 15);
    if (diagnostic_.transport_error != 0) {
        diagnostic_.uncertain = true;
        diagnostic_.may_have_outstanding = transport_.mayHaveOutstanding();
        sealed_ = false;
        fail(Error::Transport, "write transport failure; never retry or cancel");
    }
}
void Runtime::checkedWrite(std::uint32_t offset, std::uint32_t value) {
    write(offset, value);
    if (read(offset) != value) {
        sealed_ = false;
        fail(Error::Readback, "staging/configuration readback mismatch");
    }
}
void Runtime::owner() {
    if (read(MODULAR_CSR_ACK) != expected_ack_) {
        diagnostic_.uncertain = true;
        sealed_ = false;
        fail(Error::Ownership, "ACK changed outside this exclusive owner");
    }
}
void Runtime::sequenceAvailable() {
    if (sequence_ == 0xffff) fail(Error::SequenceExhausted, "sequence exhausted; no wrap or automatic hard reset");
}
void Runtime::idle(bool allow_pending) {
    const auto status = read(MODULAR_CSR_STATUS);
    const auto pending = read(MODULAR_CSR_IRQ_PENDING);
    const auto loader = read(loader_status);
    if ((status & busy) || (loader & 2)) fail(Error::Busy, "engine busy; no modification/reset");
    if (!allow_pending) {
        if (pending & MODULAR_CSR_IRQ_FAULT) fail(Error::Fault, "pending fault requires explicit recovery");
        if (pending & MODULAR_CSR_IRQ_REJECTED) fail(Error::Rejected, "pending rejection requires explicit recovery");
    }
}

Discovery Runtime::discover() {
    if (diagnostic_.uncertain) fail(Error::Uncertain, "cannot rediscover away uncertainty");
    Discovery info;
    info.id = read(MODULAR_CSR_ID);
    info.version = read(MODULAR_CSR_VERSION);
    info.capabilities = read(MODULAR_CSR_CAPS);
    info.loader_id = read(loader_id);
    if (info.id != MODULAR_CSR_ID_VALUE || info.version != MODULAR_CSR_VERSION_VALUE ||
        info.loader_id != 0x4c445231)
        fail(Error::Identity, "experimental identity/version/loader mismatch");
    if ((info.capabilities & 0x0f) != 0x0f)
        fail(Error::Capabilities, "missing sequence/snapshot/strobe/W1C capabilities");
    info.status = read(MODULAR_CSR_STATUS);
    info.pending = read(MODULAR_CSR_IRQ_PENDING);
    info.ack = read(MODULAR_CSR_ACK);
    info.loader_status = read(loader_status);
    info.entry = read(loader_entry);
    info.words = read(loader_words);
    if (discovered_ && info.ack != expected_ack_) {
        diagnostic_.uncertain = true;
        fail(Error::Ownership, "rediscovery detected another owner/reset");
    }
    if (!discovered_) {
        expected_ack_ = info.ack;
        sequence_ = static_cast<std::uint16_t>(info.ack >> 16);
    }
    discovered_ = true;
    needs_reset_ = needs_reset_ || (info.status & (busy | halted)) != 0 ||
        (info.pending & (bad_pending | MODULAR_CSR_IRQ_DONE)) != 0;
    // Existing hardware image is reported, never adopted as host-verified.
    return info;
}

void Runtime::metadata() {
    const auto status = read(loader_status);
    const auto entry = read(loader_entry);
    const auto count = read(loader_words);
    if (!(status & 1) || (status & 2) || entry != entry_ || count != words_) {
        sealed_ = false;
        fail(Error::Metadata, "committed image metadata mismatch");
    }
}
void Runtime::load(const std::vector<std::uint32_t>& words, std::uint32_t entry) {
    ready();
    // Validate the entire raw image before BEGIN (no instruction legality claim).
    const auto end = std::uint64_t(config_.program_base) + words.size() * 4ull;
    if (words.empty() || words.size() > config_.capacity_words || (entry & 3) != 0 ||
        entry < config_.program_base || std::uint64_t(entry) >= end || end > (1ull << 32))
        fail(Error::InvalidArgument, "empty/oversize image or invalid entry/window");
    owner();
    idle(false);
    sealed_ = false;
    write(loader_command, 0); // BEGIN invalidates the previous image.
    if (read(loader_status) & 1) fail(Error::Metadata, "BEGIN did not unseal image");
    for (std::size_t i = 0; i < words.size(); ++i) {
        checkedWrite(stage_address, static_cast<std::uint32_t>(config_.program_base + i * 4ull));
        checkedWrite(stage_data, words[i]);
        write(loader_command, 1);
    }
    checkedWrite(stage_address, entry);
    checkedWrite(stage_count, static_cast<std::uint32_t>(words.size()));
    write(loader_command, 2);
    entry_ = entry;
    words_ = static_cast<std::uint32_t>(words.size());
    metadata();
    sealed_ = true;
}

std::uint16_t Runtime::command(std::uint32_t opcode) {
    owner();
    sequenceAvailable();
    const auto seq = static_cast<std::uint16_t>(sequence_ + 1);
    sequence_ = seq; // Never reuse a sequence, including after ambiguity.
    write(MODULAR_CSR_COMMAND, (std::uint32_t(seq) << 16) | opcode);
    const auto ack = read(MODULAR_CSR_ACK);
    if ((ack >> 16) != seq || (ack & 0xfffc) != 0) {
        diagnostic_.uncertain = true;
        sealed_ = false;
        fail(Error::AckMismatch, "command ACK sequence/reserved bits mismatch");
    }
    expected_ack_ = ack;
    if ((ack & 3) != MODULAR_CSR_OK) {
        needs_reset_ = true;
        fail(Error::CommandRejected, "command logical ACK rejected");
    }
    return seq;
}

void Runtime::start(std::uint32_t active_mask) {
    ready();
    if (active_mask == 0 || active_mask > 15) fail(Error::InvalidArgument, "active mask must be 1..15");
    owner();
    sequenceAvailable();
    idle(false);
    if (needs_reset_ || (diagnostic_.status & halted) ||
        (diagnostic_.pending & MODULAR_CSR_IRQ_DONE))
        fail(Error::NeedsReset, "explicit idle softReset required between launches");
    if (!sealed_) fail(Error::NoImage, "load and verify an image before execution");
    metadata();
    checkedWrite(MODULAR_CSR_PC_LO, entry_);
    checkedWrite(MODULAR_CSR_PC_HI, 0);
    checkedWrite(MODULAR_CSR_WORK, active_mask);
    checkedWrite(MODULAR_CSR_ENABLE, 1);
    // Never W1C a pending fault/rejection as an implicit recovery action.
    idle(false);
    write(MODULAR_CSR_IRQ_PENDING, 0x0f);
    if (read(MODULAR_CSR_IRQ_PENDING) != 0) fail(Error::Rejected, "pending events survived prelaunch clear");
    needs_reset_ = true;
    command(MODULAR_CSR_CMD_START);
    running_ = true;
}

Completion Runtime::wait() {
    ready();
    if (!running_) fail(Error::NotRunning, "no accepted launch to wait for");
    for (std::uint32_t i = 0; i < config_.poll_budget; ++i) {
        const auto first = read(MODULAR_CSR_STATUS);
        const auto pending = read(MODULAR_CSR_IRQ_PENDING);
        const auto status = read(MODULAR_CSR_STATUS);
        // STATUS and PENDING are separate transactions, not an atomic tuple.
        if (first != status) continue;
        const bool done = (pending & MODULAR_CSR_IRQ_DONE) != 0;
        const bool fault = (pending & MODULAR_CSR_IRQ_FAULT) != 0;
        if (((status & (busy | halted)) == (busy | halted)) ||
            (done && (fault || (status & busy) || !(status & halted)))) {
            running_ = false;
            fail(Error::ContradictoryTerminal, "inconsistent terminal status/events");
        }
        if (fault) {
            running_ = false;
            fail(Error::Fault, "engine fault (halted is not required)");
        }
        if (pending & MODULAR_CSR_IRQ_REJECTED) {
            running_ = false;
            fail(Error::Rejected, "engine/CSR rejection");
        }
        if (done) {
            running_ = false;
            return {status, pending, i + 1};
        }
    }
    // Read-only diagnostic; no SNAPSHOT/reset/W1C or cancellation on timeout.
    owner();
    fail(Error::Timeout, "poll read budget exhausted; operation may still be outstanding");
}

void Runtime::softReset() {
    ready();
    owner();
    sequenceAvailable();
    idle(true); // Explicit recovery may clear sticky faults, never while busy.
    command(MODULAR_CSR_CMD_SOFTRESET);
    running_ = false;
    needs_reset_ = false;
    const auto status = read(MODULAR_CSR_STATUS);
    const auto pending = read(MODULAR_CSR_IRQ_PENDING);
    if ((status & 7) || (pending & (bad_pending | MODULAR_CSR_IRQ_DONE))) {
        needs_reset_ = true;
        fail(Error::NeedsReset, "soft reset did not reach clean disabled idle");
    }
}

Snapshot Runtime::snapshot() {
    ready();
    const auto seq = command(MODULAR_CSR_CMD_SNAPSHOT);
    const auto before = read(MODULAR_CSR_SNAP_SEQ);
    const auto lo = read(MODULAR_CSR_SNAP_LO);
    const auto hi = read(MODULAR_CSR_SNAP_HI);
    const auto after = read(MODULAR_CSR_SNAP_SEQ);
    if (before != seq || after != seq) {
        diagnostic_.uncertain = true;
        fail(Error::SnapshotMismatch, "snapshot sequence changed or does not match command");
    }
    return {(std::uint64_t(hi) << 32) | lo, seq};
}
} // namespace modular_runtime