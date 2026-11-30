#include "modular_linux_transport.h"

#include <atomic>
#include <cerrno>
#include <climits>
#include <csignal>
#include <fcntl.h>
#include <limits>
#include <poll.h>
#include <stdexcept>
#include <system_error>
#include <sys/mman.h>
#include <sys/socket.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

namespace modular_linux {
namespace {
constexpr std::uint8_t failure = 3;
static_assert(sizeof(off_t) >= 8, "compile with 64-bit file offsets");

[[noreturn]] void systemFailure(const char* message) {
    throw std::system_error(errno, std::generic_category(), message);
}

void validate(Mapping m) {
    const long page = ::sysconf(_SC_PAGESIZE);
    if (page <= 0) throw std::runtime_error("page size unavailable");
    const auto max_offset = static_cast<std::uint64_t>(std::numeric_limits<off_t>::max());
    if (m.bytes < 4 || (m.bytes & 3) || (m.bus_base & 3) ||
        m.offset % static_cast<std::uint64_t>(page) != 0 ||
        m.offset > max_offset || m.bytes - 1 > max_offset - m.offset ||
        m.bytes - 1 > std::numeric_limits<std::uint64_t>::max() - m.bus_base)
        throw std::invalid_argument("invalid mapping extent, alignment or file offset");
}

bool validAddress(Mapping m, std::uint64_t address) noexcept {
    return (address & 3) == 0 && address >= m.bus_base &&
        address - m.bus_base <= m.bytes - 4;
}

void barrier() noexcept {
#if defined(__aarch64__)
    __asm__ __volatile__("dsb sy" ::: "memory");
#else
    // Host-test/other-architecture fallback; not a device-memory attribute fix.
    std::atomic_thread_fence(std::memory_order_seq_cst);
#endif
}

struct Request {
    std::uint64_t sequence, address;
    std::uint32_t operation, data, strobes, reserved;
};
struct Response {
    std::uint64_t sequence;
    std::uint32_t data, error;
};
static_assert(sizeof(Request) == 32 && sizeof(Response) == 16, "fixed local IPC layout");

void busFault(int) { ::_exit(120); } // async-signal-safe; no recovery/longjmp

[[noreturn]] void workerLoop(int socket, BlockingMmioAccess& mmio) noexcept {
    struct sigaction action {};
    action.sa_handler = busFault;
    ::sigemptyset(&action.sa_mask);
    if (::sigaction(SIGBUS, &action, nullptr) != 0 ||
        ::sigaction(SIGSEGV, &action, nullptr) != 0) ::_exit(121);
    sigset_t faults;
    ::sigemptyset(&faults);
    ::sigaddset(&faults, SIGBUS);
    ::sigaddset(&faults, SIGSEGV);
    if (::sigprocmask(SIG_UNBLOCK, &faults, nullptr) != 0) ::_exit(121);
    std::uint64_t previous = 0;
    for (;;) {
        Request request {};
        const auto n = ::recv(socket, &request, sizeof(request), MSG_TRUNC);
        if (n < 0 && errno == EINTR) continue;
        if (n == 0) ::_exit(0); // idle peer closed; no pending request to execute
        if (n != static_cast<ssize_t>(sizeof(request)) ||
            previous == std::numeric_limits<std::uint64_t>::max() ||
            request.sequence != previous + 1 || request.operation > 1 ||
            request.reserved != 0 || request.strobes > 15) ::_exit(122);
        previous = request.sequence;
        modular_runtime::Read32 result {};
        if (request.operation == 1)
            result.error = mmio.write32(request.address, request.data,
                                       static_cast<std::uint8_t>(request.strobes));
        else
            result = mmio.read32(request.address);
        const Response response {request.sequence, result.data, result.error};
        ssize_t sent;
        do {
            sent = ::send(socket, &response, sizeof(response), MSG_NOSIGNAL);
        } while (sent < 0 && errno == EINTR);
        if (sent != static_cast<ssize_t>(sizeof(response))) ::_exit(123);
    }
}

bool nowNs(std::uint64_t& value) noexcept {
    struct timespec ts {};
    if (::clock_gettime(CLOCK_MONOTONIC, &ts) != 0 || ts.tv_sec < 0) return false;
    value = static_cast<std::uint64_t>(ts.tv_sec) * 1000000000ull +
        static_cast<std::uint64_t>(ts.tv_nsec);
    return true;
}

// All waits share ONE deadline, including EINTR/EAGAIN retries.
bool waitReady(int fd, short events, std::uint64_t deadline) noexcept {
    for (;;) {
        std::uint64_t now;
        if (!nowNs(now) || now >= deadline) return false;
        const auto milliseconds = (deadline - now + 999999) / 1000000;
        struct pollfd pfd {fd, events, 0};
        const int rc = ::poll(&pfd, 1, static_cast<int>(milliseconds));
        if (rc < 0 && errno == EINTR) continue;
        if (rc <= 0 || (pfd.revents & (POLLERR | POLLNVAL))) return false;
        // POLLIN can accompany HUP: drain the final response if present.
        return (pfd.revents & events) != 0 && nowNs(now) && now < deadline;
    }
}
} // namespace

BlockingMmioAccess::BlockingMmioAccess(int fd, Mapping mapping)
    : mapping_(mapping), memory_(MAP_FAILED) {
    validate(mapping);
    // Borrow the input, duplicate CLOEXEC, never open any path. mmap retains its
    // own backing reference after this duplicate is closed.
    const int owned = ::fcntl(fd, F_DUPFD_CLOEXEC, 0);
    if (owned < 0) systemFailure("duplicate mapping fd");
    memory_ = ::mmap(nullptr, mapping.bytes, PROT_READ | PROT_WRITE, MAP_SHARED,
                     owned, static_cast<off_t>(mapping.offset));
    const int saved = errno;
    ::close(owned);
    if (memory_ == MAP_FAILED) {
        errno = saved;
        systemFailure("map supplied fd");
    }
}

BlockingMmioAccess::~BlockingMmioAccess() {
    ::munmap(memory_, mapping_.bytes);
}

modular_runtime::Read32 BlockingMmioAccess::read32(std::uint64_t address) noexcept {
    if (!validAddress(mapping_, address)) return {0, failure};
    auto* word = reinterpret_cast<volatile std::uint32_t*>(
        static_cast<unsigned char*>(memory_) + (address - mapping_.bus_base));
    barrier();
    const std::uint32_t value = *word;
    barrier();
    return {value, 0};
}

std::uint8_t BlockingMmioAccess::write32(std::uint64_t address, std::uint32_t value,
                                       std::uint8_t strobes) noexcept {
    if (strobes != 15 || !validAddress(mapping_, address)) return failure;
    auto* word = reinterpret_cast<volatile std::uint32_t*>(
        static_cast<unsigned char*>(memory_) + (address - mapping_.bus_base));
    barrier();
    *word = value;
    barrier();
    return 0;
}

SupervisedTransport::SupervisedTransport(int fd, Mapping mapping, unsigned timeout_ms)
    : mapping_(mapping), timeout_ms_(timeout_ms) {
    if (timeout_ms < 1 || timeout_ms > 1000)
        throw std::invalid_argument("timeout must be 1..1000 ms");
    BlockingMmioAccess mmio(fd, mapping);
    int sockets[2];
    if (::socketpair(AF_UNIX, SOCK_SEQPACKET | SOCK_CLOEXEC, 0, sockets) != 0)
        systemFailure("create supervisor sockets");
    const int flags = ::fcntl(sockets[0], F_GETFL);
    if (flags < 0 || ::fcntl(sockets[0], F_SETFL, flags | O_NONBLOCK) < 0) {
        const int saved = errno;
        ::close(sockets[0]); ::close(sockets[1]);
        errno = saved;
        systemFailure("nonblocking supervisor socket");
    }
    worker_ = ::fork();
    if (worker_ < 0) {
        const int saved = errno;
        ::close(sockets[0]); ::close(sockets[1]);
        errno = saved;
        systemFailure("fork MMIO worker");
    }
    if (worker_ == 0) {
        ::close(sockets[0]);
        ::close(fd); // child needs only the inherited mapping, not caller's fd
        workerLoop(sockets[1], mmio);
    }
    ::close(sockets[1]);
    socket_ = sockets[0];
    // Only the child keeps the mapping. No parent MMIO access can hang read32.
}

SupervisedTransport::~SupervisedTransport() {
    if (socket_ >= 0) ::close(socket_);
    if (worker_ > 0) {
        int status;
        (void)::waitpid(worker_, &status, WNOHANG); // one attempt, NEVER wait/kill
    }
}

modular_runtime::Read32 SupervisedTransport::poison() noexcept {
    uncertain_ = true;
    outstanding_ = true; // conservative: EOF/death is NOT proof of bus drainage
    return {0, failure};
}

modular_runtime::Read32 SupervisedTransport::transact(std::uint64_t address,
        std::uint32_t value, std::uint8_t strobes, bool write) noexcept {
    if (uncertain_) return {0, failure};
    if (!validAddress(mapping_, address) || (write && strobes != 15)) return {0, failure};
    if (sequence_ == std::numeric_limits<std::uint64_t>::max()) return poison();
    std::uint64_t now;
    if (!nowNs(now)) return poison();
    const auto deadline = now + static_cast<std::uint64_t>(timeout_ms_) * 1000000;
    const Request request {++sequence_, address, write ? 1u : 0u, value, strobes, 0};
    for (;;) {
        if (!waitReady(socket_, POLLOUT, deadline)) return poison();
        const auto n = ::send(socket_, &request, sizeof(request), MSG_DONTWAIT | MSG_NOSIGNAL);
        if (n < 0 && (errno == EAGAIN || errno == EWOULDBLOCK || errno == EINTR)) continue;
        if (n != static_cast<ssize_t>(sizeof(request))) return poison();
        break;
    }
    for (;;) {
        if (!waitReady(socket_, POLLIN, deadline)) return poison();
        Response response {};
        const auto n = ::recv(socket_, &response, sizeof(response), MSG_DONTWAIT | MSG_TRUNC);
        if (n < 0 && (errno == EAGAIN || errno == EWOULDBLOCK || errno == EINTR)) continue;
        if (n != static_cast<ssize_t>(sizeof(response)) ||
            response.sequence != request.sequence || response.error != 0) return poison();
        if (!nowNs(now) || now >= deadline) return poison();
        return {response.data, 0};
    }
}

modular_runtime::Read32 SupervisedTransport::read32(std::uint64_t address) noexcept {
    return transact(address, 0, 15, false);
}

std::uint8_t SupervisedTransport::write32(std::uint64_t address, std::uint32_t value,
                                        std::uint8_t strobes) noexcept {
    return transact(address, value, strobes, true).error;
}
} // namespace modular_linux
