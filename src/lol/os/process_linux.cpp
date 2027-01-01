#include "lol/os/process.hpp"

#if defined(__linux__)

#include "lol/os/fd.hpp"
#include "lol/os/file.hpp"

#include <arpa/inet.h>
#include <fcntl.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <poll.h>
#include <sched.h>
#include <sys/prctl.h>
#include <sys/random.h>
#include <sys/resource.h>
#include <sys/socket.h>
#include <sys/syscall.h>
#include <sys/wait.h>
#include <unistd.h>

#include <algorithm>
#include <array>
#include <cerrno>
#include <charconv>
#include <csignal>
#include <cstring>
#include <ctime>
#include <format>
#include <fstream>
#include <iterator>
#include <set>
#include <sstream>
#include <string_view>
#include <system_error>
#include <utility>

#ifdef __GLIBC__
#include <gnu/libc-version.h>
#endif

namespace lol::os {

bool prepare_tether() noexcept {
    return true;
}

bool tether() noexcept {
    return ::prctl(PR_SET_PDEATHSIG, SIGKILL) == 0;
}

bool tether_until_exec() noexcept {
    return tether();
}

bool untether() noexcept {
    return ::prctl(PR_SET_PDEATHSIG, 0) == 0;
}

int pipe2(int* fds, int flags) noexcept {
    return ::pipe2(fds, flags);
}

int close_range(unsigned first, unsigned last) noexcept {
    return static_cast<int>(::syscall(SYS_close_range, first, last, 0U));
}

bool reader_gone(int fd) noexcept {
    pollfd out{.fd = fd, .events = 0, .revents = 0};
    // A pipe says POLLERR, a socket (what Node gives a child as stdout) POLLHUP, a terminal both.
    return ::poll(&out, 1, 0) == 1 && (out.revents & (POLLHUP | POLLERR)) != 0;
}

bool peer_closed(int socket) noexcept {
    pollfd in{.fd = socket, .events = POLLRDHUP, .revents = 0};
    return ::poll(&in, 1, 0) == 1 && (in.revents & (POLLRDHUP | POLLHUP | POLLERR)) != 0;
}

std::optional<std::chrono::milliseconds> last_heard(int socket) noexcept {
    tcp_info info{};
    socklen_t size = sizeof info;
    if (::getsockopt(socket, IPPROTO_TCP, TCP_INFO, &info, &size) != 0) {
        return std::nullopt;
    }
    return std::chrono::milliseconds{std::min(info.tcpi_last_data_recv, info.tcpi_last_ack_recv)};
}

void notice_when_gone(int socket, int idle_s, int every_s, unsigned gone_after_ms) noexcept {
    const auto set = [socket](int option, const auto& value) {
        (void)::setsockopt(socket, IPPROTO_TCP, option, &value, sizeof value);
    };
    set(TCP_KEEPIDLE, idle_s);
    set(TCP_KEEPINTVL, every_s);
    set(TCP_USER_TIMEOUT, gone_after_ms); // the end of both kinds of silence
}

std::chrono::nanoseconds since_boot() noexcept {
    timespec now{};
    ::clock_gettime(CLOCK_BOOTTIME, &now);
    return std::chrono::seconds{now.tv_sec} + std::chrono::nanoseconds{now.tv_nsec};
}

int exit_fd(pid_t pid) noexcept {
    return static_cast<int>(::syscall(SYS_pidfd_open, pid, 0));
}

namespace {

// Of /proc/<pid>/stat, "pid (comm) state ppid pgrp session …"; comm may contain spaces and parens.
struct Stat {
    // Ended, whether or not it was waited for. The state is that of the first thread alone, which
    // can end before the others: then it is a zombie's, and more than one thread is left.
    bool dead = false;
    pid_t ppid = 0;
    pid_t pgrp = 0;
    pid_t session = 0;
    std::uint64_t ticks = 0; // of CPU: its own and those of the children it waited for
    std::uint64_t started = 0;
    std::string name{};
};

std::optional<Stat> parse_stat(std::string_view line) {
    const auto open = line.find('(');
    const auto close = line.rfind(')');
    if (open >= close || close == std::string_view::npos || close + 4 >= line.size()) {
        return std::nullopt;
    }
    constexpr std::size_t kMostOfName = 15; // a kernel thread's may be longer
    Stat s;
    s.name = line.substr(open + 1, std::min(close - open - 1, kMostOfName));
    const char state = line[close + 2];
    std::string_view rest = line.substr(close + 4);
    std::array<std::int64_t, 23> field{}; // numbered as proc(5) does
    for (std::size_t n = 4; n < field.size(); ++n) {
        const auto r = std::from_chars(rest.data(), rest.data() + rest.size(), field.at(n));
        if (r.ec != std::errc{}) {
            return std::nullopt;
        }
        rest.remove_prefix(
            std::min(static_cast<std::size_t>(r.ptr - rest.data()) + 1, rest.size()));
    }
    s.ppid = static_cast<pid_t>(field[4]);
    s.pgrp = static_cast<pid_t>(field[5]);
    s.session = static_cast<pid_t>(field[6]);
    s.dead = (state == 'Z' || state == 'X') && field[20] <= 1;
    s.ticks = static_cast<std::uint64_t>(field[14] + field[15] + field[16] + field[17]);
    s.started = static_cast<std::uint64_t>(field[22]);
    return s;
}

// A small file of the directory `dir`; empty when it is gone or not ours to read.
std::string read_at(int dir, const char* name) {
    // NOLINTNEXTLINE(cppcoreguidelines-pro-type-vararg): openat
    const Fd fd(::openat(dir, name, O_RDONLY | O_CLOEXEC));
    std::string out;
    std::array<char, 1024> buf{};
    while (fd) {
        const auto n = ::read(fd.get(), buf.data(), buf.size());
        if (n > 0) {
            out.append(buf.data(), static_cast<std::size_t>(n));
        }
        if (n >= 0 ? n < std::ssize(buf) : errno != EINTR) { // /proc fills a read when it can
            break;
        }
    }
    return out;
}

std::optional<Stat> stat_of(pid_t pid) {
    return parse_stat(read_at(AT_FDCWD, std::format("/proc/{}/stat", pid).c_str()));
}

// The directory is the process's own: what is read through it is never that of a later process with
// its number.
Fd open_proc(pid_t pid) {
    // NOLINTNEXTLINE(cppcoreguidelines-pro-type-vararg): open
    return Fd(::open(std::format("/proc/{}", pid).c_str(), O_RDONLY | O_DIRECTORY | O_CLOEXEC));
}

// Calls `each` with every number in /proc: every process there is. Async-signal-safe if `each` is.
template <typename Each>
void each_pid(Each each) {
    // NOLINTNEXTLINE(cppcoreguidelines-pro-type-vararg): open
    const Fd proc(::open("/proc", O_RDONLY | O_DIRECTORY | O_CLOEXEC));
    alignas(8) std::array<char, 32UZ * 1024> buf; // NOLINT(*-member-init): read_entries fills it
    while (proc) {
        const auto got = read_entries(proc.get(), buf);
        if (got <= 0) {
            return;
        }
        for (std::size_t at = 0; at < static_cast<std::size_t>(got);) {
            const auto entry = entry_at(buf.data(), at);
            at = entry.next;
            const std::string_view name = entry.name;
            pid_t pid = 0;
            const auto r = std::from_chars(name.data(), name.data() + name.size(), pid);
            if (r.ec == std::errc{} && r.ptr == name.data() + name.size()) {
                each(pid);
            }
        }
    }
}

std::vector<pid_t> pids() {
    std::vector<pid_t> out;
    each_pid([&out](pid_t pid) { out.push_back(pid); });
    return out;
}

// Those `asked` picks by their number alone, which is cheap, if their record says so too: a process
// may leave its group or its session between the two.
template <typename Asked, typename Is>
std::map<pid_t, Process> processes_if(Asked asked, Is is) {
    std::map<pid_t, Process> out;
    for (const pid_t pid : pids()) {
        auto s = asked(pid) ? stat_of(pid) : std::nullopt;
        if (!s) {
            continue;
        }
        Process process{.ppid = s->ppid,
                        .pgrp = s->pgrp,
                        .session = s->session,
                        .zombie = s->dead,
                        .started = s->started,
                        .name = std::move(s->name)};
        if (is(process)) {
            out.emplace_hint(out.end(), pid, std::move(process));
        }
    }
    return out;
}

// `wchar` of /proc/<pid>/io, that of the children it waited for included.
std::uint64_t written_in(std::string_view io) {
    constexpr std::string_view kKey = "wchar: ";
    std::uint64_t bytes = 0;
    if (const auto at = io.find(kKey); at != std::string_view::npos) {
        const auto value = io.substr(at + kKey.size());
        (void)std::from_chars(value.data(), value.data() + value.size(), bytes);
    }
    return bytes;
}

} // namespace

std::map<pid_t, Process> processes() {
    return processes_if([](pid_t) { return true; }, [](const Process&) { return true; });
}

std::map<pid_t, Process> group_of(pid_t pgid) {
    return processes_if([pgid](pid_t pid) { return ::getpgid(pid) == pgid; },
                        [pgid](const Process& p) { return p.pgrp == pgid; });
}

std::map<pid_t, Process> session_of(pid_t leader) {
    return processes_if([leader](pid_t pid) { return ::getsid(pid) == leader; },
                        [leader](const Process& p) { return p.session == leader && !p.zombie; });
}

std::map<pid_t, Process> led_by(std::span<const pid_t> leaders) {
    const auto among = [leaders](pid_t id) { return std::ranges::contains(leaders, id); };
    return processes_if(
        [&among](pid_t pid) { return among(::getsid(pid)) || among(::getpgid(pid)); },
        [&among](const Process& p) { return !p.zombie && (among(p.session) || among(p.pgrp)); });
}

bool signal_sessions(std::span<const pid_t> leaders, int signal) noexcept {
    bool any = false;
    each_pid([&](pid_t pid) {
        const pid_t session = ::getsid(pid);
        const pid_t group = ::getpgid(pid); // -1: it just ended, or nobody can say
        if (group > 0 && group != session && std::ranges::contains(leaders, session)) {
            any = ::kill(pid, signal) == 0 || any;
        }
    });
    return any;
}

std::optional<Usage> usage_of(pid_t pid, std::uint64_t started) {
    const auto dir = open_proc(pid);
    const auto now = dir ? parse_stat(read_at(dir.get(), "stat")) : std::nullopt;
    if (!now || now->started != started) {
        return std::nullopt;
    }
    static const auto per_second = static_cast<std::uint64_t>(std::max(::sysconf(_SC_CLK_TCK), 1L));
    return Usage{.cpu = std::chrono::nanoseconds(now->ticks * (1'000'000'000 / per_second)),
                 .written = written_in(read_at(dir.get(), "io"))};
}

std::optional<std::uint64_t> start_time(pid_t pid) {
    const auto stat = stat_of(pid);
    if (!stat || stat->dead) {
        return std::nullopt;
    }
    return stat->started;
}

std::optional<std::int64_t> boot_time(const std::filesystem::path& stat) {
    // btime sits after the per-CPU lines and the interrupt counts: far in on a big machine. All of
    // it, then: a cut file would leave the boot unknown.
    std::ifstream in(stat, std::ios::binary);
    if (!in) {
        return std::nullopt;
    }
    const std::string text{std::istreambuf_iterator<char>(in), {}};
    if (in.bad()) {
        return std::nullopt;
    }
    constexpr std::string_view kKey = "btime ";
    const std::string_view all = text;
    auto at = all.starts_with(kKey) ? 0 : all.find("\nbtime ");
    if (at == std::string_view::npos) {
        return std::nullopt;
    }
    at += all.starts_with(kKey) ? kKey.size() : kKey.size() + 1;
    const auto digits = all.substr(at);
    std::int64_t seconds = 0;
    const auto [ptr, ec] = std::from_chars(digits.data(), digits.data() + digits.size(), seconds);
    if (ec != std::errc{} || seconds <= 0) {
        return std::nullopt;
    }
    return seconds;
}

std::vector<std::filesystem::path> process_places() {
    std::vector<std::filesystem::path> out;
    for (const pid_t pid : pids()) {
        for (const auto* what : {"cwd", "exe"}) {
            std::error_code ec;
            auto place = std::filesystem::read_symlink(std::format("/proc/{}/{}", pid, what), ec);
            if (!ec) { // else gone, or another user's: not ours to see
                out.push_back(std::move(place));
            }
        }
    }
    return out;
}

namespace {

// The inodes of the sockets a process has open.
void add_sockets(pid_t pid, std::set<std::string>& inodes) {
    std::error_code ec;
    for (std::filesystem::directory_iterator it(std::format("/proc/{}/fd", pid), ec), end;
         !ec && it != end;
         it.increment(ec)) {
        std::error_code gone; // closed since it was listed
        const auto target = std::filesystem::read_symlink(it->path(), gone).string();
        constexpr std::string_view kSocket = "socket:[";
        if (target.starts_with(kSocket) && target.ends_with(']')) {
            inodes.insert(target.substr(kSocket.size(), target.size() - kSocket.size() - 1));
        }
    }
}

// `0100007F:1F90`, an address as /proc/net/tcp and tcp6 print it: 32-bit words in the machine's
// byte order, then the port.
std::optional<std::string> address_of(std::string_view hex) {
    const auto colon = hex.find(':');
    if (colon != 8 && colon != 32) {
        return std::nullopt;
    }
    std::array<std::uint32_t, 4> words{};
    for (std::size_t i = 0; i * 8 < colon; ++i) {
        const auto word = hex.substr(i * 8, 8);
        if (std::from_chars(word.data(), word.data() + word.size(), words.at(i), 16).ec !=
            std::errc{}) {
            return std::nullopt;
        }
    }
    std::uint16_t port = 0;
    const auto tail = hex.substr(colon + 1);
    if (std::from_chars(tail.data(), tail.data() + tail.size(), port, 16).ec != std::errc{}) {
        return std::nullopt;
    }
    if (std::ranges::all_of(words, [](std::uint32_t w) { return w == 0; })) {
        return std::format("*:{}", port);
    }
    std::array<char, INET6_ADDRSTRLEN> text{};
    const bool v4 = colon == 8;
    if (::inet_ntop(v4 ? AF_INET : AF_INET6, words.data(), text.data(), text.size()) == nullptr) {
        return std::nullopt;
    }
    return v4 ? std::format("{}:{}", text.data(), port) : std::format("[{}]:{}", text.data(), port);
}

// The addresses that the sockets `inodes` listen on, of a /proc/net/tcp or tcp6.
void add_listening(std::istream& in,
                   const std::set<std::string>& inodes,
                   std::set<std::string>& found) {
    std::string line;
    std::getline(in, line); // the header
    while (std::getline(in, line)) {
        // sl local remote state queues timer retransmits uid timeout inode
        std::istringstream fields(line);
        std::array<std::string, 10> f;
        for (auto& each : f) {
            fields >> each;
        }
        constexpr std::string_view kListen = "0A";
        if (f[3] == kListen && inodes.contains(f[9])) {
            if (auto address = address_of(f[1])) {
                found.insert(std::move(*address));
            }
        }
    }
}

} // namespace

std::vector<std::string> listening_on(std::span<const pid_t> pids) {
    std::set<std::string> inodes;
    for (const auto pid : pids) {
        add_sockets(pid, inodes);
    }
    std::set<std::string> found;
    if (inodes.empty()) {
        return {};
    }
    // Each member's own tables, once a network namespace: it may run in another than lol, and one
    // that has ended has none.
    std::set<std::string> read;
    for (const auto pid : pids) {
        std::error_code gone;
        const auto space =
            std::filesystem::read_symlink(std::format("/proc/{}/ns/net", pid), gone).string();
        if (gone || read.contains(space)) {
            continue;
        }
        for (const auto* table : {"tcp", "tcp6"}) {
            std::ifstream in(std::format("/proc/{}/net/{}", pid, table));
            if (in) {
                read.insert(space);
                add_listening(in, inodes, found);
            }
        }
    }
    return {found.begin(), found.end()};
}

std::optional<int> stand_in_for_init(pid_t pid) noexcept {
    if (pid != 1) {
        return std::nullopt;
    }
    sigset_t all{};
    sigset_t was{};
    sigfillset(&all);
    ::pthread_sigmask(SIG_SETMASK, &all, &was); // none is lost before it is waited for
    // Inherited as ignored, nobody is told how a child ended: before there is one.
    (void)::signal(SIGCHLD, SIG_DFL);
    const pid_t child = ::fork();
    if (child <= 0) { // lol; or no process to be had: then lol as it is
        ::pthread_sigmask(SIG_SETMASK, &was, nullptr);
        return std::nullopt;
    }
    for (;;) {
        int status = 0;
        for (pid_t ended = 0; (ended = ::waitpid(-1, &status, WNOHANG)) > 0;) {
            if (ended == child) {
                return WIFEXITED(status) ? WEXITSTATUS(status) : 128 + WTERMSIG(status);
            }
        }
        siginfo_t info{};
        const int signal = ::sigwaitinfo(&all, &info);
        const bool keyboard = info.si_code == SI_KERNEL && signal != SIGHUP;
        const bool stops = signal == SIGTSTP || signal == SIGTTIN || signal == SIGTTOU;
        if (signal > 0 && signal != SIGCHLD && !keyboard && !stops) {
            (void)::kill(child, signal);
        }
    }
}

std::string release() {
    std::ifstream in("/etc/os-release", std::ios::binary);
    return {std::istreambuf_iterator<char>(in), {}};
}

Libc libc() {
#ifdef __GLIBC__
    return {.name = "glibc", .version = ::gnu_get_libc_version()};
#else
    return {.name = "musl", .version = {}};
#endif
}

std::expected<std::filesystem::path, std::string> executable() {
    std::error_code ec;
    auto path = std::filesystem::canonical("/proc/self/exe", ec);
    if (!ec) {
        return path;
    }
    const auto why = ec.message();
    // Another file was put in its place, by an update: the kernel calls the old one so.
    constexpr std::string_view kGone = " (deleted)";
    auto was = std::filesystem::read_symlink("/proc/self/exe", ec).string();
    if (was.ends_with(kGone)) {
        was.resize(was.size() - kGone.size());
        if (std::filesystem::exists(was, ec)) {
            return was;
        }
    }
    return std::unexpected(std::format("cannot resolve /proc/self/exe: {}", why));
}

std::expected<std::filesystem::path, std::string> running_file() {
    return "/proc/self/exe";
}

bool random_bytes(std::span<char> out) noexcept {
    ssize_t got = 0;
    do {
        got = ::getrandom(out.data(), out.size(), 0);
    } while (got < 0 && errno == EINTR);
    return got == std::ssize(out);
}

bool lower_thread_priority(int nice) noexcept {
    // 0 = the calling thread (Linux schedules threads, not processes). Not SCHED_IDLE nor the
    // idle I/O class: on a busy box those starve the thread for seconds.
    const sched_param param{};
    // Not by libc's own function: musl's, in the binary that ships, only ever says ENOSYS.
    const bool cpu = ::syscall(SYS_sched_setscheduler, 0, SCHED_BATCH, &param) == 0 &&
                     ::setpriority(PRIO_PROCESS, static_cast<id_t>(::gettid()), nice) == 0;
    // ioprio_set(IOPRIO_WHO_PROCESS, this thread, best effort, lowest level): no glibc wrapper.
    constexpr int kWhoProcess = 1;
    constexpr int kClassBestEffort = 2;
    constexpr int kClassShift = 13;
    constexpr int kLowestLevel = 7;
    const bool io =
        ::syscall(
            SYS_ioprio_set, kWhoProcess, 0, (kClassBestEffort << kClassShift) | kLowestLevel) == 0;
    return cpu && io;
}

} // namespace lol::os

#endif
