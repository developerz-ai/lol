#include "lol/update/replace.hpp"

#include <fcntl.h>
#include <poll.h>
#include <spawn.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>

#include <array>
#include <cerrno>
#include <charconv>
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
    if (err == EACCES || err == EPERM || err == EROFS) {
        return Error{.code = Code::not_writable,
                     .message = std::format(
                         "cannot write {}: {}", path.parent_path().string(), errno_text(err)),
                     .fix = "sudo lol update"};
    }
    return Error{.code = Code::io,
                 .message = std::format("{} {}: {}", what, path.string(), errno_text(err)),
                 .fix = {}};
}

// Owns one file descriptor; closes it in the destructor.
class Fd {
public:
    explicit Fd(int fd) : fd_(fd) {}

    Fd(Fd&& other) noexcept : fd_(std::exchange(other.fd_, -1)) {}

    Fd& operator=(Fd&&) = delete;
    Fd(const Fd&) = delete;
    Fd& operator=(const Fd&) = delete;

    ~Fd() { reset(); }

    [[nodiscard]] int get() const { return fd_; }

    [[nodiscard]] bool valid() const { return fd_ >= 0; }

    // Closes now and reports the result: close(2) can surface a deferred write error.
    int reset() {
        const int rc = fd_ >= 0 ? ::close(fd_) : 0;
        fd_ = -1;
        return rc;
    }

private:
    int fd_;
};

// A spawned child: killed and reaped in the destructor unless wait() reaped it.
class Child {
public:
    explicit Child(pid_t pid) : pid_(pid) {}

    Child(Child&&) = delete;
    Child& operator=(Child&&) = delete;
    Child(const Child&) = delete;
    Child& operator=(const Child&) = delete;

    ~Child() {
        if (pid_ > 0) {
            ::kill(pid_, SIGKILL);
            int status = 0;
            while (::waitpid(pid_, &status, 0) < 0 && errno == EINTR) {
            }
        }
    }

