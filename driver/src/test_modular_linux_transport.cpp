#include "modular_linux_transport.h"

#include <cerrno>
#include <chrono>
#include <csignal>
#include <cstdlib>
#include <dirent.h>
#include <fcntl.h>
#include <iostream>
#include <limits>
#include <memory>
#include <stdexcept>
#include <sys/mman.h>
#include <sys/time.h>
#include <sys/wait.h>
#include <time.h>
#include <type_traits>
#include <unistd.h>

using modular_linux::BlockingMmioAccess;
using modular_linux::Mapping;
using modular_linux::SupervisedTransport;
namespace {
unsigned checks = 0, cases = 0;
void check(bool condition, const char* text, int line) {
    ++checks;
    if (!condition) {
        std::cerr << "FAIL line " << line << ": " << text << '\n';
        std::exit(1);
    }
}
#define CHECK(x) check(bool(x), #x, __LINE__)

static_assert(!std::is_base_of<modular_runtime::Transport, BlockingMmioAccess>::value,
              "raw MMIO must never be accepted by Runtime");
static_assert(std::is_base_of<modular_runtime::Transport, SupervisedTransport>::value,
              "supervisor must use exact existing virtual interface");
static_assert(!std::is_copy_constructible<BlockingMmioAccess>::value, "single owner");
static_assert(!std::is_move_constructible<SupervisedTransport>::value, "single owner");
static_assert(noexcept(std::declval<SupervisedTransport&>().read32(0)), "noexcept");

using Clock = std::chrono::steady_clock;
volatile sig_atomic_t interrupts = 0;
void interruptPoll(int) { ++interrupts; }

struct File {
    int fd;
    std::size_t page;
    File() : fd(::memfd_create("modular-linux-transport-test", MFD_CLOEXEC)),
             page(static_cast<std::size_t>(::sysconf(_SC_PAGESIZE))) {
        CHECK(fd >= 0);
        CHECK(page >= 4);
        CHECK(::ftruncate(fd, static_cast<off_t>(page * 2)) == 0);
    }
    ~File() { if (fd >= 0) ::close(fd); }
    File(const File&) = delete;
    File& operator=(const File&) = delete;
    std::uint32_t get(std::size_t offset) {
        std::uint32_t value = 0;
        CHECK(::pread(fd, &value, sizeof(value), static_cast<off_t>(offset)) == sizeof(value));
        return value;
    }
    void put(std::size_t offset, std::uint32_t value) {
        CHECK(::pwrite(fd, &value, sizeof(value), static_cast<off_t>(offset)) == sizeof(value));
    }
};

template<class F> void rejects(F operation) {
    bool rejected = false;
    try { operation(); }
    catch (const std::exception&) { rejected = true; }
    CHECK(rejected);
}

// Test-only explicit lifecycle observer. Production destructor never does this.
void reap(pid_t pid) {
    const auto deadline = Clock::now() + std::chrono::seconds(3);
    for (;;) {
        int status = 0;
        const auto rc = ::waitpid(pid, &status, WNOHANG);
        if (rc == pid) { CHECK(WIFEXITED(status)); return; }
        if (rc < 0 && errno == ECHILD) { CHECK(true); return; } // already reaped
        if ((rc != 0 && !(rc < 0 && errno == EINTR)) || Clock::now() >= deadline)
            CHECK(false);
        const struct timespec interval {0, 1000000};
        ::nanosleep(&interval, nullptr);
    }
}

void stopWorker(pid_t pid) {
    CHECK(::kill(pid, SIGSTOP) == 0);
    int status = 0;
    pid_t rc;
    do { rc = ::waitpid(pid, &status, WUNTRACED); } while (rc < 0 && errno == EINTR);
    CHECK(rc == pid && WIFSTOPPED(status));
}

unsigned descriptorCount() {
    DIR* dir = ::opendir("/proc/self/fd");
    CHECK(dir != nullptr);
    unsigned count = 0;
    while (const auto* entry = ::readdir(dir))
        if (entry->d_name[0] != '.') ++count;
    ::closedir(dir);
    return count;
}

void validation() {
    ++cases;
    File file;
    const Mapping good {0, file.page, 0x100000000ull};
    const auto before = descriptorCount();
    rejects([&] { BlockingMmioAccess m(-1, good); });
    for (const Mapping bad : {
            Mapping{1, file.page, 0}, Mapping{0, 0, 0}, Mapping{0, 3, 0},
            Mapping{0, 6, 0}, Mapping{0, 4, 2},
            Mapping{0, 8, std::numeric_limits<std::uint64_t>::max() - 3},
            Mapping{1ull << 63, 4, 0},
            Mapping{(1ull << 63) - file.page, file.page * 2, 0}})
        rejects([&] { BlockingMmioAccess m(file.fd, bad); });
    rejects([&] { SupervisedTransport m(file.fd, good, 0); });
    rejects([&] { SupervisedTransport m(file.fd, good, 1001); });
    // Reopen ONLY our anonymous ordinary file read-only; never a device path.
    const std::string path = "/proc/self/fd/" + std::to_string(file.fd);
    const int readonly = ::open(path.c_str(), O_RDONLY | O_CLOEXEC);
    CHECK(readonly >= 0);
    rejects([&] { BlockingMmioAccess m(readonly, good); });
    ::close(readonly);
    const int closed = ::fcntl(file.fd, F_DUPFD_CLOEXEC, 0);
    CHECK(closed >= 0);
    ::close(closed);
    rejects([&] { SupervisedTransport m(closed, good, 100); });
    CHECK(descriptorCount() == before);
}

void rawMapping() {
    ++cases;
    File file;
    const auto base = 0x123450000ull;
    file.put(0, 0x77777777);
    file.put(file.page, 0x12345678);
    {
        BlockingMmioAccess m(file.fd, {file.page, file.page, base});
        CHECK(m.read32(base).data == 0x12345678);
        CHECK(m.write32(base + file.page - 4, 0xabcdef01) == 0);
        CHECK(m.read32(base + file.page - 4).data == 0xabcdef01);
        for (const auto address : {base - 4, base + 1, base + file.page,
                                   base & 0xffffffffull,
                                   std::numeric_limits<unsigned long long>::max() - 3}) {
            CHECK(m.read32(address).error == 3);
            CHECK(m.write32(address, 99) == 3);
        }
        for (unsigned strobe = 0; strobe < 256; ++strobe)
            if (strobe != 15) CHECK(m.write32(base, 99, strobe) == 3);
        CHECK(file.get(file.page) == 0x12345678); // no partial-strobe RMW
        CHECK(file.get(0) == 0x77777777); // offset is not bus address
        CHECK(::fcntl(file.fd, F_GETFD) >= 0); // caller fd not consumed
    }
    // Mapping retains its backing reference without the caller's fd.
    BlockingMmioAccess retained(file.fd, {0, 4, 0});
    CHECK(::close(file.fd) == 0);
    file.fd = -1;
    CHECK(retained.write32(0, 0x99887766) == 0);
    CHECK(retained.read32(0).data == 0x99887766);
}

void edgeAddresses() {
    ++cases;
    File file;
    const auto base = std::numeric_limits<std::uint64_t>::max() - 3;
    BlockingMmioAccess m(file.fd, {0, 4, base});
    CHECK(m.write32(base, 42) == 0);
    CHECK(m.read32(base).data == 42);
    CHECK(m.read32(0).error == 3);
    CHECK(m.write32(base - 4, 7) == 3);
}

void supervisedRoundtrip() {
    ++cases;
    File file;
    const std::uint64_t base = 0x100000000ull;
    const auto before = descriptorCount();
    pid_t pid;
    {
        SupervisedTransport transport(file.fd, {file.page, file.page, base}, 1000);
        pid = transport.workerPid();
        CHECK(pid > 0);
        modular_runtime::Transport& interface = transport;
        for (std::uint32_t i = 0; i < 32; ++i) {
            CHECK(interface.write32(base + i * 4, i ^ 0xaabbccdd) == 0);
            const auto value = interface.read32(base + i * 4);
            CHECK(value.error == 0 && value.data == (i ^ 0xaabbccdd));
        }
        for (const std::uint64_t address : {base - 4, base + 2, base + file.page,
                                           std::uint64_t{0}}) {
            CHECK(interface.read32(address).error == 3);
            CHECK(interface.write32(address, 11) == 3);
        }
        for (unsigned strobe = 0; strobe < 256; ++strobe)
            if (strobe != 15) CHECK(interface.write32(base, 99, strobe) == 3);
        CHECK(!transport.uncertain() && !transport.mayHaveOutstanding());
        CHECK(interface.read32(base).data == 0xaabbccdd);
        CHECK(file.get(file.page) == 0xaabbccdd);
        CHECK(::fcntl(file.fd, F_GETFD) >= 0);
    }
    reap(pid);
    CHECK(descriptorCount() == before);
}

void deadlineAndNoCancellation(bool write) {
    ++cases;
    File file;
    auto transport = std::make_unique<SupervisedTransport>(file.fd, Mapping{0, 4, 0}, 30);
    const auto pid = transport->workerPid();
    stopWorker(pid); // deterministic timeout, no production callback/hook
    const auto start = Clock::now();
    const auto error = write ? transport->write32(0, 0x10203040) : transport->read32(0).error;
    const auto elapsed = Clock::now() - start;
    CHECK(error == 3);
    CHECK(elapsed >= std::chrono::milliseconds(20));
    CHECK(elapsed < std::chrono::seconds(2)); // scheduling tolerance, not RT guarantee
    CHECK(transport->uncertain() && transport->mayHaveOutstanding());
    CHECK(file.get(0) == 0);
    const auto fast = Clock::now();
    for (unsigned i = 0; i < 16; ++i) {
        CHECK(transport->write32(0, 0xffffffff) == 3);
        CHECK(transport->read32(0).error == 3);
    }
    CHECK(Clock::now() - fast < std::chrono::seconds(1));
    const auto destruction = Clock::now();
    transport.reset(); // must neither wait for nor kill stopped worker
    CHECK(Clock::now() - destruction < std::chrono::seconds(1));
    CHECK(::kill(pid, 0) == 0); // still exists
    CHECK(::kill(pid, SIGCONT) == 0); // TEST explicitly resumes; library never does
    reap(pid);
    // A queued timed-out write CAN occur after timeout AND after destruction.
    CHECK(file.get(0) == (write ? 0x10203040u : 0u));
}

void busFaultPoisons() {
    ++cases;
    File file;
    pid_t pid;
    {
        SupervisedTransport transport(file.fd, {0, file.page, 0}, 1000);
        pid = transport.workerPid();
        CHECK(::ftruncate(file.fd, 0) == 0); // ordinary mapping now raises SIGBUS
        CHECK(transport.read32(0).error == 3);
        CHECK(transport.uncertain() && transport.mayHaveOutstanding());
        CHECK(transport.write32(0, 1) == 3);
    }
    reap(pid);
}

void interruptedDeadline() {
    ++cases;
    File file;
    pid_t pid;
    {
        SupervisedTransport transport(file.fd, {0, 4, 0}, 40);
        pid = transport.workerPid();
        stopWorker(pid);
        struct sigaction action {}, old_action {};
        action.sa_handler = interruptPoll;
        ::sigemptyset(&action.sa_mask);
        CHECK(::sigaction(SIGALRM, &action, &old_action) == 0);
        struct itimerval timer {}, old_timer {};
        timer.it_value.tv_usec = timer.it_interval.tv_usec = 2000;
        CHECK(::setitimer(ITIMER_REAL, &timer, &old_timer) == 0);
        const auto start = Clock::now();
        const auto result = transport.read32(0);
        const auto elapsed = Clock::now() - start;
        CHECK(::setitimer(ITIMER_REAL, &old_timer, nullptr) == 0);
        CHECK(::sigaction(SIGALRM, &old_action, nullptr) == 0);
        CHECK(result.error == 3 && transport.mayHaveOutstanding());
        CHECK(interrupts > 0);
        CHECK(elapsed >= std::chrono::milliseconds(30));
        CHECK(elapsed < std::chrono::seconds(2));
    }
    CHECK(::kill(pid, SIGCONT) == 0);
    reap(pid);
}

void runtimeFailurePolicy() {
    ++cases;
    File file;
    pid_t pid;
    {
        SupervisedTransport transport(file.fd, {0, file.page, 0}, 30);
        pid = transport.workerPid();
        stopWorker(pid);
        modular_runtime::Runtime runtime(transport, 0);
        bool failed = false;
        try { (void)runtime.discover(); }
        catch (const modular_runtime::RuntimeError& error) {
            failed = true;
            CHECK(error.code() == modular_runtime::Error::Transport);
            CHECK(error.diagnostic().transport_error == 3);
            CHECK(error.diagnostic().uncertain);
        }
        CHECK(failed && runtime.uncertain() && transport.mayHaveOutstanding());
        failed = false;
        try { runtime.softReset(); }
        catch (const modular_runtime::RuntimeError& error) {
            failed = true;
            CHECK(error.code() == modular_runtime::Error::Uncertain);
        }
        CHECK(failed); // runtime performs no follow-up I/O/reset after failure
    }
    CHECK(::kill(pid, SIGCONT) == 0);
    reap(pid);
    CHECK(file.get(0) == 0);
}

void descriptorLifecycle() {
    ++cases;
    File file;
    const auto before = descriptorCount();
    for (unsigned i = 0; i < 12; ++i) {
        pid_t pid;
        {
            SupervisedTransport transport(file.fd, {0, 4, 0}, i == 0 ? 1 : 1000);
            pid = transport.workerPid();
            // Test constructor accepts lower bound without timing-sensitive I/O.
        }
        reap(pid);
    }
    CHECK(descriptorCount() == before);
}
} // namespace

int main() {
    validation();
    rawMapping();
    edgeAddresses();
    supervisedRoundtrip();
    deadlineAndNoCancellation(false);
    deadlineAndNoCancellation(true);
    busFaultPoisons();
    interruptedDeadline();
    runtimeFailurePolicy();
    descriptorLifecycle();
    std::cout << "PASS " << cases << " cases, " << checks << " checks\n";
}
