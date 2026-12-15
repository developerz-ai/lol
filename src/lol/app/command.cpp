#include "lol/app/command.hpp"

#include <fcntl.h>
#include <poll.h>
#include <spawn.h>
#include <sys/wait.h>
#include <unistd.h>

#include <array>
#include <cerrno>
#include <csignal>
#include <cstring>
#include <format>
#include <string_view>
#include <system_error>
#include <vector>

extern char** environ;

namespace lol::app {

namespace {

// Owns one fd; closed on scope exit.
class Fd {
public:
    explicit Fd(int fd = -1) noexcept : fd_(fd) {}

    ~Fd() { reset(); }

    Fd(const Fd&) = delete;
    Fd& operator=(const Fd&) = delete;
    Fd(Fd&&) = delete;
    Fd& operator=(Fd&&) = delete;

    [[nodiscard]] int get() const noexcept { return fd_; }

    void reset() noexcept {
        if (fd_ >= 0) {
            ::close(fd_);
            fd_ = -1;
        }
    }

private:
    int fd_;
};

class SpawnActions {
public:
    SpawnActions() { ::posix_spawn_file_actions_init(&actions_); }

    ~SpawnActions() { ::posix_spawn_file_actions_destroy(&actions_); }

    SpawnActions(const SpawnActions&) = delete;
    SpawnActions& operator=(const SpawnActions&) = delete;
    SpawnActions(SpawnActions&&) = delete;
    SpawnActions& operator=(SpawnActions&&) = delete;

    [[nodiscard]] posix_spawn_file_actions_t* get() noexcept { return &actions_; }

private:
    posix_spawn_file_actions_t actions_{};
};

class SpawnAttr {
public:
    SpawnAttr() { ::posix_spawnattr_init(&attr_); }

    ~SpawnAttr() { ::posix_spawnattr_destroy(&attr_); }

    SpawnAttr(const SpawnAttr&) = delete;
    SpawnAttr& operator=(const SpawnAttr&) = delete;
    SpawnAttr(SpawnAttr&&) = delete;
    SpawnAttr& operator=(SpawnAttr&&) = delete;

    [[nodiscard]] posix_spawnattr_t* get() noexcept { return &attr_; }

private:
    posix_spawnattr_t attr_{};
};

std::string errno_text(std::string_view what, int err) {
    return std::format("{}: {}", what, std::generic_category().message(err));
}

// The child's environment: ours, plus the non-interactive settings (16 § Processes) so git
// never prompts for credentials or opens a pager.
std::vector<std::string> child_env() {
    constexpr std::array<std::string_view, 3> forced{
        "GIT_TERMINAL_PROMPT=0", "GIT_PAGER=cat", "PAGER=cat"};
    std::vector<std::string> env;
    for (char** e = environ; *e != nullptr; ++e) {
        const std::string_view entry{*e};
        bool overridden = false;
        for (const auto f : forced) {
            overridden = overridden || entry.starts_with(f.substr(0, f.find('=') + 1));
        }
        if (!overridden) {
            env.emplace_back(entry);
        }
    }
    env.insert(env.end(), forced.begin(), forced.end());
    return env;
}

} // namespace

std::expected<CommandResult, std::string> run_command(std::span<const std::string> argv,
                                                      const std::filesystem::path& cwd,
                                                      std::chrono::milliseconds timeout) {
    if (argv.empty()) {
        return std::unexpected(std::string{"run_command: empty argv"});
    }
    std::array<int, 2> out_pipe{-1, -1};
    std::array<int, 2> err_pipe{-1, -1};
    if (::pipe2(out_pipe.data(), O_CLOEXEC) != 0) {
        return std::unexpected(errno_text("pipe", errno));
    }
    Fd out_read{out_pipe[0]};
    Fd out_write{out_pipe[1]};
    if (::pipe2(err_pipe.data(), O_CLOEXEC) != 0) {
        return std::unexpected(errno_text("pipe", errno));
    }
    Fd err_read{err_pipe[0]};
    Fd err_write{err_pipe[1]};

    SpawnActions actions;
    ::posix_spawn_file_actions_addopen(actions.get(), STDIN_FILENO, "/dev/null", O_RDONLY, 0);
    ::posix_spawn_file_actions_adddup2(actions.get(), out_write.get(), STDOUT_FILENO);
    ::posix_spawn_file_actions_adddup2(actions.get(), err_write.get(), STDERR_FILENO);
    const auto dir = cwd.string();
    if (!dir.empty()) {
        ::posix_spawn_file_actions_addchdir_np(actions.get(), dir.c_str());
    }
    SpawnAttr attr;
    ::posix_spawnattr_setflags(attr.get(), POSIX_SPAWN_SETPGROUP);
    ::posix_spawnattr_setpgroup(attr.get(), 0);

    std::vector<std::string> args(argv.begin(), argv.end());
    std::vector<char*> c_argv;
    for (auto& a : args) {
        c_argv.push_back(a.data());
    }
    c_argv.push_back(nullptr);
    auto env = child_env();
    std::vector<char*> c_env;
    for (auto& e : env) {
        c_env.push_back(e.data());
    }
    c_env.push_back(nullptr);

    pid_t pid = -1;
    const int rc =
        ::posix_spawnp(&pid, c_argv[0], actions.get(), attr.get(), c_argv.data(), c_env.data());
    if (rc != 0) {
        return std::unexpected(errno_text(std::format("spawn {}", argv[0]), rc));
    }
    out_write.reset();
    err_write.reset();

    CommandResult result;
    std::array<char, 16384> buf{};
    std::array<pollfd, 2> fds{pollfd{.fd = out_read.get(), .events = POLLIN, .revents = 0},
                              pollfd{.fd = err_read.get(), .events = POLLIN, .revents = 0}};
    int open = 2;
    bool timed_out = false;
    const auto deadline = std::chrono::steady_clock::now() + timeout;
    while (open > 0) {
        const auto left = std::chrono::duration_cast<std::chrono::milliseconds>(
            deadline - std::chrono::steady_clock::now());
        if (left.count() <= 0) {
            // The child is its own group leader (POSIX_SPAWN_SETPGROUP, pgroup 0).
            ::kill(-pid, SIGKILL);
            timed_out = true;
            break;
        }
        if (::poll(fds.data(), fds.size(), static_cast<int>(left.count())) < 0) {
            if (errno == EINTR) {
                continue;
            }
            ::kill(-pid, SIGKILL);
            break;
        }
        for (std::size_t i = 0; i < fds.size(); ++i) {
            if (fds[i].fd < 0 || fds[i].revents == 0) {
                continue;
            }
            const auto n = ::read(fds[i].fd, buf.data(), buf.size());
            if (n > 0) {
                (i == 0 ? result.out : result.err).append(buf.data(), static_cast<std::size_t>(n));
            } else if (n == 0 || errno != EINTR) {
                fds[i].fd = -1;
                --open;
            }
        }
    }
    int status = 0;
    while (::waitpid(pid, &status, 0) < 0) {
        if (errno != EINTR) {
            return std::unexpected(errno_text("waitpid", errno));
        }
    }
    if (timed_out) {
        return std::unexpected(
            std::format("{} timed out after {} s", argv[0], timeout.count() / 1000));
    }
    result.exit = WIFEXITED(status) ? WEXITSTATUS(status) : -1;
    return result;
}

} // namespace lol::app
