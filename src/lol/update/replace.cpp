#include "lol/update/replace.hpp"

#include "lol/os/fd.hpp"
#include "lol/os/process.hpp"
#include "lol/proc/spawn.hpp"

#include <fcntl.h>
#include <poll.h>
#include <sys/file.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>

#include <algorithm>
#include <array>
#include <cctype>
#include <cerrno>
#include <charconv>
#include <chrono>
#include <csignal>
#include <cstring>
#include <format>
#include <system_error>
#include <thread>
#include <utility>

namespace lol::update {

namespace {

namespace fs = std::filesystem;

std::string errno_text(int err) {
    return std::generic_category().message(err);
}

Error io_error(std::string_view what, const fs::path& path, int err) {
    return Error{.code = Code::io,
                 .message = std::format("{} {}: {}", what, path.string(), errno_text(err)),
                 .fix = err == ENOSPC || err == EDQUOT ? "free 20 MB there, then: lol update" : ""};
}

// A program with a process group of its own, killed in the destructor with all it started, whether
// it ended or not.
class Child {
public:
    explicit Child(pid_t pid) : pid_(pid) {}

    Child(Child&&) = delete;
    Child& operator=(Child&&) = delete;
    Child(const Child&) = delete;
    Child& operator=(const Child&) = delete;

    ~Child() {
        (void)::kill(-pid_, SIGKILL);
        int status = 0;
        while (::waitpid(pid_, &status, 0) < 0 && errno == EINTR) {
        }
    }

