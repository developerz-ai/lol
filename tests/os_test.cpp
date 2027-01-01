// The platform seam (src/lol/os): each promise of its two headers, held on every platform.
#include "lol/os/fd.hpp"
#include "lol/os/file.hpp"
#include "lol/os/process.hpp"

#include "support/children.hpp"
#include "support/platform.hpp"
#include "support/temp_dir.hpp"
#include <arpa/inet.h>
#include <dirent.h>
#include <fcntl.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <poll.h>
#include <pthread.h>
#include <sys/socket.h>
#include <sys/wait.h>
#include <unistd.h>
#if defined(__linux__)
#include <sys/prctl.h>
#endif

#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>

#include <algorithm>
#include <array>
#include <cerrno>
#include <chrono>
#include <csignal>
#include <ctime>
#include <filesystem>
#include <format>
#include <fstream>
#include <functional>
#include <iterator>
#include <limits>
#include <map>
#include <optional>
#include <set>
#include <string>
#include <thread>
#include <utility>
#include <vector>

namespace fs = std::filesystem;
namespace os = lol::os;
using lol::test::TempDir;
using namespace std::chrono_literals;

namespace {

void write(const fs::path& p, std::string_view text) {
    std::ofstream(p) << text;
}

std::string read(const fs::path& p) {
    std::ifstream in(p);
    return {std::istreambuf_iterator<char>(in), {}};
}

bool is_open(int fd) {
    return ::fcntl(fd, F_GETFD) >= 0;
}

os::Fd open_dir(const fs::path& p) {
    return os::Fd{::open(p.c_str(), O_RDONLY | O_DIRECTORY | O_CLOEXEC)};
}

// A child that runs `body`; killed and reaped on every exit of the test.
class Forked {
public:
    template <class F>
    explicit Forked(F&& body) : pid_(::fork()) {
        if (pid_ == 0) {
            body();
            ::_exit(0);
        }
    }

    Forked(const Forked&) = delete;
    Forked& operator=(const Forked&) = delete;
    Forked(Forked&&) = delete;
    Forked& operator=(Forked&&) = delete;

    ~Forked() { kill(); }

    void kill() {
        if (pid_ > 0) {
            ::kill(pid_, SIGKILL);
            ::waitpid(pid_, nullptr, 0);
            pid_ = -1;
        }
    }

    [[nodiscard]] pid_t pid() const { return pid_; }

private:
    pid_t pid_;
};

#if defined(__linux__)
// Called with a process's pid between the look at its group or session number and what lol does
// next. The seam is libc's: the two calls below, this program's own, win over it.
std::function<void(pid_t)> after_number;

class AfterNumber {
public:
    explicit AfterNumber(std::function<void(pid_t)> act) { after_number = std::move(act); }

    AfterNumber(const AfterNumber&) = delete;
    AfterNumber& operator=(const AfterNumber&) = delete;
    AfterNumber(AfterNumber&&) = delete;
    AfterNumber& operator=(AfterNumber&&) = delete;

    ~AfterNumber() { after_number = nullptr; }
};

pid_t number_of(long call, pid_t pid) {
    const auto number = static_cast<pid_t>(::syscall(call, pid));
    if (after_number) {
        after_number(pid);
    }
    return number;
}
#endif

bool readable_within(int fd, int ms) {
    pollfd p{.fd = fd, .events = POLLIN, .revents = 0};
    return ::poll(&p, 1, ms) == 1;
}

// A TCP socket that listens on `address`, a port of the kernel's choice; and that port.
template <class Address>
std::pair<os::Fd, int> listener(int family, Address address, in_port_t Address::* port) {
    os::Fd fd{::socket(family, SOCK_STREAM, 0)};
    socklen_t size = sizeof address;
    auto* raw = reinterpret_cast<sockaddr*>(&address); // NOLINT(*-reinterpret-cast): BSD sockets
    if (!fd || ::bind(fd.get(), raw, size) != 0 || ::listen(fd.get(), 1) != 0 ||
        ::getsockname(fd.get(), raw, &size) != 0) {
        return {};
    }
    return {std::move(fd), ntohs(address.*port)};
}

} // namespace

#if defined(__linux__)
extern "C" pid_t getpgid(pid_t pid) noexcept {
    return number_of(SYS_getpgid, pid);
}

extern "C" pid_t getsid(pid_t pid) noexcept {
    return number_of(SYS_getsid, pid);
}
#endif

