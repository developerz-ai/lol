// A bind mount in a test: what is mounted into a directory is never lol's to delete.
#pragma once

#include <fcntl.h>
#include <sys/wait.h>
#include <unistd.h>
#if defined(__linux__)
#include <sched.h>
#include <sys/mount.h>
#endif

#include <exception>
#include <filesystem>
#include <format>
#include <functional>
#include <optional>

namespace lol::test {

// Runs `job` in a forked child, in its own user and mount namespace, with `from` bind-mounted over
// the directory `onto`; no root needed where the kernel allows it. What `job` returns, 99 when it
// throws; nullopt when there is no namespace or mount to be had. No Catch2 assertion in `job`.
inline std::optional<int> with_bind_mount(const std::filesystem::path& from,
                                          const std::filesystem::path& onto,
                                          const std::function<int()>& job) {
#if defined(__APPLE__)
    static_cast<void>(from), static_cast<void>(onto), static_cast<void>(job);
    return std::nullopt; // macOS has no bind mount
#else
    constexpr int kNoMount = 77;
    const uid_t uid = ::geteuid();
    const pid_t pid = ::fork();
    if (pid == 0) {
        if (::unshare(CLONE_NEWUSER | CLONE_NEWNS) != 0) {
            ::_exit(kNoMount);
        }
        const auto map = std::format("{} {} 1", uid, uid);
        const int fd = ::open("/proc/self/uid_map", O_WRONLY | O_CLOEXEC);
        if (fd < 0 || ::write(fd, map.data(), map.size()) != static_cast<ssize_t>(map.size()) ||
            ::mount(from.c_str(), onto.c_str(), nullptr, MS_BIND, nullptr) != 0) {
            ::_exit(kNoMount);
        }
        try {
            ::_exit(job());
        } catch (const std::exception&) {
            ::_exit(99);
        }
    }
    int status = 0;
    if (pid < 0 || ::waitpid(pid, &status, 0) != pid || !WIFEXITED(status)) {
        return 99;
    }
    return WEXITSTATUS(status) == kNoMount ? std::nullopt : std::optional{WEXITSTATUS(status)};
#endif
}

} // namespace lol::test
