#include "lol/config/keys.hpp"

#include <fcntl.h>
#include <spawn.h>
#include <sys/wait.h>
#include <unistd.h>

#include <algorithm>
#include <array>
#include <cerrno>
#include <csignal>
#include <format>
#include <system_error>
#include <utility>

namespace lol::config {

namespace {

constexpr std::size_t kMaxOutput = std::size_t{64} * 1024;

// Owns a file descriptor; closes it on scope exit.
class Fd {
public:
    Fd() = default;

    explicit Fd(int fd) : fd_{fd} {}

    Fd(Fd&& other) noexcept : fd_{std::exchange(other.fd_, -1)} {}

    Fd& operator=(Fd&& other) noexcept {
        if (this != &other) {
            reset();
            fd_ = std::exchange(other.fd_, -1);
        }
        return *this;
    }

    Fd(const Fd&) = delete;
    Fd& operator=(const Fd&) = delete;

    ~Fd() { reset(); }

    [[nodiscard]] int get() const { return fd_; }

    void reset() {
        if (fd_ >= 0) {
            ::close(std::exchange(fd_, -1));
        }
    }

private:
    int fd_ = -1;
};

// Owns a spawned child; reaps it on scope exit so no zombie outlives a failed read.
class Child {
public:
    explicit Child(pid_t pid) : pid_{pid} {}

    Child(const Child&) = delete;
    Child& operator=(const Child&) = delete;
    Child(Child&&) = delete;
    Child& operator=(Child&&) = delete;

    ~Child() {
        if (pid_ > 0) {
            ::kill(pid_, SIGKILL);
            static_cast<void>(wait());
        }
    }

    // Waits for exit; returns the raw wait status, or -1 on error.
    int wait() {
        int status = 0;
        while (::waitpid(pid_, &status, 0) < 0) {
            if (errno != EINTR) {
                pid_ = -1;
                return -1;
            }
        }
        pid_ = -1;
        return status;
    }

private:
    pid_t pid_;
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

Error command_error(std::string_view command, std::string what) {
    return Error{.code = Code::command_failed,
                 .message = std::format("key command `{}` {}", command, what),
                 .fix = std::format("run `{}` in a shell to see why", command)};
}

std::expected<std::string, Error> run_shell(std::string_view command) {
    std::array<int, 2> pipe_fds{-1, -1};
    if (::pipe2(pipe_fds.data(), O_CLOEXEC) != 0) {
        return std::unexpected(command_error(
            command, std::format("could not start: {}", std::generic_category().message(errno))));
    }
    const Fd read_end{pipe_fds.at(0)};
    Fd write_end{pipe_fds.at(1)};

    FileActions actions;
    ::posix_spawn_file_actions_addopen(actions.get(), STDIN_FILENO, "/dev/null", O_RDONLY, 0);
    ::posix_spawn_file_actions_adddup2(actions.get(), write_end.get(), STDOUT_FILENO);
    ::posix_spawn_file_actions_addopen(actions.get(), STDERR_FILENO, "/dev/null", O_WRONLY, 0);

    std::string script{command};
    std::array<char*, 4> argv{
        const_cast<char*>("sh"), // NOLINT(cppcoreguidelines-pro-type-const-cast)
        const_cast<char*>("-c"), // NOLINT(cppcoreguidelines-pro-type-const-cast)
        script.data(),
        nullptr};
    pid_t pid = 0;
    if (const int err =
            ::posix_spawn(&pid, "/bin/sh", actions.get(), nullptr, argv.data(), environ);
        err != 0) {
        return std::unexpected(command_error(
            command, std::format("could not start: {}", std::generic_category().message(err))));
    }
    Child child{pid};
    write_end.reset(); // the child holds its copy; EOF arrives when it exits

    std::string output;
    std::array<char, 4096> buffer{};
    while (true) {
        const auto n = ::read(read_end.get(), buffer.data(), buffer.size());
        if (n < 0) {
            if (errno == EINTR) {
                continue;
            }
            return std::unexpected(command_error(
                command,
                std::format("could not be read: {}", std::generic_category().message(errno))));
        }
        if (n == 0) {
            break;
        }
        if (output.size() + static_cast<std::size_t>(n) > kMaxOutput) {
            return std::unexpected(command_error(command, "printed more than 64 KiB"));
        }
        output.append(buffer.data(), static_cast<std::size_t>(n));
    }

    const int status = child.wait();
    if (status < 0) {
        return std::unexpected(command_error(command, "could not be waited for"));
    }
    if (WIFSIGNALED(status)) {
        return std::unexpected(
            command_error(command, std::format("was killed by signal {}", WTERMSIG(status))));
    }
    if (WEXITSTATUS(status) != 0) {
        return std::unexpected(
            command_error(command, std::format("exited {}", WEXITSTATUS(status))));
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

CommandRunner shell_runner() {
    return run_shell;
}

KeyResolver::KeyResolver(EnvLookup env, CommandRunner run)
    : env_{std::move(env)}, run_{std::move(run)} {
}

std::expected<std::string, Error> KeyResolver::resolve(std::string_view spec) {
    const std::scoped_lock lock{mutex_};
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
        const auto command = trim(spec.substr(1));
        if (const auto cached = commands_.find(command); cached != commands_.end()) {
            return cached->second;
        }
        auto output = run_(command);
        if (!output) {
            return std::unexpected(std::move(output.error()));
        }
        value = trim(*output);
        if (value.empty()) {
            return std::unexpected(command_error(command, "printed nothing"));
        }
        commands_.emplace(command, value);
    } else {
        value = std::string{spec};
    }
    if (std::ranges::find(resolved_, value) == resolved_.end()) {
        resolved_.push_back(value);
    }
    return value;
}

std::vector<std::string> KeyResolver::resolved_values() const {
    const std::scoped_lock lock{mutex_};
    return resolved_;
}

} // namespace lol::config