TEST_CASE("os: a tethered child ends with its parent, across its exec", "[os]") {
    std::array<int, 2> pipe{-1, -1};
    REQUIRE(os::pipe2(pipe.data(), O_CLOEXEC) == 0);
    Forked parent([&] {
        for (int n = 0; n < 2; ++n) { // the second one too, and with the first still there
            if (!os::prepare_tether()) {
                ::_exit(1);
            }
            const pid_t child = ::fork();
            if (child == 0) {
                if (os::tether()) {
                    ::execl("/bin/sleep", "sleep", "60", nullptr);
                }
                ::_exit(1);
            }
            (void)!::write(pipe[1], &child, sizeof child);
        }
        ::pause();
    });
    ::close(pipe[1]);
    std::array<pid_t, 2> children{};
    for (auto& child : children) {
        REQUIRE(::read(pipe[0], &child, sizeof child) == static_cast<ssize_t>(sizeof child));
    }
    ::close(pipe[0]);
    // Both have their sleep running: one that is not tethered yet would outlive its parent.
    const auto own = lol::test::program_of(::getpid());
    const auto ready = std::chrono::steady_clock::now() + 5s;
    for (const pid_t child : children) {
        while (lol::test::program_of(child) == own && std::chrono::steady_clock::now() < ready) {
            std::this_thread::sleep_for(5ms);
        }
        CHECK(lol::test::program_of(child) != own);
        CHECK(os::start_time(child));
    }
    parent.kill();
    const auto end = std::chrono::steady_clock::now() + 5s;
    for (const pid_t child : children) {
        while (os::start_time(child) && std::chrono::steady_clock::now() < end) {
            std::this_thread::sleep_for(5ms);
        }
        CHECK_FALSE(os::start_time(child));
    }
}

TEST_CASE("os: close_range closes its range and nothing beside it, however many are open", "[os]") {
    // In a child: the range is wide, and the test's own descriptors are none of its business.
    Forked child([] {
        const os::Fd low{::open("/dev/null", O_RDONLY)};
        std::vector<int> open;
        for (int n = 0; n < 700; ++n) {
            open.push_back(::fcntl(low.get(), F_DUPFD, 200));
        }
        const auto [first, last] = std::ranges::minmax(open);
        if (first < 0 || os::close_range(static_cast<unsigned>(first) + 1U,
                                         static_cast<unsigned>(last) - 1U) != 0) {
            ::_exit(errno == ENOSYS || errno == EPERM ? 2 : 1); // an old kernel, a sandbox
        }
        const auto left = std::ranges::count_if(open, is_open);
        if (left != 2 || !is_open(first) || !is_open(last) || !is_open(low.get())) {
            ::_exit(3);
        }
        ::_exit(os::close_range(static_cast<unsigned>(first), ~0U) == 0 && !is_open(last) ? 0 : 4);
    });
    int status = 0;
    REQUIRE(::waitpid(child.pid(), &status, 0) == child.pid());
    REQUIRE(WIFEXITED(status));
    if (WEXITSTATUS(status) == 2) {
        SKIP("this kernel has no close_range");
    }
    CHECK(WEXITSTATUS(status) == 0);
}

TEST_CASE("os: pipe2 gives both ends their flags", "[os]") {
    std::array<int, 2> pipe{-1, -1};
    REQUIRE(os::pipe2(pipe.data(), O_CLOEXEC | O_NONBLOCK) == 0);
    for (const int fd : pipe) {
        CHECK(::fcntl(fd, F_GETFD) == FD_CLOEXEC);
        CHECK((::fcntl(fd, F_GETFL) & O_NONBLOCK) != 0);
        ::close(fd);
    }
}

TEST_CASE("os: reader_gone tells a pipe that is full from one nobody reads", "[os]") {
    std::array<int, 2> pipe{-1, -1};
    REQUIRE(os::pipe2(pipe.data(), O_CLOEXEC | O_NONBLOCK) == 0);
    CHECK_FALSE(os::reader_gone(pipe[1]));
    const std::string block(4096, 'x');
    while (::write(pipe[1], block.data(), block.size()) > 0) {
    }
    CHECK_FALSE(os::reader_gone(pipe[1]));
    ::close(pipe[0]);
    CHECK(os::reader_gone(pipe[1]));
    ::close(pipe[1]);
}

TEST_CASE("os: reader_gone knows a socket nobody reads, as a Node program gives lol", "[os]") {
    std::array<int, 2> pair{-1, -1};
    REQUIRE(::socketpair(AF_UNIX, SOCK_STREAM, 0, pair.data()) == 0);
    CHECK_FALSE(os::reader_gone(pair[1]));
    REQUIRE(::shutdown(pair[0], SHUT_WR) == 0); // it says nothing more, and still reads
    CHECK_FALSE(os::reader_gone(pair[1]));
    ::close(pair[0]);
    CHECK(os::reader_gone(pair[1]));
    ::close(pair[1]);
}

