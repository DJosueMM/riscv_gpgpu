#include "modular_linux_transport.h"

#include <array>
#include <charconv>
#include <climits>
#include <cstdio>
#include <cstring>
#include <limits>
#include <stdexcept>
#include <string_view>

namespace {
// Defence against future changes to discover(): never forward a write to MMIO.
class ReadOnly final : public modular_runtime::Transport {
public:
    ReadOnly(modular_linux::SupervisedTransport& transport, std::uint64_t base)
        : transport_(transport), base_(base) {}
    modular_runtime::Read32 read32(std::uint64_t address) noexcept override {
        const auto result = transport_.read32(address);
        const std::array<std::uint32_t, 4> offsets {0, 4, 8, 0x100};
        for (std::size_t i = 0; i < offsets.size(); ++i) {
            if (address == base_ + offsets[i] && result.error == 0) {
                identity_[i] = result.data;
                valid_ |= 1u << i;
            }
        }
        return result;
    }
    // Report already-returned values; never issue diagnostic follow-up reads.
    void printIdentity() const noexcept {
        std::printf(",\"identity_valid_mask\":%u,\"observed_id\":%u,"
                    "\"observed_version\":%u,\"observed_capabilities\":%u,"
                    "\"observed_loader_id\":%u", valid_, identity_[0], identity_[1],
                    identity_[2], identity_[3]);
    }
    std::uint8_t write32(std::uint64_t, std::uint32_t, std::uint8_t) noexcept override {
        return 3;
    }
    bool mayHaveOutstanding() const noexcept override { return transport_.mayHaveOutstanding(); }
private:
    modular_linux::SupervisedTransport& transport_;
    std::uint64_t base_;
    std::array<std::uint32_t, 4> identity_ {};
    unsigned valid_ = 0;
};

std::uint64_t number(std::string_view text) {
    int base = 10;
    if (text.size() > 2 && text.substr(0, 2) == "0x") {
        base = 16;
        text.remove_prefix(2);
    }
    std::uint64_t result = 0;
    const auto parsed = std::from_chars(text.data(), text.data() + text.size(), result, base);
    if (text.empty() || parsed.ec != std::errc{} || parsed.ptr != text.data() + text.size())
        throw std::invalid_argument("invalid unsigned decimal/0x integer");
    return result;
}
void usage() {
    std::fputs("Usage: modular_csr_probe --fd N --offset N --bytes N --base N --timeout-ms N\n"
               "No device opens, writes, resets, loads or launches. External ownership,\n"
               "safe mapping and known compatible image required BEFORE invocation.\n"
               "Exit 0 identifies CSRs only, not hardware approval or DDR validation.\n", stderr);
}
} // namespace

int main(int argc, char** argv) {
    if (argc == 2 && std::strcmp(argv[1], "--help") == 0) { usage(); return 0; }
    std::array<std::uint64_t, 5> values {};
    const std::array<std::string_view, 5> names {
        "--fd", "--offset", "--bytes", "--base", "--timeout-ms"};
    try {
        unsigned seen = 0;
        if (argc != 11) throw std::invalid_argument("all five explicit options required");
        for (int i = 1; i < argc; i += 2) {
            std::size_t index = 0;
            while (index < names.size() && names[index] != argv[i]) ++index;
            if (index == names.size() || (seen & (1u << index)))
                throw std::invalid_argument("unknown or duplicate option");
            values[index] = number(argv[i + 1]);
            seen |= 1u << index;
        }
        if (seen != 31 || values[0] > INT_MAX || values[2] != 0x10000 ||
            (values[3] & 0xffff) || values[3] > UINT64_MAX - 0xffff ||
            values[4] == 0 || values[4] > 1000)
            throw std::invalid_argument("invalid fd, 64KiB aperture, base or deadline");
    } catch (const std::exception& e) {
        std::fprintf(stderr, "Argument error: %s\n", e.what());
        usage();
        return 2;
    }
    try {
        modular_linux::SupervisedTransport transport(static_cast<int>(values[0]),
            {values[1], static_cast<std::size_t>(values[2]), values[3]},
            static_cast<unsigned>(values[4]));
        ReadOnly reads(transport, values[3]);
        modular_runtime::Runtime runtime(reads, values[3]);
        try {
            const auto d = runtime.discover();
            std::printf("{\"result\":\"CSR_IDENTITY_MATCH\",\"runtime_approval\":false,"
                        "\"id\":%u,\"version\":%u,\"capabilities\":%u,\"loader_id\":%u,"
                        "\"status\":%u,\"pending\":%u,\"ack\":%u,"
                        "\"loader_status\":%u,\"entry\":%u,\"words\":%u,"
                        "\"worker_pid\":%ld,\"uncertain\":false,\"may_have_outstanding\":false}\n",
                        d.id, d.version, d.capabilities, d.loader_id, d.status, d.pending,
                        d.ack, d.loader_status, d.entry, d.words,
                        static_cast<long>(transport.workerPid()));
            return 0;
        } catch (const modular_runtime::RuntimeError& e) {
            const auto& d = e.diagnostic();
            std::fprintf(stderr, "Discovery failed: %s; do not retry/reset after uncertainty\n", e.what());
            std::printf("{\"result\":\"DISCOVERY_FAILED\",\"runtime_approval\":false,"
                        "\"error_code\":%d,\"last_address\":%llu,\"transport_error\":%u,"
                        "\"worker_pid\":%ld,\"uncertain\":%s,\"may_have_outstanding\":%s",
                        static_cast<int>(e.code()), static_cast<unsigned long long>(d.last_address),
                        static_cast<unsigned>(d.transport_error), static_cast<long>(transport.workerPid()),
                        d.uncertain ? "true" : "false", d.may_have_outstanding ? "true" : "false");
            reads.printIdentity();
            std::puts("}");
            return 3;
        }
    } catch (const std::exception& e) {
        std::fprintf(stderr, "Construction failed (no discovery): %s\n", e.what());
        return 4;
    }
}