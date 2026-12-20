#pragma once

#include <signal.h>
#include <sys/types.h>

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
        ::sigfillset(&all);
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
};

// Starts `program` as the leader of a process group of its own. It runs only once `watch.started`
// has returned; should lol die before, it never does. The leader's pid, which the caller reaps
// after telling `watch.ended`; or the errno that kept the program from starting.
[[nodiscard]] std::expected<pid_t, int> spawn(Program program, const GroupWatch& watch);

} // namespace lol::proc
