#pragma once

// What lol asks the kernel about processes, once per platform: process_linux.cpp and
// process_macos.cpp. A leaf, like simd: any module may use it, it uses none. Code above it has no
// #ifdef; what both kernels answer alike (fork, kill, waitid, poll) is called there directly.

#include <sys/types.h>
#include <unistd.h>

#include <algorithm>
#include <chrono>
#include <cstdint>
#include <expected>
#include <filesystem>
#include <map>
#include <optional>
#include <set>
#include <span>
#include <string>
#include <vector>

namespace lol::os {

// --- a child ends with lol ---------------------------------------------------------------------

// In lol, before the fork of a child that calls `tether`. False: errno says why not.
[[nodiscard]] bool prepare_tether() noexcept;

// In a forked child, before its exec: from here on it gets SIGKILL when the process that forked it
// dies, a kill -9 included, and that holds across the exec. False: errno says why not. The caller
// then looks at getppid(): its parent may have died just before. Async-signal-safe.
// Linux: PR_SET_PDEATHSIG. macOS has none: a small process that prepare_tether() started is told
// the child's pid, sees lol's end as the EOF of a pipe, and kills those still there.
[[nodiscard]] bool tether() noexcept;

// The same only until the exec, for a child that waits for a word from lol on a pipe first, and
// `untether` right before that exec. Async-signal-safe.
// macOS needs neither: such a child has closed every descriptor but its own before it waits, so
// no copy of the pipe's write end is held but by lol, and lol's death is its EOF.
[[nodiscard]] bool tether_until_exec() noexcept;
[[nodiscard]] bool untether() noexcept;

// --- descriptors -------------------------------------------------------------------------------

// pipe2(2): both ends made with `flags` (O_CLOEXEC, O_NONBLOCK). macOS sets them right after, so a
// fork of another thread in between inherits the pipe: every child of lol closes what is not its
// own before it execs.
[[nodiscard]] int pipe2(int* fds, int flags) noexcept;

// Closes every descriptor from `first` to `last`. Not 0: the kernel cannot (Linux before 5.9), and
// the caller closes them one by one. Async-signal-safe.
[[nodiscard]] int close_range(unsigned first, unsigned last) noexcept;

// Whether nobody reads the pipe, terminal or socket `fd` writes to any more.
[[nodiscard]] bool reader_gone(int fd) noexcept;

// Whether the other end of the connection `socket` has closed its side, whatever it sent before
// that is still unread.
[[nodiscard]] bool peer_closed(int socket) noexcept;

// How long ago the other end of the TCP connection `socket` was last heard, its answers to the
// kernel's own questions (notice_when_gone) included. nullopt: the kernel does not say (macOS).
[[nodiscard]] std::optional<std::chrono::milliseconds> last_heard(int socket) noexcept;

// When the other end of the TCP connection `socket` counts as gone: asked after `idle_s` of silence
// and then every `every_s`, it has answered neither that nor what was sent for `gone_after_ms`.
// Best effort: a connection without it still works.
void notice_when_gone(int socket, int idle_s, int every_s, unsigned gone_after_ms) noexcept;

// The time since boot, sleep included: Linux's steady clock stands still while a laptop is shut.
[[nodiscard]] std::chrono::nanoseconds since_boot() noexcept;

// A descriptor that polls readable once the child `pid` has ended, or -1 (errno).
// macOS may say so a moment before waitpid does.
[[nodiscard]] int exit_fd(pid_t pid) noexcept;

// --- the processes there are ---------------------------------------------------------------------

struct Process {
    pid_t ppid = 0;
    pid_t pgrp = 0;
    pid_t session = 0; // 0 for a zombie on macOS
    bool zombie = false;
    std::uint64_t started = 0; // with the pid, what tells it from a later process of that number
    std::string name{};        // of its program, as the kernel keeps it: 15 bytes at most
};

// Every process this user may see, by pid. Each costs Linux a file to open and format: 20 ms on a
// busy machine.
[[nodiscard]] std::map<pid_t, Process> processes();

// Those of them in the group `pgid`; and those that still run in the session `leader` leads: macOS
// does not say which session a zombie was in. On Linux some thirty times cheaper, as the others are
// asked only for their number; macOS reads every process for a session.
[[nodiscard]] std::map<pid_t, Process> group_of(pid_t pgid);
[[nodiscard]] std::map<pid_t, Process> session_of(pid_t leader);
// Those that still run in a group or a session that one of `leaders` leads: one look for them all.
[[nodiscard]] std::map<pid_t, Process> led_by(std::span<const pid_t> leaders);

// Whether anyone still runs in the group `pgid`, which answers kill(-pgid, 0): that alone does not
// say, as a zombie answers too, for ever in a container whose first process waits for no orphan.
// With nobody to be seen in it (a chroot without /proc) one may. It costs a look at every process:
// not at each poll.
[[nodiscard]] inline bool group_runs(pid_t pgid) {
    const auto group = group_of(pgid);
    return group.empty() ||
           std::ranges::any_of(group, [](const auto& p) { return !p.second.zombie; });
}

// The groups of those who still run in the session `leader` leads: `timeout` and a shell with job
// control each make one of their own, and a signal to the leader's group never gets there.
[[nodiscard]] inline std::set<pid_t> groups_of_session(pid_t leader) {
    std::set<pid_t> out;
    for (const auto& [pid, process] : session_of(leader)) {
        out.insert(process.pgrp);
    }
    return out;
}

// Sends `signal` (0: none, it only looks) to everyone in a session that one of `leaders` leads but
// the members of that leader's own group, which kill(-leader) reaches at once. Whether there was
// anyone. Async-signal-safe: for a fork of lol, which outlives it.
bool signal_sessions(std::span<const pid_t> leaders, int signal) noexcept;

// What a process has used so far, the children it waited for included.
struct Usage {
    std::chrono::nanoseconds cpu{};
    // Bytes: Linux counts every write(2); macOS those to files, and no longer those of a child that
    // ended.
    std::uint64_t written = 0;
};

// nullopt: `pid` is no longer the process that started at `started`, or not ours to look at.
[[nodiscard]] std::optional<Usage> usage_of(pid_t pid, std::uint64_t started);

// When a live (non-zombie) `pid` started, in the kernel's own unit; nullopt: there is none.
[[nodiscard]] std::optional<std::uint64_t> start_time(pid_t pid);

// When this machine booted, in seconds since the epoch. `stat`: Linux reads its `btime` line, macOS
// asks the kernel and never opens it.
[[nodiscard]] std::optional<std::int64_t> boot_time(const std::filesystem::path& stat);

// Where each process is that this user may see: its working directory, and the program it runs.
[[nodiscard]] std::vector<std::filesystem::path> process_places();

// `127.0.0.1:8000`, `[::1]:5173` or `*:8080` (every interface), each once, sorted: the TCP
// addresses that `pids` listen on.
[[nodiscard]] std::vector<std::string> listening_on(std::span<const pid_t> pids);

// --- lol itself ----------------------------------------------------------------------------------

// As the first process of a container (pid 1: docker without `--init`), lol is handed every process
// whose parent has ended. Nobody else waits for those: each stays a zombie, until the container may
// start no more. So lol goes on in a child, and this process does what an init does: it waits for
// every process that ends, and passes signals on, until the child has ended. Not what the keyboard
// sends, which the child gets itself, and not what would stop it, as nobody there could wake it.
// The status to end with, in that first process (128 + the signal that ended the child); nullopt:
// this is lol, go on. Before anything else in main: a fork has one thread.
// `pid`: this process's own; a test says 1. Linux only: on macOS the first process is never lol.
[[nodiscard]] std::optional<int> stand_in_for_init(pid_t pid = ::getpid()) noexcept;

// What this system calls itself, in the words of /etc/os-release: `ID=macos`, `VERSION_ID=15.8`.
[[nodiscard]] std::string release();

// The C library lol runs on; no version where the binary holds it (musl) or it is the system's.
struct Libc {
    std::string name;
    std::string version;
};

[[nodiscard]] Libc libc();

// The real path of the running binary, symlinks resolved; or why there is none. Where an update has
// put another file in its place since, that one's.
[[nodiscard]] std::expected<std::filesystem::path, std::string> executable();
// Leads to the file that runs, whatever stands at executable() by now. Where the system has no such
// path: executable().
[[nodiscard]] std::expected<std::filesystem::path, std::string> running_file();

// Fills `out` (256 bytes at most) from the kernel's generator. False: a sandbox refused the call.
[[nodiscard]] bool random_bytes(std::span<char> out) noexcept;

// This thread, and only it, goes last in line for the CPU and the disk, without being starved:
// `nice` where threads have one. False: the kernel refused a part of it.
[[nodiscard]] bool lower_thread_priority(int nice) noexcept;

} // namespace lol::os