    // Whether it exited with 0; ETIMEDOUT when it is still running at `deadline`, else the errno of
    // waitid. Not reaped here: until then its number is its group's and nobody else's.
    [[nodiscard]] std::expected<bool, int> wait(std::chrono::steady_clock::time_point deadline) {
        for (;;) {
            siginfo_t info{};
            const int rc =
                ::waitid(P_PID, static_cast<id_t>(pid_), &info, WEXITED | WNOHANG | WNOWAIT);
            if (rc == 0 && info.si_signo != 0) {
                return info.si_code == CLD_EXITED && info.si_status == 0;
            }
            if (rc < 0 && errno != EINTR) {
                return std::unexpected(errno);
            }
            if (std::chrono::steady_clock::now() >= deadline) {
                return std::unexpected(ETIMEDOUT);
            }
            std::this_thread::sleep_for(std::chrono::milliseconds{10});
        }
    }

private:
    pid_t pid_;
};

Error smoke_error(const fs::path& binary, std::string_view why) {
    return Error{.code = Code::smoke_failed,
                 .message = std::format(
                     "the downloaded binary failed its smoke test ({}): {}", binary.string(), why),
                 .fix = "report it at https://github.com/developerz-ai/lol/issues"};
}

// The path as one word of a shell line: as it is when nothing in it needs quotes.
std::string shell_word(const std::string& path) {
    const bool plain = std::ranges::all_of(path, [](char c) {
        return std::isalnum(static_cast<unsigned char>(c)) != 0 ||
               std::string_view{"/._-"}.contains(c);
    });
    if (plain) {
        return path;
    }
    std::string quoted = "'";
    for (const char c : path) {
        quoted += c == '\'' ? std::string{R"('\'')"} : std::string(1, c);
    }
    return quoted + "'";
}

constexpr std::string_view kStagePrefix = ".lol.update.";
// Beside the binary: whoever may replace that may write here, and a lock on NFS needs a file that
// is open for writing. One that a killed update left is taken by the next one.
constexpr std::string_view kLock = ".lol.update.lock";

std::expected<os::Fd, Error> lock_file(const fs::path& path) {
    for (;;) {
        os::Fd fd{::open(path.c_str(), O_RDWR | O_CREAT | O_CLOEXEC | O_NOFOLLOW, 0600)};
        if (!fd) {
            return std::unexpected(io_error("cannot open", path, errno));
        }
        while (::flock(fd.get(), LOCK_EX) != 0) {
            if (errno != EINTR) {
                return std::unexpected(io_error("cannot lock", path, errno));
            }
        }
        struct stat st{};
        if (::fstat(fd.get(), &st) != 0 && errno != ESTALE) {
            return std::unexpected(io_error("cannot look at", path, errno));
        }
        if (st.st_nlink > 0) {
            return fd;
        }
        // The one before has removed it, and somebody may have made another by now.
    }
}

} // namespace

std::expected<fs::path, Error> current_exe() {
    return os::executable().transform_error([](std::string why) {
        return Error{.code = Code::io, .message = std::move(why), .fix = {}};
    });
}

std::optional<std::string_view> package_manager_of(const fs::path& exe) {
    struct Prefix {
        std::string_view path;
        std::string_view manager;
    };

    static constexpr std::array kPrefixes = {
        Prefix{.path = "/nix/store/", .manager = "nix"},
        Prefix{.path = "/snap/", .manager = "snap"},
        Prefix{.path = "/opt/homebrew/", .manager = "Homebrew"},
        Prefix{.path = "/usr/local/Cellar/", .manager = "Homebrew"},
        Prefix{.path = "/usr/bin/", .manager = "your distro's package manager"},
        Prefix{.path = "/usr/sbin/", .manager = "your distro's package manager"},
        Prefix{.path = "/bin/", .manager = "your distro's package manager"},
        Prefix{.path = "/sbin/", .manager = "your distro's package manager"},
    };
    const std::string text = exe.string();
    for (const auto& prefix : kPrefixes) {
        if (text.starts_with(prefix.path)) {
            return prefix.manager;
        }
    }
    if (text.contains("/.linuxbrew/")) {
        return "Homebrew";
    }
    return std::nullopt;
}

std::expected<void, Error> check_writable(const fs::path& exe) {
    const auto dir = exe.parent_path();
    if (::access(dir.c_str(), W_OK) == 0) {
        return {};
    }
    const int err = errno;
    // By its path: sudo has a PATH of its own, without ~/.local/bin.
    return std::unexpected(
        Error{.code = Code::not_writable,
              .message = std::format("cannot write {}: {}", dir.string(), errno_text(err)),
              .fix = err == EROFS ? "remount it read-write, or update lol where it is built from"
                                  : std::format("sudo {} update", shell_word(exe.string()))});
}

std::expected<FileId, Error> file_at(const fs::path& path) {
    struct stat st{};
    if (::stat(path.c_str(), &st) != 0) {
        return std::unexpected(io_error("cannot look at", path, errno));
    }
    const auto modified =
        std::chrono::seconds{st.st_mtim.tv_sec} + std::chrono::nanoseconds{st.st_mtim.tv_nsec};
    return FileId{.device = st.st_dev,
                  .inode = st.st_ino,
                  .size = st.st_size,
                  .modified_ns = modified.count()};
}

void remove_stale_stages(const fs::path& dir) {
    std::error_code ec;
    for (const auto& entry : fs::directory_iterator(dir, ec)) {
        const auto name = entry.path().filename().string();
        if (!name.starts_with(kStagePrefix)) {
            continue;
        }
        const std::string_view digits = std::string_view{name}.substr(kStagePrefix.size());
        pid_t pid = 0;
        const auto [end, perr] = std::from_chars(digits.data(), digits.data() + digits.size(), pid);
        if (perr != std::errc{} || end != digits.data() + digits.size() || pid <= 0) {
            continue;
        }
        // Our own pid: an earlier lol that had it died mid-update (a container restarts lol with
        // the same low pid), and nobody else writes a file by this name.
        if (pid == ::getpid() || (::kill(pid, 0) != 0 && errno == ESRCH)) {
            ::unlink(entry.path().c_str());
        }
    }
    // A directory we cannot list is reported by the open() that follows.
}

std::expected<StagedBinary, Error> StagedBinary::write(const fs::path& dir,
                                                       std::string_view contents) {
    remove_stale_stages(dir);
    auto path = dir / std::format("{}{}", kStagePrefix, ::getpid());
    os::Fd fd{::open(path.c_str(), O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC, 0700)};
    if (!fd) {
        return std::unexpected(io_error("cannot create", path, errno));
    }
    StagedBinary staged{path}; // from here on the destructor removes it
    std::size_t done = 0;
    while (done < contents.size()) {
        const auto n = ::write(fd.get(), contents.data() + done, contents.size() - done);
        if (n < 0) {
            if (errno == EINTR) {
                continue;
            }
            return std::unexpected(io_error("cannot write", path, errno));
        }
        done += static_cast<std::size_t>(n);
    }
    if (::fchmod(fd.get(), 0755) != 0) {
        return std::unexpected(io_error("cannot chmod", path, errno));
    }
    if (::fsync(fd.get()) != 0) {
        return std::unexpected(io_error("cannot fsync", path, errno));
    }
    return staged; // `fd` closes here: a file that is open for writing cannot be run (ETXTBSY)
}

StagedBinary::StagedBinary(StagedBinary&& other) noexcept : path_(std::move(other.path_)) {
    other.path_.clear();
}

StagedBinary::~StagedBinary() {
    if (!path_.empty()) {
        ::unlink(path_.c_str());
    }
}

std::expected<void, Error> StagedBinary::commit(const fs::path& target, const FileId& replaces) {
    // From the look to the rename one update at a time: the next one looks when this is through,
    // and finds another file.
    const auto lock = target.parent_path() / kLock;
    const auto held = lock_file(lock);
    if (!held) {
        return std::unexpected(held.error());
    }
    auto done = rename_over(target, replaces);
    ::unlink(lock.c_str()); // before `held` lets go: whoever waits for it sees that it is gone
    return done;
}

std::expected<void, Error> StagedBinary::rename_over(const fs::path& target,
                                                     const FileId& replaces) {
    const auto there = file_at(target);
    if (!there) {
        return std::unexpected(there.error());
    }
    if (*there != replaces) {
        return std::unexpected(Error{
            .code = Code::overtaken,
            .message = std::format("another update of {} was quicker; this one installed nothing",
                                   target.string()),
            .fix = "lol update"});
    }
    if (::rename(path_.c_str(), target.c_str()) != 0) {
        return std::unexpected(io_error("cannot replace", target, errno));
    }
    path_.clear();
    // So that a power cut now does not bring the old one back. The new one is in place whatever
    // this says (a network file system may refuse it), so a failure here is none of the update's.
    if (const os::Fd dir{
            ::open(target.parent_path().c_str(), O_RDONLY | O_DIRECTORY | O_CLOEXEC)}) {
        (void)::fsync(dir.get());
    }
    return {};
}

std::expected<void, Error>
smoke_test(const fs::path& binary, std::string_view version, std::chrono::milliseconds timeout) {
    std::array<int, 2> pipe_fds{-1, -1};
    if (os::pipe2(pipe_fds.data(), O_CLOEXEC) != 0) {
        return std::unexpected(io_error("cannot run", binary, errno));
    }
    const os::Fd read_end{pipe_fds[0]};
    os::Fd write_end{pipe_fds[1]};
    // No environment: `--version` needs none, and what it is told here could only change its
    // answer.
    const auto pid = proc::spawn({.exe = binary.string(),
                                  .argv = {binary.string(), "--version"},
                                  .env = {},
                                  .out = write_end.get(),
                                  // Should this lol be killed meanwhile, nobody else ends it.
                                  .ends_after = std::chrono::ceil<std::chrono::seconds>(timeout)},
                                 {});
    if (!pid) {
        return std::unexpected(smoke_error(binary, errno_text(pid.error())));
    }
    Child child{*pid};
    write_end.reset();

    std::string out;
    const auto deadline = std::chrono::steady_clock::now() + timeout;
    std::array<char, 512> buf{};
    while (out.size() < 4096) {
        const auto left = std::chrono::duration_cast<std::chrono::milliseconds>(
            deadline - std::chrono::steady_clock::now());
        if (left.count() <= 0) {
            return std::unexpected(smoke_error(binary, "timed out"));
        }
        pollfd pfd{.fd = read_end.get(), .events = POLLIN, .revents = 0};
        const int ready = ::poll(&pfd, 1, static_cast<int>(left.count()));
        if (ready < 0 && errno == EINTR) {
            continue;
        }
        if (ready < 0) {
            return std::unexpected(io_error("cannot poll", binary, errno));
        }
        if (ready == 0) {
            continue; // the deadline check above ends the loop
        }
        const auto n = ::read(read_end.get(), buf.data(), buf.size());
        if (n < 0 && errno == EINTR) {
            continue;
        }
        if (n < 0) {
            return std::unexpected(io_error("cannot read from", binary, errno));
        }
        if (n == 0) {
            break;
        }
        out.append(buf.data(), static_cast<std::size_t>(n));
    }
    // stdout closed is not exit: a binary can close it and keep running.
    const auto passed = child.wait(deadline);
    if (!passed && passed.error() == ETIMEDOUT) {
        return std::unexpected(smoke_error(binary, "timed out"));
    }
    if (!passed) {
        return std::unexpected(io_error("cannot wait for", binary, passed.error()));
    }
    if (!*passed) {
        return std::unexpected(smoke_error(binary, "--version did not exit 0"));
    }
    while (out.ends_with('\n') || out.ends_with('\r')) {
        out.pop_back();
    }
    if (const auto want = std::format("lol {}", version); out != want) {
        return std::unexpected(
            smoke_error(binary, std::format(R"(printed "{}", want "{}")", out, want)));
    }
    return {};
}

} // namespace lol::update
