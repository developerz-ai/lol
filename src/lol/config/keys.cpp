#include "lol/config/keys.hpp"

#include "lol/config/fd.hpp"

#include <fcntl.h>
#include <poll.h>
#include <spawn.h>
#include <sys/syscall.h>
#include <sys/wait.h>
#include <unistd.h>

#include <algorithm>
#include <array>
#include <cerrno>
#include <csignal>
#include <format>
#include <system_error>
#include <utility>
#include <vector>

namespace lol::config {

namespace {

constexpr std::size_t kMaxOutput = std::size_t{64} * 1024;

constexpr std::string_view kCommandVar = "LOL_KEY_COMMAND";

// Owns a spawned child and its process group: on scope exit the group is killed and the child
// reaped, so neither a zombie nor a background helper outlives a failed or finished key command.
class Child {
public:
    explicit Child(pid_t pid) : pid_{pid}, group_{pid} {}

    Child(const Child&) = delete;
    Child& operator=(const Child&) = delete;
    Child(Child&&) = delete;
    Child& operator=(Child&&) = delete;

    ~Child() {
        ::kill(-group_, SIGKILL); // ESRCH when the group is already gone: nothing to do
        if (pid_ > 0) {
            int status = 0;
            while (::waitpid(pid_, &status, 0) < 0 && errno == EINTR) {
            }
        }
    }

    // Reaps an exited child without blocking: the raw wait status, nullopt while it still runs,
    // or the errno (ECHILD when SIGCHLD is ignored and the kernel reaped it: its status is lost).
    std::expected<std::optional<int>, int> try_reap() {
        int status = 0;
        pid_t done = 0;
        do {
            done = ::waitpid(pid_, &status, WNOHANG);
        } while (done < 0 && errno == EINTR);
        if (done < 0) {
            const int err = errno;
            pid_ = -1;
            return std::unexpected(err);
        }
        if (done != pid_) {
            return std::nullopt;
        }
        pid_ = -1;
        return status;
    }

private:
    pid_t pid_;
    pid_t group_;
};

// Owns posix_spawn file actions.
class FileActions {
public:
    FileActions() { ::posix_spawn_file_actions_init(&actions_); }

    FileActions(const FileActions&) = delete;
    FileActions& operator=(const FileActions&) = delete;
    FileActions(FileActions&&) = delete;
    FileActions& operator=(FileActions&&) = delete;

    ~FileActions() { ::posix_spawn_file_actions_destroy(&actions_); }

    posix_spawn_file_actions_t* get() { return &actions_; }

private:
    posix_spawn_file_actions_t actions_{};
};

// Owns posix_spawn attributes.
class SpawnAttr {
public:
    SpawnAttr() { ::posix_spawnattr_init(&attr_); }

    SpawnAttr(const SpawnAttr&) = delete;
    SpawnAttr& operator=(const SpawnAttr&) = delete;
    SpawnAttr(SpawnAttr&&) = delete;
    SpawnAttr& operator=(SpawnAttr&&) = delete;

    ~SpawnAttr() { ::posix_spawnattr_destroy(&attr_); }

