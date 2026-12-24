#pragma once
// What a test asks the kernel where lol itself never does, once per platform: another process's
// open files and program, whether a thread sleeps, orphans, a pseudo-terminal's headers.
//
// A test of something only Linux has is tagged [linux] and says on macOS why it is not run:
//     #if defined(__linux__)
//         ... the test ...
//     #else
//         SKIP("macOS has no seccomp: nothing makes this call fail");
//     #endif
#include <fcntl.h>
#include <sys/ioctl.h>
#include <sys/types.h>
#include <sys/wait.h>
#include <unistd.h>

#include <cerrno>
#include <csignal>
#include <cstddef>
#include <filesystem>
#include <format>
#include <fstream>
#include <string>
#include <system_error>
#include <vector>

#if defined(__APPLE__)
#include <crt_externs.h>
#include <libproc.h>
#include <mach/mach.h>
#include <pthread.h>
#include <sys/proc_info.h>
#include <util.h> // openpty, login_tty

#include <array>
#include <cstdlib>
#include <cstring>
#else
#include <pty.h>
#include <sys/prctl.h>
#include <sys/syscall.h>
#include <utmp.h>
#endif

#include "lol/os/process.hpp"

namespace lol::test {

#if defined(__APPLE__)
using ThreadId = mach_port_t;

inline ThreadId this_thread() {
    return ::pthread_mach_thread_np(::pthread_self());
}

// Whether a thread of this process waits in the kernel.
inline bool asleep(ThreadId thread) {
    thread_basic_info_data_t info{};
    mach_msg_type_number_t count = THREAD_BASIC_INFO_COUNT;
    return ::thread_info(thread,
                         THREAD_BASIC_INFO,
                         reinterpret_cast<thread_info_t>(&info), // NOLINT: Mach's signature
                         &count) == KERN_SUCCESS &&
           info.run_state == TH_STATE_WAITING;
}

// The program `pid` runs; empty when it is gone.
inline std::filesystem::path program_of(pid_t pid) {
    std::array<char, PROC_PIDPATHINFO_MAXSIZE> path{};
    return ::proc_pidpath(pid, path.data(), path.size()) > 0 ? path.data() : "";
}

// The files and directories `pid` has open, by their real paths.
inline std::vector<std::filesystem::path> open_files(pid_t pid) {
    std::vector<std::filesystem::path> out;
    std::vector<proc_fdinfo> fds(4096);
    const int bytes = ::proc_pidinfo(
        pid, PROC_PIDLISTFDS, 0, fds.data(), static_cast<int>(fds.size() * sizeof(proc_fdinfo)));
    fds.resize(bytes > 0 ? static_cast<std::size_t>(bytes) / sizeof(proc_fdinfo) : 0);
    for (const auto& fd : fds) {
        vnode_fdinfowithpath file{};
        if (fd.proc_fdtype == PROX_FDTYPE_VNODE &&
            ::proc_pidfdinfo(pid, fd.proc_fd, PROC_PIDFDVNODEPATHINFO, &file, sizeof file) > 0) {
            out.emplace_back(static_cast<const char*>(file.pvip.vip_path));
        }
    }
    return out;
}

inline std::size_t open_descriptors(pid_t pid) {
    std::vector<proc_fdinfo> fds(4096);
    const int bytes = ::proc_pidinfo(
        pid, PROC_PIDLISTFDS, 0, fds.data(), static_cast<int>(fds.size() * sizeof(proc_fdinfo)));
    return bytes > 0 ? static_cast<std::size_t>(bytes) / sizeof(proc_fdinfo) : 0;
}

// The memory `pid` holds, as Activity Monitor counts it: the pages of a file it only read are the
// system's to take back, and stay in the resident size. 0 when it is gone.
inline std::size_t resident_kb(pid_t pid) {
    rusage_info_v4 used{};
    return ::proc_pid_rusage(pid, RUSAGE_INFO_V4, reinterpret_cast<rusage_info_t*>(&used)) == 0
               ? static_cast<std::size_t>(used.ri_phys_footprint / 1024)
               : 0;
}

// The most memory this process has held since `peak_from_now`; macOS counts from its start.
inline std::size_t peak_resident_kb() {
    rusage_info_v4 used{};
    return ::proc_pid_rusage(::getpid(), RUSAGE_INFO_V4, reinterpret_cast<rusage_info_t*>(&used)) ==
                   0
               ? static_cast<std::size_t>(used.ri_lifetime_max_phys_footprint / 1024)
               : 0;
}

inline void peak_from_now() {
}

// A shell script that exits 0 when it was started with no signal blocked, and with none ignored.
inline constexpr const char* kNoSignalBlocked =
    "exec perl -MPOSIX -e 'my $s = POSIX::SigSet->new; sigprocmask(SIG_BLOCK, "
    "POSIX::SigSet->new, $s); exit scalar grep { $s->ismember($_) } 1 .. 31'";
inline constexpr const char* kNoSignalIgnored = // SIGFPE: perl's own doing
    "exec perl -e 'exit scalar grep { $_ ne q(FPE) && ($SIG{$_} || q()) eq q(IGNORE) } keys %SIG'";

// A directory every machine has that is another file system.
inline constexpr const char* kMountedEverywhere = "dev";

// After a descriptor's number in a shell command: every write to it fails. macOS has no /dev/full.
inline constexpr const char* kFullDisk = "</dev/null";

// macOS has no subreaper: an orphan goes to launchd, which reaps it at once, so a test sees it gone
// (`ended` below) and has nothing to reap.
inline bool adopt_orphans(bool /*on*/) {
    return true;
}

// The program's side of a terminal, opened from the terminal's; -1 when it cannot be.
inline int open_other_side(int terminal) {
    const char* name = ::ptsname(terminal); // NOLINT(concurrency-mt-unsafe): one thread asks
    return name == nullptr ? -1 : ::open(name, O_RDWR | O_NOCTTY | O_CLOEXEC);
}

// Whether a pipe has no room left for its writer: it holds some, and gets no more.
inline bool full(int pipe) {
    int before = 0;
    int now = 0;
    return ::ioctl(pipe, FIONREAD, &before) == 0 && before > 0 && ::usleep(100'000) == 0 &&
           ::ioctl(pipe, FIONREAD, &now) == 0 && now == before;
}

inline void clear_environment() {
    static char* none = nullptr;
    *::_NSGetEnviron() = &none;
}
#else
using ThreadId = pid_t;

inline ThreadId this_thread() {
    return static_cast<pid_t>(::syscall(SYS_gettid));
}

// Whether a thread of this process waits in the kernel.
inline bool asleep(ThreadId thread) {
    std::ifstream in(std::format("/proc/self/task/{}/stat", thread));
    std::string stat;
    std::getline(in, stat);
    const auto name = stat.rfind(") "); // the state follows it
    return name != std::string::npos && stat.substr(name + 2, 1) == "S";
}

// The program `pid` runs; empty when it is gone.
inline std::filesystem::path program_of(pid_t pid) {
    std::error_code ec;
    return std::filesystem::read_symlink(std::format("/proc/{}/exe", pid), ec);
}

// The files and directories `pid` has open, by their real paths.
inline std::vector<std::filesystem::path> open_files(pid_t pid) {
    std::vector<std::filesystem::path> out;
    std::error_code ec;
    for (std::filesystem::directory_iterator it(std::format("/proc/{}/fd", pid), ec), end;
         !ec && it != end;
         it.increment(ec)) {
        std::error_code gone;
        out.push_back(std::filesystem::read_symlink(it->path(), gone));
    }
    return out;
}

inline std::size_t open_descriptors(pid_t pid) {
    std::error_code ec;
    std::size_t count = 0;
    for (std::filesystem::directory_iterator it(std::format("/proc/{}/fd", pid), ec), end;
         !ec && it != end;
         it.increment(ec)) {
        ++count;
    }
    return count;
}

// The memory `pid` holds; 0 when it is gone.
inline std::size_t resident_kb(pid_t pid) {
    std::ifstream statm(std::format("/proc/{}/statm", pid));
    std::size_t pages = 0;
    statm >> pages >> pages;
    return pages * static_cast<std::size_t>(::sysconf(_SC_PAGESIZE)) / 1024;
}

// The most memory this process has held since `peak_from_now`.
inline std::size_t peak_resident_kb() {
    std::ifstream status("/proc/self/status");
    for (std::string line; std::getline(status, line);) {
        if (line.starts_with("VmHWM:")) {
            return std::stoul(line.substr(6));
        }
    }
    return 0;
}

inline void peak_from_now() {
    std::ofstream("/proc/self/clear_refs") << "5"; // VmHWM back to the current RSS
}

// A shell script that exits 0 when it was started with no signal blocked, and with none ignored.
inline constexpr const char* kNoSignalBlocked =
    "exec grep -q '^SigBlk:[[:space:]]*0*$' /proc/self/status";
inline constexpr const char* kNoSignalIgnored =
    "exec grep -q '^SigIgn:[[:space:]]*0*$' /proc/self/status";

// A directory every machine has that is another file system.
inline constexpr const char* kMountedEverywhere = "proc";

// After a descriptor's number in a shell command: every write to it fails.
inline constexpr const char* kFullDisk = ">/dev/full";

// This process as the child subreaper: orphans of its children come here, so a test can see and
// reap what a killed child left.
inline bool adopt_orphans(bool on) {
    return ::prctl(PR_SET_CHILD_SUBREAPER, on ? 1 : 0) == 0;
}

// The program's side of a terminal, opened from the terminal's; -1 when it cannot be.
inline int open_other_side(int terminal) {
    return ::ioctl(terminal, TIOCGPTPEER, O_RDWR | O_NOCTTY | O_CLOEXEC);
}

// Whether a pipe has no room left for its writer.
inline bool full(int pipe) {
    int waiting = 0;
    return ::ioctl(pipe, FIONREAD, &waiting) == 0 && waiting > ::fcntl(pipe, F_GETPIPE_SZ) - 4096;
}

inline void clear_environment() {
    ::clearenv(); // NOLINT(concurrency-mt-unsafe): the caller runs no thread
}
#endif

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
