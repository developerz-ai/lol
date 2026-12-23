#include "lol/store/session_lock.hpp"

#include "lol/config/private_dir.hpp"
#include "lol/store/process.hpp"

#include <fcntl.h>
#include <sys/file.h>
#include <sys/stat.h>
#include <unistd.h>

#include <cerrno>
#include <chrono>
#include <cstdint>
#include <cstring>
#include <format>
#include <fstream>
#include <string>
#include <thread>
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

enum class Taken : std::uint8_t { yes, held, probed, failed };

// LOCK_EX on `fd` now or soon: another lol's held() takes the lock shared for a moment, and must
// not make a free session look live. A shared lock tells the two apart: only a holder refuses it. A
// holder gets 50 ms to let go; a probe on a busy machine, which may sleep with the lock, 5 s.
Taken lock_soon(int fd) {
    using std::chrono::steady_clock;
    const auto start = steady_clock::now();
    for (;;) {
        if (::flock(fd, LOCK_EX | LOCK_NB) == 0) {
            return Taken::yes;
        }
        if (errno != EWOULDBLOCK) {
            return Taken::failed;
        }
        const bool probed = ::flock(fd, LOCK_SH | LOCK_NB) == 0;
        if (probed) {
            (void)::flock(fd, LOCK_UN);
        }
        if (steady_clock::now() - start >= std::chrono::milliseconds{probed ? 5000 : 50}) {
            return probed ? Taken::probed : Taken::held;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds{2});
    }
}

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
    if (const auto ec = config::create_private_dir(locks_dir)) {
        return fail(Code::io,
                    std::format("cannot create {}: {}", locks_dir.string(), ec.message()));
    }
    const fs::path path = locks_dir / std::format("{}.lock", session_id);
    for (;;) {
        Fd fd(::open(path.c_str(), O_RDWR | O_CREAT | O_CLOEXEC, 0600));
        if (fd.get() < 0) {
            return fail(Code::io, std::format("cannot open {}: {}", path.string(), errno_text()));
        }
        switch (lock_soon(fd.get())) {
        case Taken::yes:
            break;
        case Taken::held:
            return fail(Code::locked,
                        std::format("session {} is live in {}", session_id, holder_of(path)));
        case Taken::probed:
            return fail(Code::io,
                        std::format("cannot lock {}: another lol has been looking at it for 5 s. "
                                    "Try again",
                                    path.string()));
        case Taken::failed:
            return fail(Code::io, std::format("cannot lock {}: {}", path.string(), errno_text()));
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

bool SessionLock::held_by_me(const fs::path& locks_dir, std::int64_t session_id) {
    const fs::path path = locks_dir / std::format("{}.lock", session_id);
    std::ifstream in(path);
    pid_t pid = 0;
    return static_cast<bool>(in >> pid) && pid == ::getpid();
}

bool SessionLock::held(const fs::path& locks_dir, std::int64_t session_id) {
    const fs::path path = locks_dir / std::format("{}.lock", session_id);
    const Fd fd(::open(path.c_str(), O_RDONLY | O_CLOEXEC));
    if (fd.get() < 0) {
        // No file: nobody holds it. Any other failure (EMFILE, EACCES) is a doubt, and a doubt
        // never lets retention delete a session.
        return errno != ENOENT;
    }
    if (::flock(fd.get(), LOCK_SH | LOCK_NB) != 0) {
        // Busy is a live holder; any other failure is treated as live too, so a doubt never
        // deletes a session.
        return true;
    }
    (void)::flock(fd.get(), LOCK_UN); // closing drops it anyway; the unlock only shortens it
    return false;
}

} // namespace lol::store