    posix_spawnattr_t* get() { return &attr_; }

private:
    posix_spawnattr_t attr_{};
};

// Never names the command: `!curl -H "token: …"` would put a credential in the message.
Error command_error(std::string_view what) {
    return Error{.code = Code::command_failed,
                 .message = std::format("a `!command` key {}", what),
                 .fix = "run that key's command from ~/.lol/config.toml in a shell to see why"};
}

std::string errno_text(int err) {
    return std::generic_category().message(err);
}

int millis_left(std::chrono::steady_clock::time_point deadline) {
    const auto left = std::chrono::duration_cast<std::chrono::milliseconds>(
        deadline - std::chrono::steady_clock::now());
    return static_cast<int>(std::clamp<std::int64_t>(left.count(), 0, 1'000'000));
}

std::expected<std::string, Error> run_shell(std::string_view command,
                                            std::chrono::milliseconds timeout) {
    const auto deadline = std::chrono::steady_clock::now() + timeout;
    std::array<int, 2> pipe_fds{-1, -1};
    if (::pipe2(pipe_fds.data(), O_CLOEXEC) != 0) {
        return std::unexpected(
            command_error(std::format("could not start: {}", errno_text(errno))));
    }
    Fd read_end{pipe_fds.at(0)};
    Fd write_end{pipe_fds.at(1)};

    FileActions actions;
    SpawnAttr attr;
    // Every redirect must be in place before the shell starts: a missing one could send the key
    // to lol's own stdout.
    for (const int err : {
             ::posix_spawn_file_actions_addopen(
                 actions.get(), STDIN_FILENO, "/dev/null", O_RDONLY, 0),
             ::posix_spawn_file_actions_adddup2(actions.get(), write_end.get(), STDOUT_FILENO),
             ::posix_spawn_file_actions_addopen(
                 actions.get(), STDERR_FILENO, "/dev/null", O_WRONLY, 0),
             ::posix_spawnattr_setflags(attr.get(), POSIX_SPAWN_SETPGROUP),
             ::posix_spawnattr_setpgroup(attr.get(), 0), // its own group, killed as one
         }) {
        if (err != 0) {
            return std::unexpected(
                command_error(std::format("could not start: {}", errno_text(err))));
        }
    }

    // The command travels in the environment, not argv: /proc/<pid>/cmdline is world-readable,
    // /proc/<pid>/environ only by its owner. The shell moves it to $1 (positional parameters are
    // never exported, unlike a variable lol may have inherited as exported), drops the variable
    // and shifts $1 away inside the eval, so the command runs as under a plain `sh -c`.
    std::string script = "set -- \"$" + std::string{kCommandVar} + "\"; unset " +
                         std::string{kCommandVar} + "; eval \"shift; $1\"";
    std::string command_var = std::string{kCommandVar} + "=" + std::string{command};
    std::vector<char*> envp;
    for (char* const* var = environ; *var != nullptr; ++var) {
        if (!std::string_view{*var}.starts_with(std::string{kCommandVar} + "=")) {
            envp.push_back(*var);
        }
    }
    envp.push_back(command_var.data());
    envp.push_back(nullptr);
    std::array<char*, 4> argv{
        const_cast<char*>("sh"), // NOLINT(cppcoreguidelines-pro-type-const-cast)
        const_cast<char*>("-c"), // NOLINT(cppcoreguidelines-pro-type-const-cast)
        script.data(),
        nullptr};
    pid_t pid = 0;
    if (const int err =
            ::posix_spawn(&pid, "/bin/sh", actions.get(), attr.get(), argv.data(), envp.data());
        err != 0) {
        return std::unexpected(command_error(std::format("could not start: {}", errno_text(err))));
    }
    Child child{pid};
    write_end.reset(); // the child holds its copy; EOF arrives when every writer is gone

    // Exit is observed through a pidfd, so one poll covers output, exit and the deadline.
    const Fd exited{static_cast<int>(::syscall(SYS_pidfd_open, pid, 0))};
    if (!exited) {
        return std::unexpected(
            command_error(std::format("could not be watched: {}", errno_text(errno))));
    }

    const auto timed_out = [&] {
        return std::unexpected(
            command_error(std::format("did not finish within {} ms", timeout.count())));
    };
    std::string output;
    std::array<char, 4096> buffer{};
    std::optional<int> status;
    while (!status) {
        if (std::chrono::steady_clock::now() >= deadline) {
            return timed_out();
        }
        std::array<pollfd, 2> fds{pollfd{.fd = read_end.get(), .events = POLLIN, .revents = 0},
                                  pollfd{.fd = exited.get(), .events = POLLIN, .revents = 0}};
        const int ready = ::poll(fds.data(), fds.size(), millis_left(deadline));
        if (ready < 0) {
            if (errno == EINTR) {
                continue;
            }
            return std::unexpected(
                command_error(std::format("could not be watched: {}", errno_text(errno))));
        }
        if (ready == 0) {
            return timed_out();
        }
        if (read_end && fds.at(0).revents != 0) {
            const auto n = ::read(read_end.get(), buffer.data(), buffer.size());
            if (n < 0 && errno != EINTR) {
                return std::unexpected(
                    command_error(std::format("could not be read: {}", errno_text(errno))));
            }
            if (n == 0) {
                read_end.reset(); // poll ignores a negative fd from here on
            } else if (n > 0) {
                if (output.size() + static_cast<std::size_t>(n) > kMaxOutput) {
                    return std::unexpected(command_error("printed more than 64 KiB"));
                }
                output.append(buffer.data(), static_cast<std::size_t>(n));
            }
        }
        if (fds.at(1).revents != 0) {
            auto reaped = child.try_reap();
            if (!reaped) {
                return std::unexpected(command_error(
                    std::format("exit status was lost: {}", errno_text(reaped.error()))));
            }
            status = *reaped;
        }
    }
    // The shell exited; output a helper still writes is not part of the key.
    if (WIFSIGNALED(*status)) {
        return std::unexpected(
            command_error(std::format("was killed by signal {}", WTERMSIG(*status))));
    }
    if (WEXITSTATUS(*status) != 0) {
        return std::unexpected(command_error(std::format("exited {}", WEXITSTATUS(*status))));
    }
    // Drain what the shell wrote before exiting, without waiting on a helper that keeps the pipe.
    while (read_end) {
        pollfd more{.fd = read_end.get(), .events = POLLIN, .revents = 0};
        if (::poll(&more, 1, 0) <= 0) {
            break;
        }
        const auto n = ::read(read_end.get(), buffer.data(), buffer.size());
        if (n <= 0) {
            break;
        }
        if (output.size() + static_cast<std::size_t>(n) > kMaxOutput) {
            return std::unexpected(command_error("printed more than 64 KiB"));
        }
        output.append(buffer.data(), static_cast<std::size_t>(n));
    }
    return output;
}

std::string trim(std::string_view text) {
    const auto first = text.find_first_not_of(" \t\r\n");
    if (first == std::string_view::npos) {
        return {};
    }
    const auto last = text.find_last_not_of(" \t\r\n");
    return std::string{text.substr(first, last - first + 1)};
}

} // namespace

CommandRunner shell_runner(std::chrono::milliseconds timeout) {
    return [timeout](std::string_view command) { return run_shell(command, timeout); };
}

KeyResolver::KeyResolver(EnvLookup env, CommandRunner run)
    : env_{std::move(env)}, run_{std::move(run)} {
}

std::expected<std::string, Error> KeyResolver::resolve(std::string_view spec) {
    std::string value;
    if (spec.starts_with('$')) {
        const auto name = spec.substr(1);
        auto found = env_(name);
        if (!found) {
            return std::unexpected(Error{.code = Code::missing_key,
                                         .message = std::format("key ${} is not set", name),
                                         .fix = std::format("export {}=…", name)});
        }
        value = std::move(*found);
    } else if (spec.starts_with('!')) {
        auto output = run_once(trim(spec.substr(1)));
        if (!output) {
            return output;
        }
        value = std::move(*output);
    } else {
        value = std::string{spec};
    }
    remember(value);
    return value;
}

std::expected<std::string, Error> KeyResolver::run_once(const std::string& command) {
    std::shared_ptr<Command> entry;
    {
        const std::scoped_lock lock{mutex_};
        auto& slot = commands_[command];
        if (!slot) {
            slot = std::make_shared<Command>();
        }
        entry = slot;
    }
    const std::scoped_lock lock{entry->mutex};
    auto& cached = entry->value;
    if (cached.has_value()) {
        return *cached;
    }
    auto output = run_(command);
    if (!output) {
        return std::unexpected(std::move(output.error()));
    }
    auto value = trim(*output);
    if (value.empty()) {
        return std::unexpected(command_error("printed nothing"));
    }
    cached = value;
    return value;
}

void KeyResolver::remember(const std::string& value) {
    const std::scoped_lock lock{mutex_};
    if (std::ranges::find(resolved_, value) == resolved_.end()) {
        resolved_.push_back(value);
    }
}

std::vector<std::string> KeyResolver::resolved_values() const {
    const std::scoped_lock lock{mutex_};
    return resolved_;
}

} // namespace lol::config
