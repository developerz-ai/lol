#include "lol/app/observers.hpp"
#include "lol/os/process.hpp"
#include "lol/tools/fs.hpp"

#include <fcntl.h>
#include <poll.h>
#include <sys/ioctl.h>
#include <unistd.h>

#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>

#include <array>
#include <chrono>
#include <ctime>
#include <iterator>
#include <string>
#include <string_view>
#include <thread>
#include <vector>

using namespace lol;
using namespace lol::app;
using namespace std::chrono_literals;

namespace {

// A local time, as the machine that runs this has it.
std::chrono::system_clock::time_point local(int month, int day, int hour, int minute) {
    std::tm t{};
    t.tm_year = 126;
    t.tm_mon = month - 1;
    t.tm_mday = day;
    t.tm_hour = hour;
    t.tm_min = minute;
    t.tm_isdst = -1;
    return std::chrono::system_clock::from_time_t(std::mktime(&t));
}

provider::UsageRecord spent(std::string model, double usd, bool estimated) {
    provider::UsageRecord record;
    record.model = std::move(model);
    record.usage.out = 1000;
    record.cost_usd = usd;
    record.ceiling_usd = usd;
    record.estimated = estimated;
    return record;
}

// One of this process's own streams, for as long as this lives.
class Redirected {
public:
    Redirected(int fd, int to) : fd_(fd), was_(::fcntl(fd, F_DUPFD_CLOEXEC, 3)) {
        static_cast<void>(::dup2(to, fd));
    }

    Redirected(const Redirected&) = delete;
    Redirected& operator=(const Redirected&) = delete;
    Redirected(Redirected&&) = delete;
    Redirected& operator=(Redirected&&) = delete;

    ~Redirected() { static_cast<void>(::dup2(was_.get(), fd_)); }

private:
    int fd_;
    tools::UniqueFd was_;
};

} // namespace

TEST_CASE("app: a wait says its day and how long it is, once it is long", "[app]") {
    const auto now = local(12, 21, 22, 11);
    CHECK(until_text(local(12, 21, 22, 40), now) == "22:40");
    CHECK(until_text(local(12, 21, 23, 30), now) == "23:30 (1h19m)");
    CHECK(until_text(local(12, 22, 0, 5), now) == "tomorrow 00:05 (1h54m)");
    CHECK(until_text(local(12, 22, 14, 13), now) == "tomorrow 14:13 (16h02m)");
    CHECK(until_text(local(12, 29, 14, 13), now) == "Dec 29 14:13 (7d16h)");
    CHECK(until_text(local(12, 31, 1, 0), local(12, 30, 9, 0)) == "tomorrow 01:00 (16h00m)");
    CHECK(until_text(now - 5min, now) == "22:06"); // just over
}

TEST_CASE("app ledger: an estimated cost marks the total, it does not blank it", "[app]") {
    Ledger ledger(std::nullopt, {}, {});
    ledger.begin_run();
    ledger.on_usage(spent("p/a", 1.0, false));
    CHECK_FALSE(ledger.totals().estimated);
    ledger.on_usage(spent("p/b", 0.5, true));
    ledger.on_usage(spent("p/a", 1.0, false));
    CHECK(ledger.totals().cost_usd == 2.5);
    CHECK(ledger.totals().estimated); // one part of it is, so the sum is
    CHECK(ledger.by_model() == "models: a $2.00 · b ~$0.50");

    auto unpriced = spent("p/c", 0, true);
    unpriced.cost_usd.reset(); // no price: there is nothing to estimate with
    ledger.on_usage(unpriced);
    CHECK_FALSE(ledger.totals().cost_usd);
}

