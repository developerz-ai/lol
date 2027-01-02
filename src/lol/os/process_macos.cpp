#include "lol/os/process.hpp"

#if defined(__APPLE__)

#include "lol/os/fd.hpp"

#include <arpa/inet.h>
#include <dlfcn.h>
#include <fcntl.h>
#include <libproc.h>
#include <mach-o/dyld.h>
#include <mach/mach_time.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <notify.h>
#include <poll.h>
#include <pthread.h>
#include <pthread/qos.h>
#include <sys/event.h>
#include <sys/proc_info.h>
#include <sys/random.h>
#include <sys/resource.h>
#include <sys/socket.h>
#include <sys/sysctl.h>
#include <sys/wait.h>
#include <unistd.h>

#include <climits>

#include <algorithm>
#include <array>
#include <atomic>
#include <cerrno>
#include <csignal>
#include <cstring>
#include <ctime>
#include <format>
#include <mutex>
#include <set>
#include <string_view>
#include <system_error>

namespace lol::os {

// --- a fork ------------------------------------------------------------------------------------

namespace {

// macOS sets its library for notifications up at the first use, and localtime_r is one. A child
// that another thread forks right then has it half done for ever, and is killed as fork() returns
// there ("os_once_t is corrupt"): `gh` or `git` then ends without a word. So it is used here,
// before main and so before there is another thread; this call does nothing else.
[[gnu::constructor]] void set_up_before_any_fork() {
    (void)::notify_is_valid_token(0);
}

} // namespace

// --- the tether ----------------------------------------------------------------------------------

namespace {

// Where a child writes its pid before its exec: the pipe of this process's keeper; -1 before the
// first prepare_tether(). Read in forked children, so never behind the mutex.
std::atomic<int> g_keeper_pipe{-1};

// The keeper: what PR_SET_PDEATHSIG does on Linux, done by a process. It reads the pids of lol's
// children from the pipe and forgets each as it ends (kqueue tells it), so at the EOF, which is
// lol's end however it came, it kills only children that still run. Forked from a process with many
// threads: async-signal-safe calls only, no allocation, no locks.
[[noreturn]] void keep_children(int in, const sigset_t& mask) {
    // Its own session and deaf to what ends lol: only the EOF ends it, else a child outlives lol.
    (void)::setsid();
    for (const int sig : {SIGINT,
                          SIGHUP,
                          SIGQUIT,
                          SIGTSTP,
                          SIGPIPE,
                          SIGTTIN,
                          SIGTTOU,
                          SIGTERM,
                          SIGUSR1,
                          SIGUSR2,
                          SIGALRM}) {
        (void)::signal(sig, SIG_IGN);
    }
    (void)::pthread_sigmask(SIG_SETMASK, &mask, nullptr);
    (void)::chdir("/"); // a directory lol ran in can go
    // Nothing of lol's stays open here: a pipe or terminal held by this process would never close.
    const int null = ::open("/dev/null", O_RDWR | O_CLOEXEC);
    for (const int fd : {STDIN_FILENO, STDOUT_FILENO, STDERR_FILENO}) {
        (void)::dup2(null, fd);
    }
    const auto pipe = static_cast<unsigned>(in);
    if ((pipe > 3 && close_range(3, pipe - 1U) != 0) || close_range(pipe + 1U, ~0U) != 0) {
        ::_exit(1);
    }
    const int events = ::kqueue();
    struct kevent on_pipe{};
    EV_SET(&on_pipe, pipe, EVFILT_READ, EV_ADD, 0, 0, nullptr);
    if (events < 0 || ::kevent(events, &on_pipe, 1, nullptr, 0, nullptr) != 0) {
        ::_exit(1);
    }
    std::array<pid_t, 4096> children{}; // more than one user may run
    std::size_t count = 0;
    for (;;) {
        struct kevent event{};
        const int n = ::kevent(events, nullptr, 0, &event, 1, nullptr);
        if (n < 0 && errno != EINTR) {
            ::_exit(1);
        }
        if (n != 1) {
            continue;
        }
        if (event.filter == EVFILT_PROC) {
            for (std::size_t k = 0; k < count; ++k) {
                if (children[k] == static_cast<pid_t>(event.ident)) {
                    children[k] = children[--count];
                    break;
                }
            }
            continue;
        }
        pid_t child = 0; // written whole: far below PIPE_BUF
        const auto got = ::read(in, &child, sizeof child);
        if (got < 0 && errno == EINTR) {
            continue;
        }
        if (got != static_cast<ssize_t>(sizeof child)) {
            break; // lol is gone
        }
        struct kevent on_exit{};
        EV_SET(&on_exit, child, EVFILT_PROC, EV_ADD | EV_ONESHOT, NOTE_EXIT, 0, nullptr);
        if (count < children.size() && ::kevent(events, &on_exit, 1, nullptr, 0, nullptr) == 0) {
            children[count++] = child;
        } // else it has ended already
    }
    for (std::size_t k = 0; k < count; ++k) {
        (void)::kill(children[k], SIGKILL);
    }
    ::_exit(0);
}

} // namespace

bool prepare_tether() noexcept {
    static std::mutex mutex;
    static pid_t owner = -1; // a fork of this process has a copy of all this, and no keeper
    static pid_t keeper = -1;
    const std::scoped_lock lock(mutex);
    if (owner == ::getpid() && ::waitpid(keeper, nullptr, WNOHANG) == 0) {
        return true;
    }
    std::array<int, 2> made{-1, -1};
    if (::pipe(made.data()) != 0) {
        return false;
    }
    const Fd low_read{made[0]};
    const Fd low_write{made[1]};
    const Fd read{::fcntl(low_read.get(), F_DUPFD_CLOEXEC, 3)};
    Fd write{::fcntl(low_write.get(), F_DUPFD_CLOEXEC, 3)};
    if (!read || !write || ::fcntl(write.get(), F_SETNOSIGPIPE, 1) != 0) {
        return false;
    }
    // Signals wait until the keeper ignores them.
    sigset_t all{};
    sigset_t was{};
    sigfillset(&all);
    ::pthread_sigmask(SIG_SETMASK, &all, &was);
    const pid_t pid = ::fork();
    if (pid == 0) {
        keep_children(read.get(), was);
    }
    const int why = errno;
    ::pthread_sigmask(SIG_SETMASK, &was, nullptr);
    if (pid < 0) {
        errno = why;
        return false;
    }
    owner = ::getpid();
    keeper = pid;
    // Open for as long as this process lives; what was there is a dead keeper's, or the parent's.
    const Fd old{g_keeper_pipe.exchange(write.release())};
    return true;
}

bool tether() noexcept {
    const pid_t self = ::getpid();
    return ::write(g_keeper_pipe.load(), &self, sizeof self) == static_cast<ssize_t>(sizeof self);
}

bool tether_until_exec() noexcept {
    return true;
}

bool untether() noexcept {
    return true;
}

// --- descriptors ---------------------------------------------------------------------------------

int pipe2(int* fds, int flags) noexcept {
    if (::pipe(fds) != 0) {
        return -1;
    }
    for (int* fd : {&fds[0], &fds[1]}) {
        if (((flags & O_CLOEXEC) != 0 && ::fcntl(*fd, F_SETFD, FD_CLOEXEC) != 0) ||
            ((flags & O_NONBLOCK) != 0 && ::fcntl(*fd, F_SETFL, O_NONBLOCK) != 0)) {
            const int why = errno;
            ::close(fds[0]);
            ::close(fds[1]);
            errno = why;
            return -1;
        }
    }
    return 0;
}

int close_range(unsigned first, unsigned last) noexcept {
    // The descriptor limit is 10,240 and more: asking which are open is one call, not thousands.
    for (;;) {
        std::array<proc_fdinfo, 512> open{};
        const int bytes = ::proc_pidinfo(::getpid(), PROC_PIDLISTFDS, 0, open.data(), sizeof(open));
        if (bytes <= 0) {
            return -1;
        }
        const auto count = static_cast<std::size_t>(bytes) / sizeof(proc_fdinfo);
        bool closed = false;
        for (std::size_t k = 0; k < count; ++k) {
            const auto fd = static_cast<unsigned>(open[k].proc_fd);
            if (fd >= first && fd <= last) {
                (void)::close(open[k].proc_fd);
                closed = true;
            }
        }
        if (count < open.size()) {
            return 0;
        }
        if (!closed) {
            return -1; // the rest of the list is out of sight
        }
    }
}

bool reader_gone(int fd) noexcept {
    pollfd out{.fd = fd, .events = POLLOUT, .revents = 0}; // asked for nothing, it says nothing
    return ::poll(&out, 1, 0) == 1 && (out.revents & (POLLHUP | POLLERR)) != 0;
}

bool peer_closed(int socket) noexcept {
    pollfd in{.fd = socket, .events = POLLIN, .revents = 0}; // the end comes as POLLHUP beside it
    return ::poll(&in, 1, 0) == 1 && (in.revents & (POLLHUP | POLLERR)) != 0;
}

std::optional<std::chrono::milliseconds> last_heard(int /*socket*/) noexcept {
    return std::nullopt;
}

void notice_when_gone(int socket, int idle_s, int every_s, unsigned gone_after_ms) noexcept {
    const auto set = [socket](int option, int value) {
        (void)::setsockopt(socket, IPPROTO_TCP, option, &value, sizeof value);
    };
    const int gone_after_s = static_cast<int>(gone_after_ms / 1000);
    set(TCP_KEEPALIVE, idle_s);
    set(TCP_KEEPINTVL, every_s);
    set(TCP_KEEPCNT, std::max((gone_after_s - idle_s) / every_s, 1)); // questions not answered
    set(TCP_RXT_CONNDROPTIME, gone_after_s);                          // data not answered
}

std::chrono::nanoseconds since_boot() noexcept {
    timespec now{};
    ::clock_gettime(CLOCK_MONOTONIC, &now); // here it runs on through a sleep
    return std::chrono::seconds{now.tv_sec} + std::chrono::nanoseconds{now.tv_nsec};
}

int exit_fd(pid_t pid) noexcept {
    const int events = ::kqueue();
    if (events < 0) {
        return -1;
    }
    (void)::fcntl(events, F_SETFD, FD_CLOEXEC);
    struct kevent change{};
    EV_SET(&change, pid, EVFILT_PROC, EV_ADD, NOTE_EXIT, 0, nullptr);
    if (::kevent(events, &change, 1, nullptr, 0, nullptr) == 0) {
        return events;
    }
    if (errno == ESRCH) { // it has ended already: say so at once
        std::array<struct kevent, 2> now{};
        EV_SET(&now[0], 0, EVFILT_USER, EV_ADD, 0, 0, nullptr);
        EV_SET(&now[1], 0, EVFILT_USER, 0, NOTE_TRIGGER, 0, nullptr);
        if (::kevent(events, now.data(), 2, nullptr, 0, nullptr) == 0) {
            return events;
        }
    }
    const int why = errno;
    ::close(events);
    errno = why;
    return -1;
}

// --- the processes there are
// -----------------------------------------------------------------------

namespace {

std::uint64_t micros(const timeval& t) {
    return (static_cast<std::uint64_t>(t.tv_sec) * 1'000'000) +
           static_cast<std::uint64_t>(t.tv_usec);
}

// The kernel's record of each process `what` and `which` name (KERN_PROC_ALL, KERN_PROC_PID).
std::vector<kinfo_proc> records(int what, int which) {
    std::array<int, 4> name{CTL_KERN, KERN_PROC, what, which};
    std::vector<kinfo_proc> out;
    for (int tries = 0; tries < 5; ++tries) {
        std::size_t bytes = 0;
        if (::sysctl(name.data(), name.size(), nullptr, &bytes, nullptr, 0) != 0) {
            return {};
        }
        out.resize((bytes / sizeof(kinfo_proc)) + 16); // some may start before the next call
        bytes = out.size() * sizeof(kinfo_proc);
        if (::sysctl(name.data(), name.size(), out.data(), &bytes, nullptr, 0) == 0) {
            out.resize(bytes / sizeof(kinfo_proc));
            return out;
        }
        if (errno != ENOMEM) {
            return {};
        }
    }
    return {};
}

std::chrono::nanoseconds from_ticks(std::uint64_t ticks) {
    static const mach_timebase_info_data_t base = [] {
        mach_timebase_info_data_t b{.numer = 1, .denom = 1};
        (void)::mach_timebase_info(&b);
        return b;
    }();
    return std::chrono::nanoseconds(static_cast<std::int64_t>(ticks * base.numer / base.denom));
}

} // namespace

namespace {

std::map<pid_t, Process> told_by(const std::vector<kinfo_proc>& found) {
    std::map<pid_t, Process> out;
    for (const auto& r : found) {
        const pid_t pid = r.kp_proc.p_pid;
        // The record holds a kernel address for it; of a zombie the call says nothing.
        const pid_t session = ::getsid(pid);
        out.emplace(
            pid,
            Process{.ppid = r.kp_eproc.e_ppid,
                    .pgrp = r.kp_eproc.e_pgid,
                    .session = session < 0 ? 0 : session,
                    .zombie = r.kp_proc.p_stat == SZOMB,
                    .started = micros(r.kp_proc.p_starttime),
                    // Its end is a NUL, or that of the field.
                    .name = std::string(static_cast<const char*>(r.kp_proc.p_comm),
                                        ::strnlen(static_cast<const char*>(r.kp_proc.p_comm),
                                                  std::min(sizeof r.kp_proc.p_comm, 15UZ)))});
    }
    return out;
}

} // namespace

std::map<pid_t, Process> processes() {
    return told_by(records(KERN_PROC_ALL, 0));
}

std::map<pid_t, Process> group_of(pid_t pgid) {
    auto out = told_by(records(KERN_PROC_PGRP, pgid));
    // The kernel picks them first and fills in their records after: one may have left in between.
    std::erase_if(out, [pgid](const auto& p) { return p.second.pgrp != pgid && !p.second.zombie; });
    return out;
}

std::map<pid_t, Process> session_of(pid_t leader) {
    auto out = processes();
    std::erase_if(
        out, [leader](const auto& p) { return p.second.session != leader || p.second.zombie; });
    return out;
}

std::map<pid_t, Process> led_by(std::span<const pid_t> leaders) {
    const auto among = [leaders](pid_t id) { return std::ranges::contains(leaders, id); };
    auto out = processes();
    std::erase_if(out, [&among](const auto& p) {
        return p.second.zombie || (!among(p.second.session) && !among(p.second.pgrp));
    });
    return out;
}

bool signal_sessions(std::span<const pid_t> leaders, int signal) noexcept {
    std::array<pid_t, 16384> pids; // NOLINT(*-member-init): the kernel fills it; more than may run
    const int bytes = ::proc_listpids(PROC_ALL_PIDS, 0, pids.data(), sizeof pids);
    bool any = false;
    for (std::size_t i = 0; bytes > 0 && i < static_cast<std::size_t>(bytes) / sizeof(pid_t); ++i) {
        const pid_t session = pids.at(i) > 0 ? ::getsid(pids.at(i)) : -1;
        const pid_t group = session > 0 ? ::getpgid(pids.at(i)) : -1; // -1: nobody can say
        if (group > 0 && group != session && std::ranges::contains(leaders, session)) {
            any = ::kill(pids.at(i), signal) == 0 || any;
        }
    }
    return any;
}

std::optional<Usage> usage_of(pid_t pid, std::uint64_t started) {
    rusage_info_v4 used{};
    // NOLINTNEXTLINE(cppcoreguidelines-pro-type-reinterpret-cast): proc_pid_rusage's signature
    if (::proc_pid_rusage(pid, RUSAGE_INFO_V4, reinterpret_cast<rusage_info_t*>(&used)) != 0) {
        return std::nullopt;
    }
    // Asked after: it was that process all the while. One that has ended counts until its parent
    // waited for it and counts it as its own, or a command would seem to have worked less by then.
    const auto found = records(KERN_PROC_PID, pid);
    if (found.empty() || found.front().kp_proc.p_pid != pid ||
        micros(found.front().kp_proc.p_starttime) != started) {
        return std::nullopt;
    }
    return Usage{.cpu = from_ticks(used.ri_user_time + used.ri_system_time +
                                   used.ri_child_user_time + used.ri_child_system_time),
                 .written = used.ri_logical_writes};
}

std::optional<std::uint64_t> start_time(pid_t pid) {
    const auto found = records(KERN_PROC_PID, pid);
    if (found.empty() || found.front().kp_proc.p_pid != pid ||
        found.front().kp_proc.p_stat == SZOMB) {
        return std::nullopt;
    }
    return micros(found.front().kp_proc.p_starttime);
}

std::optional<std::int64_t> boot_time(const std::filesystem::path& /*stat*/) {
    std::array<int, 2> name{CTL_KERN, KERN_BOOTTIME};
    timeval at{};
    std::size_t bytes = sizeof at;
    if (::sysctl(name.data(), name.size(), &at, &bytes, nullptr, 0) != 0 || at.tv_sec <= 0) {
        return std::nullopt;
    }
    return at.tv_sec;
}

std::vector<std::filesystem::path> process_places() {
    std::vector<std::filesystem::path> out;
    for (const auto& r : records(KERN_PROC_ALL, 0)) {
        const pid_t pid = r.kp_proc.p_pid;
        proc_vnodepathinfo at{};
        if (::proc_pidinfo(pid, PROC_PIDVNODEPATHINFO, 0, &at, sizeof at) ==
                static_cast<int>(sizeof at) &&
            at.pvi_cdir.vip_path[0] != '\0') { // else gone, or another user's: not ours to see
            out.emplace_back(static_cast<const char*>(at.pvi_cdir.vip_path));
        }
        std::array<char, PROC_PIDPATHINFO_MAXSIZE> exe{};
        if (::proc_pidpath(pid, exe.data(), exe.size()) > 0) {
            out.emplace_back(exe.data());
        }
    }
    return out;
}

namespace {

// `127.0.0.1:8000`, `[::1]:5173`, `*:8080`: where a listening TCP socket is.
std::optional<std::string> address_of(const in_sockinfo& at) {
    const auto port = ntohs(static_cast<std::uint16_t>(at.insi_lport));
    std::array<char, INET6_ADDRSTRLEN> text{};
    if ((at.insi_vflag & INI_IPV6) != 0) {
        const in6_addr& ip = at.insi_laddr.ina_6;
        if (std::ranges::all_of(ip.s6_addr, [](std::uint8_t b) { return b == 0; })) {
            return std::format("*:{}", port);
        }
        return ::inet_ntop(AF_INET6, &ip, text.data(), text.size()) == nullptr
                   ? std::nullopt
                   : std::optional{std::format("[{}]:{}", text.data(), port)};
    }
    const in_addr& ip = at.insi_laddr.ina_46.i46a_addr4;
    if (ip.s_addr == INADDR_ANY) {
        return std::format("*:{}", port);
    }
    return ::inet_ntop(AF_INET, &ip, text.data(), text.size()) == nullptr
               ? std::nullopt
               : std::optional{std::format("{}:{}", text.data(), port)};
}

} // namespace

std::vector<std::string> listening_on(std::span<const pid_t> pids) {
    std::set<std::string> found;
    for (const pid_t pid : pids) {
        const int room = ::proc_pidinfo(pid, PROC_PIDLISTFDS, 0, nullptr, 0);
        if (room <= 0) {
            continue; // gone, or another user's
        }
        std::vector<proc_fdinfo> open(static_cast<std::size_t>(room) / sizeof(proc_fdinfo));
        const int bytes = ::proc_pidinfo(pid, PROC_PIDLISTFDS, 0, open.data(), room);
        open.resize(static_cast<std::size_t>(std::max(bytes, 0)) / sizeof(proc_fdinfo));
        for (const auto& fd : open) {
            socket_fdinfo socket{};
            if (fd.proc_fdtype != PROX_FDTYPE_SOCKET ||
                ::proc_pidfdinfo(pid, fd.proc_fd, PROC_PIDFDSOCKETINFO, &socket, sizeof socket) !=
                    static_cast<int>(sizeof socket) ||
                socket.psi.soi_kind != SOCKINFO_TCP ||
                socket.psi.soi_proto.pri_tcp.tcpsi_state != TSI_S_LISTEN) {
                continue;
            }
            if (auto address = address_of(socket.psi.soi_proto.pri_tcp.tcpsi_ini)) {
                found.insert(std::move(*address));
            }
        }
    }
    return {found.begin(), found.end()};
}

// --- lol itself
// ------------------------------------------------------------------------------------

std::optional<int> stand_in_for_init(pid_t /*pid*/) noexcept {
    return std::nullopt;
}

std::string release() {
    std::array<char, 64> version{};
    std::size_t bytes = version.size() - 1;
    if (::sysctlbyname("kern.osproductversion", version.data(), &bytes, nullptr, 0) != 0) {
        return "ID=macos\n";
    }
    return std::format("ID=macos\nVERSION_ID={}\n", version.data());
}

Libc libc() {
    return {.name = "libSystem", .version = {}};
}

std::expected<std::filesystem::path, std::string> executable() {
    std::uint32_t size = 0;
    (void)::_NSGetExecutablePath(nullptr, &size); // says how long it is
    std::string raw(size, '\0');
    if (::_NSGetExecutablePath(raw.data(), &size) != 0) {
        return std::unexpected(std::string{"cannot tell where the running program is"});
    }
    std::error_code ec;
    auto path = std::filesystem::canonical(raw.c_str(), ec);
    if (ec) {
        return std::unexpected(std::format("cannot resolve the running program: {}", ec.message()));
    }
    return path;
}

std::expected<std::filesystem::path, std::string> running_file() {
    return executable();
}

bool random_bytes(std::span<char> out) noexcept {
    return ::getentropy(out.data(), out.size()) == 0;
}

bool lower_thread_priority(int /*nice*/) noexcept {
    // Utility, not background: background I/O is held back for as long as anything else reads. The
    // class covers the disk too; setiopolicy_np on top of it would take the class away again.
    return ::pthread_set_qos_class_self_np(QOS_CLASS_UTILITY, 0) == 0;
}

} // namespace lol::os

// Every thread's stack, unless it asks for a size: macOS gives 512 KiB, Linux 8 MiB, and what reads
// a deeply nested page needs more than the first. libc++, Asio and lol itself, all linked in, find
// this one; the system's libraries do not. Only what is used of it takes memory.
extern "C" int
pthread_create(pthread_t* thread, const pthread_attr_t* how, void* (*run)(void*), void* with) {
    using Create = int (*)(pthread_t*, const pthread_attr_t*, void* (*)(void*), void*);
    // NOLINTNEXTLINE(cppcoreguidelines-pro-type-reinterpret-cast): dlsym knows no types
    static const auto system = reinterpret_cast<Create>(::dlsym(RTLD_NEXT, "pthread_create"));
    if (how != nullptr) {
        return system(thread, how, run, with);
    }
    constexpr std::size_t kStack = 8UZ * 1024 * 1024;
    pthread_attr_t roomy{};
    if (const int failed = ::pthread_attr_init(&roomy); failed != 0) {
        return failed;
    }
    (void)::pthread_attr_setstacksize(&roomy, kStack);
    const int result = system(thread, &roomy, run, with);
    (void)::pthread_attr_destroy(&roomy);
    return result;
}

#endif
