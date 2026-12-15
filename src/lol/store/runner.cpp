#include "lol/store/runner.hpp"

#include <fcntl.h>
#include <poll.h>
#include <spawn.h>
#include <sys/wait.h>
#include <unistd.h>

#include <array>
#include <cerrno>
#include <cstring>
#include <format>
#include <string_view>
#include <utility>

// POSIX declares it in no header; the process environment is global by definition.
extern char**
    environ; // NOLINT(readability-redundant-declaration,cppcoreguidelines-avoid-non-const-global-variables)

namespace lol::store {

namespace {

// Overrides applied last: git and gh never prompt, page or colour (docs/idea/16 § Processes).
constexpr std::array<std::string_view, 6> kForcedEnv{"GIT_TERMINAL_PROMPT=0",
                                                     "GIT_PAGER=cat",
                                                     "PAGER=cat",
                                                     "GH_PROMPT_DISABLED=1",
                                                     "NO_COLOR=1",
                                                     "LC_ALL=C"};

class Pipe {
public:
    Pipe() {
        if (::pipe2(fds_.data(), O_CLOEXEC) != 0) {
            fds_ = {-1, -1};
        }
    }

    Pipe(const Pipe&) = delete;
    Pipe& operator=(const Pipe&) = delete;
    Pipe(Pipe&&) = delete;
    Pipe& operator=(Pipe&&) = delete;

    ~Pipe() {
        close_read();
        close_write();
    }

    [[nodiscard]] bool ok() const { return fds_[0] >= 0; }

    [[nodiscard]] int read_end() const { return fds_[0]; }

    [[nodiscard]] int write_end() const { return fds_[1]; }

    void close_read() { close(0); }

    void close_write() { close(1); }

private:
    void close(std::size_t i) {
        if (fds_.at(i) >= 0) {
            ::close(fds_.at(i));
            fds_.at(i) = -1;
        }
    }

    std::array<int, 2> fds_{-1, -1};
};

// posix_spawn file actions and attributes, destroyed on every path.
struct SpawnSetup {
    SpawnSetup() {
        ::posix_spawn_file_actions_init(&actions);
        ::posix_spawnattr_init(&attr);
    }

    SpawnSetup(const SpawnSetup&) = delete;
    SpawnSetup& operator=(const SpawnSetup&) = delete;
    SpawnSetup(SpawnSetup&&) = delete;
    SpawnSetup& operator=(SpawnSetup&&) = delete;

    ~SpawnSetup() {
        ::posix_spawn_file_actions_destroy(&actions);
        ::posix_spawnattr_destroy(&attr);
    }

    posix_spawn_file_actions_t actions{};
    posix_spawnattr_t attr{};
};

std::vector<std::string> child_env() {
    std::vector<std::string> env;
    for (char** e = environ; *e != nullptr; ++e) {
        const std::string_view entry(*e);
        const auto name = entry.substr(0, entry.find('=') + 1);
        bool forced = false;
        for (const std::string_view f : kForcedEnv) {
            forced = forced || f.starts_with(name);
        }
        if (!forced) {
            env.emplace_back(entry);
        }
    }
    env.insert(env.end(), kForcedEnv.begin(), kForcedEnv.end());
    return env;
}

// Drains both pipes until EOF without deadlocking on a full one.
void drain(Pipe& out, Pipe& err, Output& output) {
    std::array<pollfd, 2> fds{pollfd{.fd = out.read_end(), .events = POLLIN, .revents = 0},
                              pollfd{.fd = err.read_end(), .events = POLLIN, .revents = 0}};
    std::array<std::string*, 2> sinks{&output.out, &output.err};
    std::array<char, 8192> buf{};
    int open = 2;
    while (open > 0) {
        if (::poll(fds.data(), fds.size(), -1) < 0) {
            if (errno == EINTR) {
                continue;
            }
            return;
        }
        for (std::size_t i = 0; i < fds.size(); ++i) {
            if (fds.at(i).fd < 0 || fds.at(i).revents == 0) {
                continue;
            }
            const ssize_t n = ::read(fds.at(i).fd, buf.data(), buf.size());
            if (n > 0) {
                sinks.at(i)->append(buf.data(), static_cast<std::size_t>(n));
            } else if (n == 0 || errno != EINTR) {
                fds.at(i).fd = -1;
                --open;
            }
        }
    }
}

} // namespace

Result<Output> SystemRunner::run(const std::vector<std::string>& argv,
                                 const std::filesystem::path& cwd) {
    if (argv.empty()) {
        return fail(Code::invalid, "empty command");
    }
    Pipe out;
    Pipe err;
    if (!out.ok() || !err.ok()) {
        return fail(Code::io, std::format("pipe: {}", std::strerror(errno))); // NOLINT
    }
    SpawnSetup setup;
    ::posix_spawn_file_actions_addopen(&setup.actions, 0, "/dev/null", O_RDONLY, 0);
    ::posix_spawn_file_actions_adddup2(&setup.actions, out.write_end(), 1);
    ::posix_spawn_file_actions_adddup2(&setup.actions, err.write_end(), 2);
    ::posix_spawn_file_actions_addchdir_np(&setup.actions, cwd.c_str());

    std::vector<char*> args;
    args.reserve(argv.size() + 1);
    for (const std::string& a : argv) {
        args.push_back(
            const_cast<char*>(a.c_str())); // NOLINT(cppcoreguidelines-pro-type-const-cast)
    }
    args.push_back(nullptr);
    std::vector<std::string> env = child_env();
    std::vector<char*> envp;
    envp.reserve(env.size() + 1);
    for (std::string& e : env) {
        envp.push_back(e.data());
    }
    envp.push_back(nullptr);

    pid_t pid = 0;
    const int spawned =
        ::posix_spawnp(&pid, args[0], &setup.actions, &setup.attr, args.data(), envp.data());
    if (spawned != 0) {
        return fail(Code::io,
                    std::format("cannot run {}: {}", argv[0], std::strerror(spawned))); // NOLINT
    }
    out.close_write();
    err.close_write();

    Output output;
    drain(out, err, output);
    int status = 0;
    while (::waitpid(pid, &status, 0) < 0) {
        if (errno != EINTR) {
            return fail(Code::io,
                        std::format("waitpid {}: {}", argv[0], std::strerror(errno))); // NOLINT
        }
    }
    output.exit_code = WIFEXITED(status) ? WEXITSTATUS(status) : 128 + WTERMSIG(status);
    // posix_spawnp reports a failed exec (missing binary, bad cwd) as exit 127 from the child.
    if (output.exit_code == 127 && output.out.empty() && output.err.empty()) {
        return fail(Code::io, std::format("cannot run {} in {}", argv[0], cwd.string()));
    }
    return output;
}

Result<Output> run_checked(Runner& runner,
                           const std::vector<std::string>& argv,
                           const std::filesystem::path& cwd) {
    auto output = runner.run(argv, cwd);
    if (!output) {
        return output;
    }
    if (output->exit_code != 0) {
        std::string cmd;
        for (const std::string& a : argv) {
            cmd += cmd.empty() ? a : " " + a;
        }
        std::string_view why = output->err;
        while (!why.empty() && (why.back() == '\n' || why.back() == ' ')) {
            why.remove_suffix(1);
        }
        return fail(Code::command, std::format("`{}` exited {}: {}", cmd, output->exit_code, why));
    }
    return output;
}

} // namespace lol::store
