#include "tripole/archive.hpp"

#include <cerrno>
#include <chrono>
#include <fcntl.h>
#include <limits>
#include <linux/fs.h>
#include <stdexcept>
#include <sys/stat.h>
#include <sys/syscall.h>
#include <system_error>
#include <unistd.h>
#include <utility>

namespace tripole {
namespace {

[[noreturn]] void fail(const char* operation) {
    const int error = errno;
    throw std::system_error(error, std::generic_category(), operation);
}

// Retry interrupted operations, but never retry close() on Linux.
template <typename Operation>
int checked(const char* what, Operation operation) {
    int result;
    do {
        result = operation();
    } while (result == -1 && errno == EINTR);
    if (result == -1) fail(what);
    return result;
}

struct Descriptor {
    explicit Descriptor(int value) : fd(value) {}
    ~Descriptor() { if (fd != -1) ::close(fd); }
    Descriptor(const Descriptor&) = delete;
    Descriptor& operator=(const Descriptor&) = delete;

    void sync() const {
        checked("archive fsync", [&] { return ::fsync(fd); });
    }
    void close_checked() {
        if (::close(std::exchange(fd, -1)) == -1) fail("archive close");
    }

    int fd;
};

int directory(int parent, const char* name) {
    return checked("archive open directory", [&] {
        return ::openat(parent, name, O_DIRECTORY | O_CLOEXEC | O_NOFOLLOW | O_RDONLY);
    });
}

int new_run(const std::string& root) {
    if (root.empty() || root.find('\0') != std::string::npos)
        throw std::invalid_argument("archive requires a valid directory path");

    Descriptor parent(directory(AT_FDCWD, root.front() == '/' ? "/" : "."));
    std::size_t i = 0;
    while ((i = root.find_first_not_of('/', i)) != std::string::npos) {
        const auto next = root.find('/', i);
        const auto part = root.substr(i, next - i);
        if (::mkdirat(parent.fd, part.c_str(), 0700) == 0)
            parent.sync();
        else if (errno != EEXIST)
            fail("archive mkdir");
        Descriptor child(directory(parent.fd, part.c_str()));
        std::swap(parent.fd, child.fd);
        if (next == std::string::npos) break;
        i = next;
    }

    using namespace std::chrono;
    const auto ns = duration_cast<nanoseconds>(system_clock::now().time_since_epoch());
    const auto prefix = "run-" + std::to_string(ns.count()) + "-" +
                        std::to_string(::getpid()) + "-";
    for (unsigned suffix = 0; ; ++suffix) {
        const auto name = prefix + std::to_string(suffix);
        if (::mkdirat(parent.fd, name.c_str(), 0700) == 0) {
            parent.sync();
            return directory(parent.fd, name.c_str());
        }
        if (errno != EEXIST) fail("archive create run");
    }
}

void write_file(int dir, const char* name, const void* data, std::size_t remaining) {
    Descriptor file(checked("archive create file", [&] {
        return ::openat(dir, name, O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC, 0600);
    }));
    auto p = static_cast<const unsigned char*>(data);
    while (remaining != 0) {
        const auto n = ::write(file.fd, p, remaining);
        if (n == -1 && errno == EINTR) continue;
        if (n == -1) fail("archive write");
        if (n == 0) throw std::runtime_error("archive write stalled");
        remaining -= static_cast<std::size_t>(n);
        p += n;
    }
    file.sync();
    file.close_checked();
}

} // namespace

Archive::Archive(const std::string& root) : run_fd_(new_run(root)) {}
Archive::~Archive() { ::close(run_fd_); }

void Archive::publish(const Bytes& frame, const Report& report) {
    if (seq_ == std::numeric_limits<std::uint64_t>::max())
        throw std::overflow_error("archive sequence exhausted");

    auto number = std::to_string(++seq_);
    if (number.size() < 8) number.insert(0, 8 - number.size(), '0');
    const auto temporary = "." + number + ".tmp";
    if (::mkdirat(run_fd_, temporary.c_str(), 0700) == -1) fail("archive stage");

    try {
        Descriptor stage(directory(run_fd_, temporary.c_str()));
        try {
            if (report.exit_code == 0)
                write_file(stage.fd, "frame.trp", frame.data(), frame.size());
            const auto line = report.json + '\n';
            write_file(stage.fd, "report.json", line.data(), line.size());
            stage.sync();
            // An existing record must never be replaced, even an empty directory.
            if (::syscall(SYS_renameat2, run_fd_, temporary.c_str(), run_fd_,
                          number.c_str(), RENAME_NOREPLACE) == -1)
                fail("archive publish");
        } catch (...) {
            ::unlinkat(stage.fd, "report.json", 0);
            ::unlinkat(stage.fd, "frame.trp", 0);
            throw;
        }
    } catch (...) {
        ::unlinkat(run_fd_, temporary.c_str(), AT_REMOVEDIR);
        throw;
    }

    // After publication the reader can already see the complete record.
    // Report a failed sync to the caller, but never remove that record.
    checked("archive sync published directory", [&] { return ::fsync(run_fd_); });
}

} // namespace tripole
