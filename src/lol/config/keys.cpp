#include "lol/config/keys.hpp"

#include "lol/config/fd.hpp"
#include "lol/os/process.hpp"
#include "lol/proc/spawn.hpp"

#include <fcntl.h>
#include <poll.h>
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

extern char**
    environ; // NOLINT(readability-redundant-declaration): POSIX, not in <unistd.h> on all libcs

namespace lol::config {

namespace {

constexpr std::size_t kMaxOutput = std::size_t{64} * 1024;

constexpr int kStopPoll = 50; // ms: how soon a command that runs is ended by a stop

constexpr std::string_view kCommandVar = "LOL_KEY_COMMAND";

// Owns a spawned child and its process group: on scope exit the group is killed and the child
// reaped, so neither a zombie nor a background helper outlives a failed or finished key command.
class Child {
public:
    Child(pid_t pid, const proc::GroupWatch& watch) : pid_{pid}, group_{pid}, watch_{watch} {}

    Child(const Child&) = delete;
    Child& operator=(const Child&) = delete;
    Child(Child&&) = delete;
    Child& operator=(Child&&) = delete;

    ~Child() {
        ::kill(-group_, SIGKILL); // ESRCH when the group is already gone: nothing to do
        if (pid_ > 0) {
            ended();
            int status = 0;
            while (::waitpid(pid_, &status, 0) < 0 && errno == EINTR) {
            }
        }
    }