TEST_CASE("os: exit_fd is readable when the child has ended, before or after it was asked for",
          "[os]") {
    Forked child([] { ::pause(); });
    const os::Fd running{os::exit_fd(child.pid())};
    REQUIRE(running);
    CHECK_FALSE(readable_within(running.get(), 50));
    ::kill(child.pid(), SIGKILL);
    CHECK(readable_within(running.get(), 5000));
    // Not reaped yet, so the number is still the child's.
    const os::Fd ended{os::exit_fd(child.pid())};
    REQUIRE(ended);
    CHECK(readable_within(ended.get(), 5000));
}

TEST_CASE("os: processes tells who this process is, and a zombie from a live child", "[os]") {
    Forked child([] { ::_exit(0); });
    siginfo_t info{};
    REQUIRE(::waitid(P_PID, static_cast<id_t>(child.pid()), &info, WEXITED | WNOWAIT) == 0);
    const auto all = os::processes();
    REQUIRE(all.contains(::getpid()));
    const auto& me = all.at(::getpid());
    CHECK(me.ppid == ::getppid());
    CHECK(me.pgrp == ::getpgrp());
    CHECK(me.session == ::getsid(0));
    CHECK_FALSE(me.zombie);
    CHECK(os::start_time(::getpid()) == me.started);
    REQUIRE(all.contains(child.pid()));
    CHECK(all.at(child.pid()).zombie);
    CHECK(all.at(child.pid()).ppid == ::getpid());
    CHECK_FALSE(os::start_time(child.pid()));
}

#if defined(__linux__)
TEST_CASE("os: a process whose first thread has ended runs as long as another does", "[os]") {
    const Forked child([] {
        ::setpgid(0, 0);
        std::thread([] { ::pause(); }).detach();
        // This thread alone, and not by pthread_exit: that unwinds, into the test's own catch.
        ::syscall(SYS_exit, 0); // NOLINT(cppcoreguidelines-pro-type-vararg)
    });
    // Its state is that of its first thread: a zombie's from then on.
    const auto first_ended = [&] {
        std::ifstream stat(std::format("/proc/{}/stat", child.pid()));
        const std::string line{std::istreambuf_iterator<char>(stat), {}};
        return line.contains(") Z ");
    };
    for (int tries = 0; tries < 500 && !first_ended(); ++tries) {
        std::this_thread::sleep_for(std::chrono::milliseconds{10});
    }
    REQUIRE(first_ended());
    CHECK(os::start_time(child.pid()));
    CHECK(os::group_runs(child.pid()));
}
#endif

TEST_CASE("os: a group is who is in it, zombies too, a session who still runs in it", "[os]") {
    const Forked other([] { ::pause(); }); // in this process's group and session
    std::array<int, 2> ready{-1, -1};
    REQUIRE(os::pipe2(ready.data(), O_CLOEXEC) == 0);
    const os::Fd told{ready[0]};
    os::Fd tell{ready[1]};
    std::array<int, 2> held{-1, -1};
    REQUIRE(os::pipe2(held.data(), O_CLOEXEC) == 0);
    const os::Fd hold{held[0]};
    const os::Fd let_go{held[1]}; // the end of the test, however it comes, ends the member
    const Forked leader([&] {
        ::setsid();
        if (::fork() == 0) { // the session's, in a group of its own
            ::setpgid(0, 0);
            ::close(held[1]);
            const pid_t self = ::getpid();
            (void)!::write(tell.get(), &self, sizeof self);
            char none = 0;
            (void)!::read(hold.get(), &none, 1);
            ::_exit(0);
        }
        ::_exit(0); // a zombie from here on
    });
    tell.reset(); // with no member to write its number, the read below ends
    pid_t member = 0;
    REQUIRE(::read(told.get(), &member, sizeof member) == static_cast<ssize_t>(sizeof member));
    siginfo_t info{};
    REQUIRE(::waitid(P_PID, static_cast<id_t>(leader.pid()), &info, WEXITED | WNOWAIT) == 0);

    const auto group = os::group_of(leader.pid());
    REQUIRE(group.size() == 1);
    REQUIRE(group.contains(leader.pid()));
    CHECK(group.at(leader.pid()).zombie);

    const auto session = os::session_of(leader.pid());
    CHECK(session.size() == 1); // not the leader: a zombie, whose session macOS does not say
    REQUIRE(session.contains(member));
    CHECK(session.at(member).pgrp == member);
    CHECK_FALSE(session.at(member).zombie);

    CHECK_FALSE(os::group_runs(leader.pid())); // zombies alone
    CHECK(os::group_runs(member));
    CHECK(os::group_runs(std::numeric_limits<pid_t>::max())); // nobody to be seen: one may

    CHECK(os::group_of(::getpgrp()).contains(other.pid()));
    CHECK(os::session_of(::getsid(0)).contains(other.pid()));
}