TEST_CASE("app ledger: a run that goes on has its models from before, the cap has not", "[app]") {
    Ledger ledger(10.0, {}, {});
    store::UsageTotal a;
    a.model = "p/a";
    a.cost_usd = 4.0;
    store::UsageTotal c;
    c.model = "p/c";
    c.tokens.in = 20;
    const std::vector<store::UsageTotal> before{a, c};
    ledger.begin_run(before);
    CHECK_FALSE(ledger.run_estimated());
    ledger.on_usage(spent("p/a", 1.0, false));
    CHECK(ledger.by_model() == "models: a $5.00 · c 20 tok");
    CHECK(ledger.totals().cost_usd == 1.0);
    CHECK(ledger.left_usd() == 9.0);

    ledger.on_usage(spent("p/b", 0.5, true));
    CHECK(ledger.run_estimated());
    ledger.begin_run(); // the next one is not
    CHECK_FALSE(ledger.run_estimated());
    CHECK(ledger.totals().estimated);
    ledger.begin_run(before, true);
    CHECK(ledger.run_estimated());
}

TEST_CASE("app ledger: a session taken up again has its cost from before, the cap has not",
          "[app]") {
    Ledger ledger(10.0, {}, {});
    ledger.resume({.tokens = 500, .cost_usd = 14.0, .estimated = true});
    CHECK(ledger.session().tokens == 500);
    CHECK(ledger.session().cost_usd == 14.0);
    CHECK(ledger.session().estimated);
    auto reply = spent("p/a", 1.0, false);
    ledger.on_usage(reply);
    CHECK(ledger.session().tokens == 1500);
    CHECK(ledger.session().cost_usd == 15.0);
    CHECK(ledger.totals().cost_usd == 1.0);
    CHECK_FALSE(ledger.totals().estimated);
    CHECK(ledger.left_usd() == 9.0);

    // One without a price, before the stop or after it: the known part would pass for the whole.
    ledger.resume({.tokens = 500, .cost_usd = {}});
    CHECK_FALSE(ledger.session().cost_usd);
    CHECK(ledger.totals().cost_usd == 1.0);
    ledger.resume({.tokens = 500, .cost_usd = 14.0});
    reply.cost_usd.reset();
    ledger.on_usage(reply);
    CHECK_FALSE(ledger.session().cost_usd);
}

namespace {

struct Pipe {
    tools::UniqueFd out;
    tools::UniqueFd in;

    explicit Pipe(int flags) {
        std::array<int, 2> fds{-1, -1};
        REQUIRE(lol::os::pipe2(fds.data(), O_CLOEXEC | flags) == 0);
        out = tools::UniqueFd{fds[0]};
        in = tools::UniqueFd{fds[1]};
    }
};

// How many bytes an empty pipe takes before a writer waits.
int capacity_of(const Pipe& pipe) {
#if defined(__APPLE__)
    // It grows from 512 bytes as it is written to, and has no call that says how far.
    const int flags = ::fcntl(pipe.in.get(), F_GETFL);
    REQUIRE(::fcntl(pipe.in.get(), F_SETFL, flags | O_NONBLOCK) == 0);
    std::array<char, 512> some{};
    int holds = 0;
    while (::write(pipe.in.get(), some.data(), some.size()) == std::ssize(some)) {
        holds += static_cast<int>(some.size());
    }
    for (int left = holds; left > 0;) {
        const auto n = ::read(pipe.out.get(), some.data(), some.size());
        REQUIRE(n > 0);
        left -= static_cast<int>(n);
    }
    REQUIRE(::fcntl(pipe.in.get(), F_SETFL, flags) == 0);
    return holds;
#else
    return ::fcntl(pipe.in.get(), F_SETPIPE_SZ, 4096); // a page, whatever its size
#endif
}

} // namespace