    // The raw wait status; ETIMEDOUT when the child is still running at `deadline` (the
    // destructor then kills it), else the errno of waitpid.
    [[nodiscard]] std::expected<int, int> wait(std::chrono::steady_clock::time_point deadline) {
        for (;;) {
            int status = 0;
            const pid_t rc = ::waitpid(pid_, &status, WNOHANG);
            if (rc == pid_) {
                pid_ = -1;
                return status;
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

// Owns posix_spawn_file_actions_t.
class FileActions {
public:
    FileActions() : ok_(::posix_spawn_file_actions_init(&actions_) == 0) {}

    FileActions(FileActions&&) = delete;
    FileActions& operator=(FileActions&&) = delete;
    FileActions(const FileActions&) = delete;
    FileActions& operator=(const FileActions&) = delete;

    ~FileActions() {
        if (ok_) {
            ::posix_spawn_file_actions_destroy(&actions_);
        }
    }

    [[nodiscard]] bool ok() const { return ok_; }

    posix_spawn_file_actions_t* get() { return &actions_; }

private:
    posix_spawn_file_actions_t actions_{};
    bool ok_ = false;
};

Error smoke_error(const fs::path& binary, std::string_view why) {
    return Error{.code = Code::smoke_failed,
                 .message = std::format(
                     "the downloaded binary failed its smoke test ({}): {}", binary.string(), why),
                 .fix = "report it at https://github.com/developerz-ai/lol/issues"};
}

constexpr std::string_view kStagePrefix = ".lol.update.";

// A `lol update` killed mid-way (kill -9, power loss) leaves its stage file: remove those whose
// pid is gone or is ours. Another live pid is another update in flight and is left alone.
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

} // namespace

std::expected<fs::path, Error> current_exe() {
    std::error_code ec;
    auto path = fs::canonical("/proc/self/exe", ec);
    if (ec) {
        return std::unexpected(
            Error{.code = Code::io,
                  .message = std::format("cannot resolve /proc/self/exe: {}", ec.message()),
                  .fix = {}});
    }
    return path;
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

std::expected<StagedBinary, Error> StagedBinary::write(const fs::path& dir,
                                                       std::string_view contents) {
    remove_stale_stages(dir);
    auto path = dir / std::format("{}{}", kStagePrefix, ::getpid());
    Fd fd{::open(path.c_str(), O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC, 0700)};
    if (!fd.valid()) {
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
    // Closed before it runs: exec of a file open for writing fails with ETXTBSY.
    if (fd.reset() != 0) {
        return std::unexpected(io_error("cannot close", path, errno));
    }
    return staged;
}

StagedBinary::StagedBinary(StagedBinary&& other) noexcept : path_(std::move(other.path_)) {
    other.path_.clear();
}

StagedBinary::~StagedBinary() {
    if (!path_.empty()) {
        ::unlink(path_.c_str());
    }
}

std::expected<void, Error> StagedBinary::commit(const fs::path& target) {
    if (::rename(path_.c_str(), target.c_str()) != 0) {
        return std::unexpected(io_error("cannot replace", target, errno));
    }
    path_.clear();
    const Fd dir{::open(target.parent_path().c_str(), O_RDONLY | O_DIRECTORY | O_CLOEXEC)};
    if (!dir.valid() || ::fsync(dir.get()) != 0) {
        return std::unexpected(io_error("cannot fsync", target.parent_path(), errno));
    }
    return {};
}

std::expected<void, Error>
smoke_test(const fs::path& binary, std::string_view version, std::chrono::milliseconds timeout) {
    std::array<int, 2> pipe_fds{-1, -1};
    if (::pipe2(pipe_fds.data(), O_CLOEXEC) != 0) {
        return std::unexpected(Error{
            .code = Code::io, .message = std::format("pipe: {}", errno_text(errno)), .fix = {}});
    }
    const Fd read_end{pipe_fds[0]};
    Fd write_end{pipe_fds[1]};

    FileActions actions;
    if (!actions.ok() ||
        ::posix_spawn_file_actions_adddup2(actions.get(), write_end.get(), 1) != 0 ||
        ::posix_spawn_file_actions_addopen(actions.get(), 2, "/dev/null", O_WRONLY, 0) != 0) {
        return std::unexpected(
            Error{.code = Code::io, .message = "posix_spawn file actions failed", .fix = {}});
    }
    std::string program = binary.string();
    std::string flag = "--version";
    std::array<char*, 3> argv{program.data(), flag.data(), nullptr};
    pid_t pid = 0;
    if (const int rc =
            ::posix_spawn(&pid, program.c_str(), actions.get(), nullptr, argv.data(), environ);
        rc != 0) {
        return std::unexpected(smoke_error(binary, errno_text(rc)));
    }
    Child child{pid};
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
            return std::unexpected(Error{.code = Code::io,
                                         .message = std::format("poll: {}", errno_text(errno)),
                                         .fix = {}});
        }
        if (ready == 0) {
            continue; // the deadline check above ends the loop
        }
        const auto n = ::read(read_end.get(), buf.data(), buf.size());
        if (n < 0 && errno == EINTR) {
            continue;
        }
        if (n < 0) {
            return std::unexpected(Error{.code = Code::io,
                                         .message = std::format("read: {}", errno_text(errno)),
                                         .fix = {}});
        }
        if (n == 0) {
            break;
        }
        out.append(buf.data(), static_cast<std::size_t>(n));
    }
    // stdout closed is not exit: a binary can close it and keep running.
    const auto status = child.wait(deadline);
    if (!status && status.error() == ETIMEDOUT) {
        return std::unexpected(smoke_error(binary, "timed out"));
    }
    if (!status) {
        return std::unexpected(
            Error{.code = Code::io,
                  .message = std::format("waitpid: {}", errno_text(status.error())),
                  .fix = {}});
    }
    if (!WIFEXITED(*status) || WEXITSTATUS(*status) != 0) {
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