TEST_CASE("os: signal_sessions reaches who left the leader's group, and nobody else", "[os]") {
    std::array<int, 2> ready{-1, -1};
    REQUIRE(os::pipe2(ready.data(), O_CLOEXEC) == 0);
    const os::Fd told{ready[0]};
    os::Fd tell{ready[1]}; // held by the member as long as it runs
    const Forked leader([&] {
        ::setsid();
        const pid_t member = ::fork();
        ::setpgid(member, member);
        if (member == 0) {
            (void)!::write(tell.get(), "x", 1);
            ::alarm(60); // should nobody end it
        } else {
            tell.reset();
        }
        for (;;) { // the end of a child may end a pause
            ::pause();
        }
    });
    tell.reset();
    char word = 0;
    REQUIRE(::read(told.get(), &word, 1) == 1);
    const std::array leaders{leader.pid()};
    CHECK(os::groups_of_session(leader.pid()).size() == 2);
    CHECK(os::led_by(leaders).size() == 2);
    const auto both = os::led_by(std::array{leader.pid(), ::getpgrp()}); // one look for the two
    CHECK(both.size() >= 3);
    CHECK(both.contains(leader.pid()));
    CHECK(both.contains(::getpid()));
    CHECK(os::led_by({}).empty());
    CHECK_FALSE(os::signal_sessions(std::array{pid_t{0x3ffffffe}}, 0)); // above pid_max
    CHECK(os::signal_sessions(leaders, 0));                             // it only looks
    CHECK_FALSE(readable_within(told.get(), 50));
    CHECK(os::signal_sessions(leaders, SIGKILL));
    CHECK(readable_within(told.get(), 3000));
    siginfo_t info{}; // what became of the leader, should it not run
    (void)::waitid(P_PID, static_cast<id_t>(leader.pid()), &info, WEXITED | WNOWAIT | WNOHANG);
    CAPTURE(info.si_pid, info.si_code, info.si_status, ::kill(leader.pid(), 0));
    CHECK(info.si_pid == 0);
    CHECK(os::start_time(leader.pid()));
}

TEST_CASE("os: who leaves a group or a session while it is read is not in it", "[os]") {
    // Listed with the group it had gone to, it was signalled there.
#if defined(__linux__)
    const bool of_session = GENERATE(false, true);
    CAPTURE(of_session);
    const pid_t ours = of_session ? ::getsid(0) : ::getpgrp();
    std::array<int, 2> ends{-1, -1};
    REQUIRE(::socketpair(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0, ends.data()) == 0);
    const os::Fd here{ends[0]};
    os::Fd there{ends[1]};
    const Forked leaver([&there] { // told to, it leaves both, and says so
        char word = 0;
        (void)!::read(there.get(), &word, 1);
        ::setsid();
        (void)!::write(there.get(), &word, 1);
        ::pause();
    });
    there.reset(); // should it end, the read below does too
    bool left = false;
    const AfterNumber leave([&](pid_t pid) {
        if (pid == leaver.pid() && !left) {
            char word = 'x';
            left = ::write(here.get(), &word, 1) == 1 && ::read(here.get(), &word, 1) == 1;
        }
    });
    const auto found = of_session ? os::session_of(ours) : os::group_of(ours);
    CHECK(left);
    CHECK(found.contains(::getpid()));
    CHECK_FALSE(found.contains(leaver.pid()));
#else
    // The kernel looks twice itself, and nothing gets in between by a plan: only by chance.
    const Forked wanderer([home = ::getpgrp()] {
        for (;;) {
            ::setpgid(0, 0);
            ::setpgid(0, home);
        }
    });
    for (int i = 0; i < 500; ++i) {
        const auto group = os::group_of(::getpgrp());
        const auto it = group.find(wanderer.pid());
        REQUIRE((it == group.end() || it->second.pgrp == ::getpgrp()));
    }
#endif
}