TEST_CASE("app: output waits for a slow reader, also on a pipe that does not block", "[app]") {
    for (const int flags : {0, O_NONBLOCK}) {
        INFO(flags);
        Pipe pipe{0};
        REQUIRE(::fcntl(pipe.in.get(), F_SETFL, flags) == 0);
        const std::string text(300'000, 'x'); // more than the pipe holds
        std::string read;
        std::jthread reader([&] {
            std::array<char, 1000> some{};
            for (;;) {
                const auto n = ::read(pipe.out.get(), some.data(), some.size());
                if (n <= 0 ||
                    (read.append(some.data(), static_cast<std::size_t>(n))).size() >= text.size()) {
                    return;
                }
            }
        });
        CHECK(write_all(pipe.in.get(), text));
        pipe.in = tools::UniqueFd{}; // the reader's end of it
        reader.join();
        CHECK(read == text);
    }
}

TEST_CASE("app: stdout and stderr take turns on one pipe, and do not wait for each other on two",
          "[app]") {
    // Where both find room in one pipe, one fills it, and the other blocks where no stop reaches.
    const bool merged = GENERATE(true, false); // `2>&1`
    CAPTURE(merged);
    Pipe out{0};
    Pipe err{0};
    const int holds = capacity_of(out);
    REQUIRE(holds > 0);
    const std::string first(5UZ * static_cast<std::size_t>(holds), 'a');
    const std::string second(merged ? first.size() : 1, 'b');
    std::string read(merged ? first.size() + second.size() : first.size(), ' ');
    bool full = false;
    bool beside = false; // stderr's got through while stdout's waited
    {
        // Nothing is checked in here: Catch2 would print into the pipes.
        const Redirected to_out(STDOUT_FILENO, out.in.get());
        const Redirected to_err(STDERR_FILENO, merged ? out.in.get() : err.in.get());
        std::jthread one([&] { static_cast<void>(write_all(STDOUT_FILENO, first)); });
        const auto until = std::chrono::steady_clock::now() + 10s;
        for (int held = 0; !full && std::chrono::steady_clock::now() < until;) {
            std::this_thread::sleep_for(1ms);
            full = ::ioctl(out.out.get(), FIONREAD, &held) == 0 && held == holds;
        }
        std::jthread other([&] { static_cast<void>(write_all(STDERR_FILENO, second)); });
        pollfd p{.fd = err.out.get(), .events = POLLIN, .revents = 0};
        beside = ::poll(&p, 1, merged ? 50 : 10'000) == 1; // merged: the time for it to wait too
        for (std::size_t at = 0; at < read.size();) {
            pollfd more{.fd = out.out.get(), .events = POLLIN, .revents = 0};
            if (::poll(&more, 1, 10'000) != 1) {
                break; // a writer gave up early: what is missing stays blank below
            }
            const auto n = ::read(out.out.get(), &read.at(at), read.size() - at);
            if (n <= 0) {
                break;
            }
            at += static_cast<std::size_t>(n);
        }
        out.out = tools::UniqueFd{}; // whoever still writes ends, and can be joined
    }
    CHECK(full);
    CHECK(beside == !merged);
    CHECK(read == (merged ? first + second : first));
}

TEST_CASE("app: output into a full disk or a closed pipe fails", "[app]") {
    const tools::UniqueFd full{::open("/dev/full", O_WRONLY | O_CLOEXEC)};
    if (full.get() >= 0) {
        CHECK_FALSE(write_all(full.get(), "x"));
    }
    Pipe pipe{0};
    pipe.out = tools::UniqueFd{};
    CHECK_FALSE(write_all(pipe.in.get(), "x"));
}

TEST_CASE("app: after a stop, output gives up a reader that takes nothing", "[app]") {
    const Pipe stop{0};
    const Pipe pipe{0};
    give_up_after(stop.out.get());
    CHECK(write_all(pipe.in.get(), "x")); // no stop yet
    std::jthread signal([&] {
        std::string_view byte = "!";
        CHECK(::write(stop.in.get(), byte.data(), 1) == 1);
    });
    CHECK_FALSE(write_all(pipe.in.get(), std::string(300'000, 'x')));
    signal.join();
    give_up_after(-1);
}
