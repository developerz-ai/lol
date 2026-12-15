#pragma once

// Test doubles for src/lol/store: the store layout in a temp dir, a fake clock, a runner that fakes
// gh, a forked child owned by an object. Every resource here is released by its destructor.

#include "lol/store/clock.hpp"
#include "lol/store/paths.hpp"
#include "lol/store/runner.hpp"

#include "support/temp_dir.hpp"
#include <fcntl.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>

#include <array>
#include <cerrno>
#include <chrono>
#include <csignal>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <functional>
#include <map>
#include <memory>
#include <sstream>
#include <string>
#include <utility>
#include <vector>

namespace lol::store::test {

using lol::test::TempDir;

// The store's layout under a test's temp dir: never the real home.
[[nodiscard]] inline Paths paths_of(const TempDir& dir) {
    return Paths::under(dir.path() / "home");
}

// Time that moves only when the test says so.
class FakeClock {
public:
    FakeClock()
        : now_(std::make_shared<TimePoint>(
              std::chrono::sys_days{std::chrono::year{2026} / std::chrono::December / 14})) {}

    [[nodiscard]] Now now() const {
        return [now = now_] { return *now; };
    }

    [[nodiscard]] TimePoint at() const { return *now_; }

    void advance(std::chrono::milliseconds by) { *now_ += by; }

private:
    std::shared_ptr<TimePoint> now_;
};

// Runs real commands, except gh: answers come from a script keyed by the joined argv, so
// maintenance tests never reach the network. Unscripted gh calls fail like a missing binary.
class FakeGhRunner final : public Runner {
public:
    // Scripts the answer to one gh invocation, keyed by its argv joined with spaces.
    void script(const std::string& command, Output output) { gh_[command] = std::move(output); }

    [[nodiscard]] Result<Output> run(const std::vector<std::string>& argv,
                                     const std::filesystem::path& cwd) override {
        std::string joined;
        for (const std::string& a : argv) {
            joined += joined.empty() ? a : " " + a;
        }
        if (!argv.empty() && argv.front() == "gh") {
            if (const auto it = gh_.find(joined); it != gh_.end()) {
                return it->second;
            }
            return fail(Code::io, "cannot run gh: No such file or directory");
        }
        return real_.run(argv, cwd);
    }

private:
    std::map<std::string, Output> gh_;
    SystemRunner real_;
};

// A forked child running `body`, killed (SIGKILL) and reaped when the object dies unless the
// test already waited for it. The child never returns into Catch2: it _exits with body's code.
class Child {
public:
    explicit Child(const std::function<int()>& body) : pid_(::fork()) {
        if (pid_ == 0) {
            ::_exit(body());
        }
    }

    Child(const Child&) = delete;

    Child& operator=(const Child&) = delete;
    Child(Child&&) = delete;
    Child& operator=(Child&&) = delete;

    ~Child() {
        if (pid_ > 0) {
            ::kill(pid_, SIGKILL);
            wait();
        }
    }

    [[nodiscard]] pid_t pid() const { return pid_; }

    // Waits for exit; returns the exit code, or 128 + signal.
    int wait() {
        int status = 0;
        while (::waitpid(pid_, &status, 0) < 0) {
            if (errno != EINTR) {
                return -1;
            }
        }
        pid_ = -1;
        return WIFEXITED(status) ? WEXITSTATUS(status) : 128 + WTERMSIG(status);
    }

    void kill(int sig) const { ::kill(pid_, sig); }

private:
    pid_t pid_;
};

// Sets a file's mtime (lstat-visible) without following symlinks.
inline void set_mtime(const std::filesystem::path& path, TimePoint at) {
    const auto secs = std::chrono::duration_cast<std::chrono::seconds>(at.time_since_epoch());
    const std::array<timespec, 2> times{timespec{.tv_sec = secs.count(), .tv_nsec = 0},
                                        timespec{.tv_sec = secs.count(), .tv_nsec = 0}};
    ::utimensat(AT_FDCWD, path.c_str(), times.data(), AT_SYMLINK_NOFOLLOW);
}

inline void write_file(const std::filesystem::path& path, std::string_view text) {
    std::filesystem::create_directories(path.parent_path());
    std::ofstream(path, std::ios::binary) << text;
}

inline std::string read_file(const std::filesystem::path& path) {
    const std::ifstream in(path, std::ios::binary);
    std::ostringstream out;
    out << in.rdbuf();
    return std::move(out).str();
}

// Runs git in `cwd` with a fixed identity; aborts the test binary if git itself cannot start.
inline Output git(const std::filesystem::path& cwd, std::vector<std::string> args) {
    args.insert(
        args.begin(),
        {"git", "-c", "user.name=t", "-c", "user.email=t@t", "-c", "init.defaultBranch=main"});
    SystemRunner runner;
    auto out = runner.run(args, cwd);
    if (!out) {
        std::abort();
    }
    return *out;
}

// A repo with one commit on main.
inline std::filesystem::path make_repo(const std::filesystem::path& dir) {
    std::filesystem::create_directories(dir);
    git(dir, {"init", "--quiet"});
    write_file(dir / "README.md", "hi\n");
    git(dir, {"add", "-A"});
    git(dir, {"commit", "--quiet", "-m", "init"});
    return dir;
}

} // namespace lol::store::test