#if defined(__linux__)
TEST_CASE("os: the first process of a container waits for orphans and passes signals on", "[os]") {
    // As pid 1 lol left each command's orphans zombies: a container with a limit of 60 processes
    // could start none after 16 steps.
    REQUIRE_FALSE(os::stand_in_for_init()); // any other process is none
    const bool killed = GENERATE(false, true);
    CAPTURE(killed);
    std::array<int, 2> ends{-1, -1};
    REQUIRE(os::pipe2(ends.data(), O_CLOEXEC) == 0);
    const os::Fd told{ends[0]};
    os::Fd tell{ends[1]};
    const pid_t first = ::fork();
    REQUIRE(first >= 0);
    if (first == 0) {
        ::prctl(PR_SET_CHILD_SUBREAPER, 1); // what being pid 1 means for orphans
        if (const auto status = os::stand_in_for_init(1)) {
            ::_exit(*status);
        }
        ::alarm(20); // its end when no signal comes
        sigset_t term{};
        sigemptyset(&term);
        sigaddset(&term, SIGTERM);
        ::pthread_sigmask(SIG_BLOCK, &term, nullptr);
        for (int i = 0; i < 20; ++i) {
            const pid_t parent = ::fork();
            if (parent == 0) {
                const pid_t soon_gone = ::getpid();
                if (::fork() == 0) {
                    while (::getppid() == soon_gone) {
                        ::usleep(100); // until it is an orphan
                    }
                }
                ::_exit(0);
            }
            ::waitpid(parent, nullptr, 0);
        }
        const pid_t self = ::getpid();
        (void)!::write(tell.get(), &self, sizeof self);
        int got = 0;
        ::sigwait(&term, &got);
        ::_exit(7);
    }
    tell.reset();
    pid_t second = 0; // where lol goes on
    REQUIRE(::read(told.get(), &second, sizeof second) == static_cast<ssize_t>(sizeof second));
    const auto give_up = std::chrono::steady_clock::now() + 10s;
    while (lol::test::children_of(first).size() > 1 && std::chrono::steady_clock::now() < give_up) {
        std::this_thread::sleep_for(5ms);
    }
    CHECK(lol::test::children_of(first) == std::vector{second});
    ::kill(killed ? second : first, killed ? SIGKILL : SIGTERM);
    int status = 0;
    REQUIRE(::waitpid(first, &status, 0) == first);
    REQUIRE(WIFEXITED(status));
    CHECK(WEXITSTATUS(status) == (killed ? 128 + SIGKILL : 7));
}

TEST_CASE("os: the first process of a container ends where SIGCHLD was ignored before it", "[os]") {
    // Failure first: a child that ended before the signal had its default back was reaped by the
    // kernel, and the first process waited for it for ever.
    const pid_t first = ::fork();
    REQUIRE(first >= 0);
    if (first == 0) {
        (void)::signal(SIGCHLD, SIG_IGN);
        // fork() returns here only once the child is over.
        ::pthread_atfork(
            nullptr,
            [] {
                siginfo_t over{};
                while (::waitid(P_ALL, 0, &over, WEXITED | WNOHANG | WNOWAIT) == 0 &&
                       over.si_pid == 0) {
                    ::usleep(100);
                }
            },
            nullptr);
        ::_exit(os::stand_in_for_init(1).value_or(7)); // 7: in the child, at once
    }
    int status = 0;
    const auto give_up = std::chrono::steady_clock::now() + 10s;
    pid_t ended = 0;
    while ((ended = ::waitpid(first, &status, WNOHANG)) == 0 &&
           std::chrono::steady_clock::now() < give_up) {
        std::this_thread::sleep_for(5ms);
    }
    if (ended == 0) {
        ::kill(first, SIGKILL);
        ::waitpid(first, &status, 0);
    }
    REQUIRE(WIFEXITED(status));
    CHECK(WEXITSTATUS(status) == 7);
}
#endif

TEST_CASE("os: a process has the name of the program it runs", "[os]") {
    // Until its exec it has this one's.
    const Forked child([] {
        ::setsid();
        ::execlp("sleep", "sleep", "100", nullptr);
    });
    const auto named = [&](const std::map<pid_t, os::Process>& found) {
        const auto it = found.find(child.pid());
        return it == found.end() ? std::string{} : it->second.name;
    };
    const auto end = std::chrono::steady_clock::now() + 5s;
    while (named(os::session_of(child.pid())) != "sleep" &&
           std::chrono::steady_clock::now() < end) {
        std::this_thread::sleep_for(1ms);
    }
    CHECK(named(os::session_of(child.pid())) == "sleep");
    CHECK(named(os::processes()) == "sleep");
}

