#pragma once

#include <signal.h>
#include <sys/resource.h>
#include <sys/types.h>

#include <chrono>
#include <expected>
#include <functional>
#include <string>
#include <vector>

// A leaf, like simd: any module may start a program with it, it uses none.
namespace lol::proc {

// Blocks every signal in this thread for a scope: a forked child must not run lol's handlers,
// which would answer for lol (asio's write to a pipe the two share).
class SignalsBlocked {
public:
    SignalsBlocked() noexcept {
        sigset_t all;
        sigfillset(&all);
        (void)::pthread_sigmask(SIG_SETMASK, &all, &before_);
    }

    ~SignalsBlocked() { (void)::pthread_sigmask(SIG_SETMASK, &before_, nullptr); }

    SignalsBlocked(const SignalsBlocked&) = delete;
    SignalsBlocked& operator=(const SignalsBlocked&) = delete;
    SignalsBlocked(SignalsBlocked&&) = delete;
    SignalsBlocked& operator=(SignalsBlocked&&) = delete;

    [[nodiscard]] const sigset_t& before() const noexcept { return before_; }

private:
    sigset_t before_{};
};

// The soft limit on open files of every program started from now on, here or by tools::Child; 0:
// lol's own. lol raises its own for itself, and a program that walks all its descriptors pays for
// each: it gets the limit lol was started with.
void set_open_files(rlim_t soft) noexcept;

// In a forked child, right before its exec: closing what lol had open may need lol's own limit.
// Async-signal-safe. Best effort: with a limit the kernel refuses the program still runs.
void limit_open_files() noexcept;

// Who is told of a program's process group, so that it ends with lol. `started` is called before
// the program runs, `ended` before its leader is reaped: after that the id may be another group's.
struct GroupWatch {
    std::function<void(pid_t)> started{};
    std::function<void(pid_t)> ended{};
};

struct Program {
    std::string exe; // a path: no PATH lookup here
    std::vector<std::string> argv;
    std::vector<std::string> env;
    std::string cwd{}; // empty: lol's
    int out = -1;      // -1: /dev/null, like stdin
    int err = -1;
    // Past it the kernel ends the program itself (SIGALRM), also when lol, which watches it, was
    // killed. 0: no limit.
    std::chrono::seconds ends_after{0};
};

// Starts `program` as the leader of a session of its own, and so of a process group, with no
// terminal to ask on. It runs only once `watch.started` has returned; should lol die before, it
// never does. The leader's pid, which the caller reaps after telling `watch.ended`; or the errno
// that kept the program from starting.
[[nodiscard]] std::expected<pid_t, int> spawn(Program program, const GroupWatch& watch);

} // namespace lol::proc