    // Reaps an exited child, and ends what it left in its group, without blocking: the raw wait
    // status, nullopt while it still runs, or the errno (ECHILD when SIGCHLD is ignored and the
    // kernel reaped it: its status is lost).
    std::expected<std::optional<int>, int> try_reap() {
        ::kill(-group_, SIGKILL);
        ended();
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
    void ended() const {
        if (watch_.ended) {
            watch_.ended(group_);
        }
    }

    pid_t pid_;
    pid_t group_;
    const proc::GroupWatch& watch_;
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
                                            std::chrono::milliseconds timeout,
                                            const proc::GroupWatch& watch,
                                            const std::stop_token& stop) {
    const auto stopped = [] {
        return std::unexpected(Error{.code = Code::command_failed,
                                     .message = "a `!command` key was stopped, as lol ends",
                                     .fix = {}});
    };
    if (stop.stop_requested()) {
        return stopped(); // it waited for its turn meanwhile
    }
    const auto deadline = std::chrono::steady_clock::now() + timeout;
    std::array<int, 2> pipe_fds{-1, -1};
    if (os::pipe2(pipe_fds.data(), O_CLOEXEC) != 0) {
        return std::unexpected(
            command_error(std::format("could not start: {}", errno_text(errno))));
    }
    Fd read_end{pipe_fds.at(0)};
    Fd write_end{pipe_fds.at(1)};

    // The command travels in the environment, not argv: /proc/<pid>/cmdline is world-readable,
    // /proc/<pid>/environ only by its owner. The shell moves it to $1 (positional parameters are
    // never exported, unlike a variable lol may have inherited as exported), drops the variable
    // and shifts $1 away inside the eval, so the command runs as under a plain `sh -c`.
    std::string script = "set -- \"$" + std::string{kCommandVar} + "\"; unset " +
                         std::string{kCommandVar} + "; eval \"shift; $1\"";
    std::string command_var = std::string{kCommandVar} + "=" + std::string{command};
    std::vector<std::string> env;
    for (char* const* var = environ; *var != nullptr; ++var) {
        if (!std::string_view{*var}.starts_with(std::string{kCommandVar} + "=")) {
            env.emplace_back(*var);
        }
    }
    env.push_back(std::move(command_var));
    const auto pid = proc::spawn({.exe = "/bin/sh",
                                  .argv = {"sh", "-c", std::move(script)},
                                  .env = std::move(env),
                                  .out = write_end.get()},
                                 watch);
    if (!pid) {
        return std::unexpected(
            command_error(std::format("could not start: {}", errno_text(pid.error()))));
    }
    Child child{*pid, watch};
    write_end.reset(); // the child holds its copy; EOF arrives when every writer is gone

    // Exit is observed through a descriptor, so one poll covers output, exit and the deadline.
    const Fd exited{os::exit_fd(*pid)};
    if (!exited) {
        return std::unexpected(
            command_error(std::format("could not be watched: {}", errno_text(errno))));
    }

    std::string output;
    std::array<char, 4096> buffer{};
    std::optional<int> status;
    while (!status) {
        if (stop.stop_requested()) {
            return stopped();
        }
        if (std::chrono::steady_clock::now() >= deadline) {
            auto late = command_error(std::format("did not finish within {} ms", timeout.count()));
            late.code = Code::timed_out;
            return std::unexpected(std::move(late));
        }
        std::array<pollfd, 2> fds{pollfd{.fd = read_end.get(), .events = POLLIN, .revents = 0},
                                  pollfd{.fd = exited.get(), .events = POLLIN, .revents = 0}};
        const int ready =
            ::poll(fds.data(), fds.size(), std::min(millis_left(deadline), kStopPoll));
        if (ready < 0) {
            if (errno == EINTR) {
                continue;
            }
            return std::unexpected(
                command_error(std::format("could not be watched: {}", errno_text(errno))));
        }
        if (ready == 0) {
            continue;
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

CommandRunner
shell_runner(proc::GroupWatch watch, std::chrono::milliseconds timeout, std::stop_token stop) {
    return [timeout, watch = std::move(watch), stop = std::move(stop)](std::string_view command) {
        return run_shell(command, timeout, watch, stop);
    };
}

KeyResolver::KeyResolver(EnvLookup env, CommandRunner run, std::chrono::milliseconds rest)
    : env_{std::move(env)}, run_{std::move(run)}, rest_{rest} {
}

std::optional<Error> KeyResolver::rests(const Command& command) const {
    return std::chrono::steady_clock::now() - command.late_at < rest_ ? command.late : std::nullopt;
}

std::expected<std::string, Error> KeyResolver::resolve(std::string_view spec) {
    if (spec.empty()) {
        return std::string{}; // a keyless provider: nothing to fetch or scrub
    }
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

bool KeyResolver::runs_command(std::string_view spec, std::string_view refused) const {
    if (!spec.starts_with('!')) {
        return false;
    }
    const std::scoped_lock lock{mutex_};
    const auto it = commands_.find(trim(spec.substr(1)));
    return it == commands_.end() ||
           ((!it->second->value || *it->second->value == refused) && !rests(*it->second));
}

std::expected<std::string, Error> KeyResolver::run_once(const std::string& command,
                                                        std::string_view refused) {
    std::shared_ptr<Command> entry;
    int runs = 0;
    {
        const std::scoped_lock lock{mutex_};
        auto& slot = commands_[command];
        if (!slot) {
            slot = std::make_shared<Command>();
        }
        entry = slot;
        if (entry->value && *entry->value != refused) {
            return *entry->value;
        }
        runs = entry->runs;
    }
    const std::scoped_lock one{entry->running};
    {
        const std::scoped_lock lock{mutex_};
        // `refused` itself, when somebody ran it for the same reason while this one waited.
        if (entry->value && (*entry->value != refused || entry->runs != runs)) {
            return *entry->value;
        }
        if (auto late = rests(*entry)) {
            return std::unexpected(std::move(*late));
        }
    }
    auto output = run_(command);
    const std::scoped_lock lock{mutex_};
    ++entry->runs; // now, not before: who came while it ran takes this answer
    entry->late.reset();
    if (!output) {
        if (output.error().code == Code::timed_out) {
            entry->late = output.error();
            entry->late_at = std::chrono::steady_clock::now();
        }
        return std::unexpected(std::move(output.error()));
    }
    auto value = trim(*output);
    if (value.empty()) {
        return std::unexpected(command_error("printed nothing"));
    }
    entry->value = value;
    return value;
}

void KeyResolver::remember(const std::string& value) {
    const std::scoped_lock lock{mutex_};
    if (std::ranges::find(resolved_, value) == resolved_.end()) {
        resolved_.push_back(value);
    }
}

std::expected<std::string, Error> KeyResolver::renew(std::string_view spec,
                                                     std::string_view refused) {
    if (!spec.starts_with('!')) {
        return std::unexpected(Error{.code = Code::missing_key,
                                     .message = "the key was refused",
                                     .fix = "set a new one in ~/.lol/config.toml"});
    }
    auto value = run_once(trim(spec.substr(1)), refused);
    if (value) {
        remember(*value);
    }
    return value;
}

std::vector<std::string> KeyResolver::resolved_values() const {
    const std::scoped_lock lock{mutex_};
    return resolved_;
}

} // namespace lol::config