TEST_CASE("os: what an ended child used counts until somebody waits for it", "[os]") {
    // Not counted on macOS, a command whose child had just ended seemed to have worked less.
    Forked child([] {
        while (std::clock() < CLOCKS_PER_SEC / 10) {
        }
    });
    siginfo_t info{};
    REQUIRE(::waitid(P_PID, static_cast<id_t>(child.pid()), &info, WEXITED | WNOWAIT) == 0);
    const auto all = os::processes();
    REQUIRE(all.contains(child.pid()));
    const auto used = os::usage_of(child.pid(), all.at(child.pid()).started);
    REQUIRE(used.has_value());
    CHECK(used.value_or(os::Usage{}).cpu >= 50ms);
}

TEST_CASE("os: usage grows with the work, and is never another process's", "[os]") {
    const auto started = os::start_time(::getpid()).value_or(0);
    CHECK_FALSE(os::usage_of(::getpid(), started + 1));
    const auto so_far = [started] {
        const auto used = os::usage_of(::getpid(), started);
        REQUIRE(used.has_value());
        return used.value_or(os::Usage{});
    };
    const auto before = so_far();
    const TempDir dir;
    write(dir / "f", std::string(1UZ << 20U, 'x'));
    volatile unsigned spin = 0;
    const auto until = std::chrono::steady_clock::now() + 200ms;
    while (std::chrono::steady_clock::now() < until) {
        spin = spin + 1;
    }
    const auto after = so_far();
    CHECK(after.cpu > before.cpu);
    CHECK(after.cpu - before.cpu < 60s); // the kernel's unit was read right
    if (after.written != 0) {            // a kernel without /proc/<pid>/io says nothing
        CHECK(after.written >= before.written + (1U << 20U));
    }
}

TEST_CASE("os: listening_on names each address a process listens on", "[os]") {
    sockaddr_in v4{};
    v4.sin_family = AF_INET;
    v4.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    const auto [here, here_port] = listener(AF_INET, v4, &sockaddr_in::sin_port);
    REQUIRE(here);
    v4.sin_addr.s_addr = htonl(INADDR_ANY);
    const auto [any, any_port] = listener(AF_INET, v4, &sockaddr_in::sin_port);
    REQUIRE(any);
    sockaddr_in6 v6{};
    v6.sin6_family = AF_INET6;
    v6.sin6_addr = in6addr_loopback;
    const auto [six, six_port] = listener(AF_INET6, v6, &sockaddr_in6::sin6_port);
    const std::array pids{::getpid()};
    const auto found = os::listening_on(pids);
    CHECK(std::ranges::contains(found, std::format("127.0.0.1:{}", here_port)));
    CHECK(std::ranges::contains(found, std::format("*:{}", any_port)));
    if (six) { // else this machine has no IPv6
        CHECK(std::ranges::contains(found, std::format("[::1]:{}", six_port)));
    }
    CHECK(std::ranges::is_sorted(found));
}

TEST_CASE("os: executable, places and the kernel's own words", "[os]") {
    CHECK(os::executable() == lol::test::program_of(::getpid()));
    const auto places = os::process_places();
    CHECK(std::ranges::contains(places, fs::canonical(fs::current_path())));
    CHECK(std::ranges::contains(places, lol::test::program_of(::getpid())));
    CHECK_FALSE(os::libc().name.empty());
    std::array<char, 16> one{};
    std::array<char, 16> two{};
    REQUIRE(os::random_bytes(one));
    REQUIRE(os::random_bytes(two));
    CHECK(one != two);
}

TEST_CASE("os: the time since boot goes on, and is no less than the time awake", "[os]") {
    const auto awake = std::chrono::steady_clock::now().time_since_epoch();
    const auto first = os::since_boot();
    CHECK(first >= awake - 1s);
    std::this_thread::sleep_for(2ms);
    CHECK(os::since_boot() - first >= 2ms);
}

