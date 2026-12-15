#include "lol/store/session_lock.hpp"

#include "lol/store/process.hpp"

#include <fcntl.h>
#include <sys/file.h>
#include <sys/stat.h>
#include <unistd.h>

#include <cerrno>
#include <cstring>
#include <format>
#include <fstream>
#include <string>
#include <utility>

namespace lol::store {

namespace fs = std::filesystem;

namespace {

// An fd closed on every exit path of acquire(), unless handed over.
class Fd {
public:
    explicit Fd(int fd) : fd_(fd) {}

    Fd(const Fd&) = delete;
    Fd& operator=(const Fd&) = delete;
    Fd(Fd&&) = delete;
    Fd& operator=(Fd&&) = delete;

    ~Fd() {
        if (fd_ >= 0) {
            ::close(fd_);
        }
    }

    [[nodiscard]] int get() const { return fd_; }

    [[nodiscard]] int release() { return std::exchange(fd_, -1); }

private:
    int fd_;
};

std::string holder_of(const fs::path& path) {
    std::ifstream in(path);
    long long pid = 0;
    if (in >> pid) {
        return std::format("pid {}", pid);
    }
    return "another process";
}

std::string errno_text() {
    return std::strerror(errno); // NOLINT(concurrency-mt-unsafe): message text only
}

} // namespace

SessionLock::SessionLock(fs::path path, int fd) : path_(std::move(path)), fd_(fd) {
}

SessionLock::SessionLock(SessionLock&& other) noexcept
    : path_(std::move(other.path_)), fd_(std::exchange(other.fd_, -1)) {
}

SessionLock::~SessionLock() {
    if (fd_ < 0) {
        return;
    }
    // Unlink while still holding the flock, then close: a waiter that opened the old inode sees
    // it unlinked after it gets the lock and retries on a fresh file.
    ::unlink(path_.c_str());
    ::close(fd_);
}

Result<SessionLock> SessionLock::acquire(const fs::path& locks_dir, std::int64_t session_id) {
    std::error_code ec;
    fs::create_directories(locks_dir, ec);
    if (ec) {
        return fail(Code::io,
                    std::format("cannot create {}: {}", locks_dir.string(), ec.message()));
    }
    const fs::path path = locks_dir / std::format("{}.lock", session_id);
    for (;;) {
        Fd fd(::open(path.c_str(), O_RDWR | O_CREAT | O_CLOEXEC, 0600));
        if (fd.get() < 0) {
            return fail(Code::io, std::format("cannot open {}: {}", path.string(), errno_text()));
        }
        if (::flock(fd.get(), LOCK_EX | LOCK_NB) != 0) {
            if (errno != EWOULDBLOCK) {
                return fail(Code::io,
                            std::format("cannot lock {}: {}", path.string(), errno_text()));
            }
            return fail(Code::locked,
                        std::format("session {} is live in {}", session_id, holder_of(path)));
        }
        // The holder we raced may have unlinked this inode just before we locked it: only a lock
        // on the file the path names now counts.
        struct stat held{};
        struct stat named{};
        if (::fstat(fd.get(), &held) != 0) {
            return fail(Code::io, std::format("cannot stat {}: {}", path.string(), errno_text()));
        }
        if (::stat(path.c_str(), &named) != 0 || held.st_ino != named.st_ino ||
            held.st_dev != named.st_dev) {
            continue;
        }
        const ProcessId me = self();
        const std::string body = std::format("{} {}\n", me.pid, me.start);
        if (::ftruncate(fd.get(), 0) != 0 ||
            ::pwrite(fd.get(), body.data(), body.size(), 0) != static_cast<ssize_t>(body.size())) {
            return fail(Code::io, std::format("cannot write {}: {}", path.string(), errno_text()));
        }
        return SessionLock(path, fd.release());
    }
}

} // namespace lol::store
