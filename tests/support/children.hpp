#pragma once
// Which processes a test's process has, and whether one has ended, as lol/os/process.hpp says it.
// Not in platform.hpp, which a third of the test files include: each change of that header of lol's
// compiled them all again.
#include "lol/os/process.hpp"

#include <sys/types.h>
#include <sys/wait.h>

#include <cerrno>
#include <vector>

namespace lol::test {

// The children of `pid`, dead ones not yet reaped included.
inline std::vector<pid_t> children_of(pid_t pid) {
    std::vector<pid_t> out;
    for (const auto& [child, process] : os::processes()) {
        if (process.ppid == pid) {
            out.push_back(child);
        }
    }
    return out;
}

// Whether `pid` has ended: reaped here when it is this process's child, else gone or a zombie.
inline bool ended(pid_t pid) {
    const pid_t reaped = ::waitpid(pid, nullptr, WNOHANG);
    return reaped == pid || (reaped < 0 && errno == ECHILD && !os::start_time(pid));
}

} // namespace lol::test