TEST_CASE("os: a peer that closed is told from one that only wrote, and when it was last heard",
          "[os]") {
    sockaddr_in v4{};
    v4.sin_family = AF_INET;
    v4.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    const auto [server, port] = listener(AF_INET, v4, &sockaddr_in::sin_port);
    REQUIRE(server);
    v4.sin_port = htons(static_cast<in_port_t>(port));
    const os::Fd client{::socket(AF_INET, SOCK_STREAM, 0)};
    // NOLINTNEXTLINE(*-reinterpret-cast): BSD sockets
    REQUIRE(::connect(client.get(), reinterpret_cast<const sockaddr*>(&v4), sizeof v4) == 0);
    os::Fd peer{::accept(server.get(), nullptr, nullptr)};
    REQUIRE(peer);
    CHECK_FALSE(os::peer_closed(client.get()));
    REQUIRE(::write(peer.get(), "x", 1) == 1);
    REQUIRE(readable_within(client.get(), 5000));
    CHECK_FALSE(os::peer_closed(client.get()));
#if defined(__linux__)
    REQUIRE(os::last_heard(client.get()).has_value());
    CHECK(os::last_heard(client.get()) < 5s);
#else
    CHECK_FALSE(os::last_heard(client.get()));
#endif
    peer.reset(); // what it wrote is still unread
    const auto end = std::chrono::steady_clock::now() + 5s;
    while (!os::peer_closed(client.get()) && std::chrono::steady_clock::now() < end) {
        std::this_thread::sleep_for(1ms);
    }
    CHECK(os::peer_closed(client.get()));
}

TEST_CASE("os: a connection is asked whether its other end is there, and gives up", "[os]") {
    sockaddr_in v4{};
    v4.sin_family = AF_INET;
    v4.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    const auto [socket, port] = listener(AF_INET, v4, &sockaddr_in::sin_port);
    REQUIRE(socket);
    os::notice_when_gone(socket.get(), 30, 10, 90'000);
    const auto got = [&](int option) {
        int value = 0;
        socklen_t size = sizeof value;
        return ::getsockopt(socket.get(), IPPROTO_TCP, option, &value, &size) == 0 ? value : -1;
    };
    CHECK(got(TCP_KEEPINTVL) == 10);
#if defined(__APPLE__)
    CHECK(got(TCP_KEEPALIVE) == 30);
    CHECK(got(TCP_KEEPCNT) == 6);
    CHECK(got(TCP_RXT_CONNDROPTIME) == 90);
#else
    CHECK(got(TCP_KEEPIDLE) == 30);
    CHECK(got(TCP_USER_TIMEOUT) == 90'000);
#endif
}

TEST_CASE("os: swap_files exchanges two files, or changes nothing", "[os]") {
    const TempDir dir;
    write(dir / "a", "a");
    CHECK_FALSE(os::swap_files(dir / "a", dir / "missing"));
    CHECK(errno == ENOENT);
    CHECK(read(dir / "a") == "a");
    write(dir / "b", "b");
    if (!os::swap_files(dir / "a", dir / "b")) {
        REQUIRE((errno == EINVAL || errno == ENOSYS));
        SKIP("this file system cannot swap files");
    }
    CHECK(read(dir / "a") == "b");
    CHECK(read(dir / "b") == "a");
}

TEST_CASE("os: path_of follows a file to its new name", "[os]") {
    const TempDir dir;
    write(dir / "a", "a");
    const os::Fd fd{::open((dir / "a").c_str(), O_RDONLY | O_CLOEXEC)};
    std::error_code ec;
    CHECK(os::path_of(fd.get(), ec) == dir / "a");
    fs::rename(dir / "a", dir / "b");
    CHECK(os::path_of(fd.get(), ec) == dir / "b");
    CHECK_FALSE(ec);
    (void)os::path_of(-1, ec);
    CHECK(ec);
}

TEST_CASE("os: read_entries gives every name once, over many calls, and again from the start",
          "[os]") {
    const TempDir dir;
    std::set<std::string> want;
    for (int n = 0; n < 300; ++n) {
        want.insert(std::format("{:03}-{}", n, std::string(40, 'x')));
        write(dir / *want.rbegin(), "");
    }
    const auto fd = open_dir(dir.path());
    for (int round = 0; round < 2; ++round) {
        REQUIRE(::lseek(fd.get(), 0, SEEK_SET) == 0);
        alignas(8) std::array<char, 2048> buf{};
        std::multiset<std::string> found;
        long bytes = 0;
        while ((bytes = os::read_entries(fd.get(), buf)) > 0) {
            for (std::size_t at = 0; at < static_cast<std::size_t>(bytes);) {
                const auto entry = os::entry_at(buf.data(), at);
                if (const std::string_view view(entry.name); view != "." && view != "..") {
                    found.emplace(view);
                }
                REQUIRE(entry.next > at);
                at = entry.next;
            }
        }
        CHECK(bytes == 0);
        CHECK(std::ranges::equal(found, want));
    }
}

TEST_CASE("os: read_entries tells a directory, a file and a link apart", "[os]") {
    const TempDir dir;
    fs::create_directory(dir / "dir");
    write(dir / "file", "");
    fs::create_symlink("file", dir / "link");
    const auto fd = open_dir(dir.path());
    alignas(8) std::array<char, 2048> buf{};
    const auto bytes = os::read_entries(fd.get(), buf);
    REQUIRE(bytes > 0);
    std::map<std::string, unsigned char> types;
    for (std::size_t at = 0; at < static_cast<std::size_t>(bytes);) {
        const auto entry = os::entry_at(buf.data(), at);
        types[entry.name] = entry.type;
        at = entry.next;
    }
    if (types.at("file") == DT_UNKNOWN) {
        SKIP("this file system does not say what an entry is");
    }
    CHECK(types.at("file") == DT_REG);
    CHECK(types.at("dir") == DT_DIR);
    CHECK(types.at("link") == DT_LNK);
}

TEST_CASE("os: unlink of a directory says it is one", "[os]") {
    const TempDir dir;
    fs::create_directory(dir / "d");
    REQUIRE(::unlink((dir / "d").c_str()) != 0);
    CHECK(errno == os::kUnlinkedDirectory);
}

TEST_CASE("os: open_below goes down real directories only", "[os]") {
    const TempDir dir;
    fs::create_directories(dir / "top/a/b");
    fs::create_directories(dir / "outside");
    fs::create_directory_symlink(dir / "outside", dir / "top/link");
    fs::create_directory_symlink(dir / "top/a", dir / "top/a/loop");
    const auto top = open_dir(dir / "top");
    const os::Fd down{os::open_below(top.get(), "a/b")};
    if (!down && errno == ENOSYS) {
        SKIP("this kernel has no openat2");
    }
    std::error_code ec;
    CHECK(os::path_of(down.get(), ec) == dir / "top/a/b");
    CHECK(os::path_of(os::Fd{os::open_below(top.get(), "")}.get(), ec) == dir / "top");
    for (const auto* refused :
         {"link", "a/loop/b", "..", "a/../../outside", "/", "missing", "a/missing"}) {
        INFO(refused);
        CHECK_FALSE(os::Fd{os::open_below(top.get(), refused)});
    }
}

TEST_CASE("os: a held directory is the one changed, whatever its name means by then", "[os]") {
    const TempDir dir;
    write(dir / "file", "");
    CHECK(os::HeldDir(dir / "missing").error() == ENOENT);
    CHECK(os::HeldDir(dir / "file").error() == ENOTDIR);
    fs::create_directory(dir / "d");
    REQUIRE(::chmod((dir / "d").c_str(), 0711) == 0);
    const os::HeldDir held(dir / "d");
    REQUIRE(held.error() == 0);
    CHECK((held.stat().st_mode & 0777) == 0711);
    fs::rename(dir / "d", dir / "moved");
    fs::create_directory(dir / "d");
    REQUIRE(::chmod((dir / "d").c_str(), 0755) == 0);
    CHECK_FALSE(held.chmod(0700));
    CHECK((fs::status(dir / "moved").permissions() & fs::perms::mask) == fs::perms::owner_all);
    CHECK((fs::status(dir / "d").permissions() & fs::perms::others_exec) != fs::perms::none);
}

TEST_CASE("os: born is when the file was made, not when it was last written", "[os]") {
    const TempDir dir;
    const auto before = std::chrono::system_clock::now() - 2s; // a file's clock ticks coarsely
    write(dir / "f", "1");
    if (!os::born(dir / "f")) {
        SKIP("this file system does not say when a file was made");
    }
    const auto born = os::born(dir / "f").value_or(timespec{});
    CHECK(born.tv_sec >= std::chrono::system_clock::to_time_t(before));
    std::this_thread::sleep_for(20ms);
    write(dir / "f", "2");
    const auto again = os::born(dir / "f").value_or(timespec{});
    CHECK((again.tv_sec == born.tv_sec && again.tv_nsec == born.tv_nsec));
    CHECK_FALSE(os::born(dir / "missing"));
}

TEST_CASE("os: one file system has one mount id, and can be synced", "[os]") {
    const TempDir dir;
    fs::create_directory(dir / "d");
    const auto top = open_dir(dir.path());
    const auto below = open_dir(dir / "d");
    CHECK(os::mount_id(top.get()) == os::mount_id(below.get()));
    CHECK(os::sync_file_system(top.get()) == 0);
    CHECK_FALSE(os::mount_id(-1));
    CHECK(os::sync_file_system(-1) != 0);
}
