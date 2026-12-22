#include "lol/app/log.hpp"
#include "lol/config/scrub.hpp"

#include "support/process_state.hpp"
#include "support/temp_dir.hpp"
#include <fcntl.h>
#include <sys/file.h>
#include <sys/resource.h>
#include <sys/wait.h>
#include <unistd.h>

#include <boost/regex.hpp>
#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <csignal>
#include <cstdio>
#include <filesystem>
#include <format>
#include <fstream>
#include <iterator>
#include <optional>
#include <string>
#include <string_view>
#include <thread>
#include <utility>
#include <vector>

namespace fs = std::filesystem;
namespace applog = lol::app::log; // not `log`: GCC 16 takes that for the C function
using lol::config::Scrubber;

namespace {

constexpr std::size_t kFileBytes = 5UZ * 1024 * 1024;

std::string slurp(const fs::path& path) {
    std::ifstream in(path, std::ios::binary);
    return {std::istreambuf_iterator<char>(in), {}};
}

std::vector<std::string> lines_of(const fs::path& path) {
    std::ifstream in(path);
    std::vector<std::string> lines;
    for (std::string line; std::getline(in, line);) {
        lines.push_back(std::move(line));
    }
    return lines;
}

void fill(const fs::path& path, std::size_t bytes) {
    std::ofstream(path, std::ios::binary) << std::string(bytes - 1, 'x') << '\n';
}

const Scrubber& no_secrets() {
    static const Scrubber scrubber{std::vector<std::string>{}};
    return scrubber;
}

// Closes the process-wide log at the end of a case, and drops what another case logged before it.
struct Closer {
    Closer() { applog::close(); }

    Closer(const Closer&) = delete;
    Closer& operator=(const Closer&) = delete;
    Closer(Closer&&) = delete;
    Closer& operator=(Closer&&) = delete;

    ~Closer() { applog::close(); }
};

} // namespace

TEST_CASE("log: a directory that cannot be created is an error; lines are dropped", "[app]") {
    const lol::test::TempDir dir;
    const Closer closer;
    std::ofstream(dir / "file") << "x";
    const auto opened = applog::open(dir / "file" / "logs", no_secrets());
    REQUIRE_FALSE(opened.has_value());
    CHECK(opened.error().contains("cannot create"));
    applog::info("nowhere to go");
}

TEST_CASE("log: one line per call, stamped, scrubbed, readable before close()", "[app]") {
    const lol::test::TempDir dir;
    const Closer closer;
    const auto file = dir / "logs" / "lol.log";
    REQUIRE(applog::open(dir / "logs", Scrubber{std::vector<std::string>{"first-secret"}}));
    applog::info("key {}", "first-secret");
    // A second session in the same process: same file, its own keys, and the first one's too.
    REQUIRE(applog::open(dir / "elsewhere", Scrubber{std::vector<std::string>{"second-secret"}}));
    applog::warn("key {}", "second-secret");
    applog::info("key {}", "first-secret");
    CHECK_FALSE(fs::exists(dir / "elsewhere"));

    const auto lines = lines_of(file);
    REQUIRE(lines.size() == 3);
    const boost::regex shape(
        R"(\d{4}-\d\d-\d\dT\d\d:\d\d:\d\d\.\d{3} (\d+) (info|warn) key «redacted»)");
    for (const auto& line : lines) {
        boost::smatch m;
        INFO(line);
        REQUIRE(boost::regex_match(line, m, shape));
        CHECK(m[1] == std::to_string(::getpid()));
    }
    applog::close();
    applog::info("after close");
    CHECK(lines_of(file).size() == 3);
}

TEST_CASE("log: keys of two sessions that overlap are redacted whole", "[app]") {
    const lol::test::TempDir dir;
    const Closer closer;
    REQUIRE(applog::open(dir.path(), Scrubber{std::vector<std::string>{"abcdefgh"}}));
    REQUIRE(
        applog::open(dir.path(), Scrubber{std::vector<std::string>{"abcdefgh-the-longer-key"}}));
    applog::info("[abcdefgh-the-longer-key] [abcdefgh] [plain]");
    CHECK(slurp(dir / "lol.log").ends_with(" info [«redacted»] [«redacted»] [plain]\n"));
}

TEST_CASE("log: a process killed right after a line keeps it", "[app]") {
    const lol::test::TempDir dir;
    const Closer closer;
    const auto logs = (dir / "logs").string();
    const pid_t pid = ::fork();
    REQUIRE(pid >= 0);
    if (pid == 0) {
        if (applog::open(logs, no_secrets())) {
            applog::info("last words");
        }
        (void)::kill(::getpid(), SIGKILL);
    }
    int status = 0;
    REQUIRE(::waitpid(pid, &status, 0) == pid);
    REQUIRE(WIFSIGNALED(status));
    CHECK(slurp(dir / "logs" / "lol.log").ends_with(" info last words\n"));
}

TEST_CASE("log: rotates at 5 MB and keeps five files", "[app]") {
    const lol::test::TempDir dir;
    const Closer closer;
    const auto name = [&](int i) {
        return dir / (i == 0 ? std::string{"lol.log"} : std::format("lol.{}.log", i));
    };
    REQUIRE(applog::open(dir.path(), no_secrets()));
    for (int i = 0; i < 6; ++i) {
        applog::info("generation {}", i);
        std::ofstream(name(0), std::ios::app) << std::string(kFileBytes, 'x') << '\n';
    }
    applog::info("generation 6");
    for (int i = 0; i < 5; ++i) {
        INFO(i);
        REQUIRE(fs::exists(name(i)));
        CHECK(lines_of(name(i)).front().ends_with(std::format("generation {}", 6 - i)));
    }
    CHECK_FALSE(fs::exists(name(5)));
}

TEST_CASE("log: follows a rotation another lol made, without a second one", "[app]") {
    const lol::test::TempDir dir;
    const Closer closer;
    REQUIRE(applog::open(dir.path(), no_secrets()));
    fill(dir / "lol.log", kFileBytes);
    fs::rename(dir / "lol.log", dir / "lol.1.log");
    std::ofstream(dir / "lol.log") << "from the other lol\n";
    applog::info("from this one");
    const auto lines = lines_of(dir / "lol.log");
    REQUIRE(lines.size() == 2);
    CHECK(lines[0] == "from the other lol");
    CHECK(lines[1].ends_with("from this one"));
    CHECK_FALSE(fs::exists(dir / "lol.2.log"));
}

TEST_CASE("log: a short line follows a rotation too, though the old file had room", "[app]") {
    const lol::test::TempDir dir;
    const Closer closer;
    REQUIRE(applog::open(dir.path(), no_secrets()));
    applog::info("old");
    fs::rename(dir / "lol.log", dir / "lol.1.log");
    applog::info("new");
    CHECK(lines_of(dir / "lol.1.log").size() == 1);
    REQUIRE(fs::exists(dir / "lol.log"));
    CHECK(lines_of(dir / "lol.log").back().ends_with("info new"));
}

TEST_CASE("log: a stopped lol that holds the lock stops nobody", "[app]") {
    const lol::test::TempDir dir;
    const Closer closer;
    fill(dir / "lol.log", kFileBytes - 16);
    REQUIRE(applog::open(dir.path(), no_secrets()));
    const int held = ::open(dir.path().c_str(), O_RDONLY | O_DIRECTORY | O_CLOEXEC);
    REQUIRE(held >= 0);
    SECTION("while it was writing: the log grows until it goes on") {
        REQUIRE(::flock(held, LOCK_SH) == 0);
    }
    SECTION("while it was rotating: lines are still written") {
        REQUIRE(::flock(held, LOCK_EX) == 0);
    }
    applog::info("meanwhile");
    CHECK(lines_of(dir / "lol.log").back().ends_with("info meanwhile"));
    CHECK_FALSE(fs::exists(dir / "lol.1.log"));
    REQUIRE(::close(held) == 0);
    applog::info("then");
    CHECK(lines_of(dir / "lol.1.log").back().ends_with("info meanwhile"));
    CHECK(lines_of(dir / "lol.log").size() == 1);
}

TEST_CASE("log: once open() returned, a line already on its way hides the new key too",
          "[app][concurrency]") {
    // The line almost matches a key at every byte, so scrubbing it takes a while; the second
    // open() comes a little later each time, to land in the middle of that.
    const Scrubber slow{std::vector<std::string>{std::string(64, 'x') + "y"}};
    const std::string line = std::string(32UZ * 1024, 'x') + " late-secret";
    for (int delay = 0; delay < 10; ++delay) {
        const lol::test::TempDir dir;
        const Closer closer;
        REQUIRE(applog::open(dir.path(), slow));
        std::atomic<bool> started{false};
        std::jthread writer([&] {
            started = true;
            applog::info("{}", line);
        });
        while (!started) {
            std::this_thread::yield();
        }
        std::this_thread::sleep_for(std::chrono::milliseconds{delay});
        REQUIRE(applog::open(dir.path(), Scrubber{std::vector<std::string>{"late-secret"}}));
        const auto written_before = fs::file_size(dir / "lol.log");
        writer.join();
        const auto text = slurp(dir / "lol.log");
        INFO("delay " << delay << " ms");
        CHECK_FALSE(std::string_view{text}.substr(written_before).contains("late-secret"));
    }
}

TEST_CASE("log: a line that spans a close() and a new open() still hides the old key",
          "[app][concurrency]") {
    // As above: slow to scrub, and close() + open() come a little later each time.
    const Scrubber old{std::vector<std::string>{std::string(64, 'x') + "y", "old-secret"}};
    const std::string line = std::string(32UZ * 1024, 'x') + " old-secret";
    for (int delay = 0; delay < 10; ++delay) {
        const lol::test::TempDir dir;
        const Closer closer;
        REQUIRE(applog::open(dir.path(), old));
        std::atomic<bool> started{false};
        std::jthread writer([&] {
            started = true;
            applog::info("{}", line);
        });
        while (!started) {
            std::this_thread::yield();
        }
        std::this_thread::sleep_for(std::chrono::milliseconds{delay});
        applog::close();
        REQUIRE(applog::open(dir.path(), Scrubber{std::vector<std::string>{"new-secret"}}));
        writer.join();
        INFO("delay " << delay << " ms");
        CHECK_FALSE(slurp(dir / "lol.log").contains("old-secret"));
    }
}

TEST_CASE("log: a line another lol left unfinished does not swallow the next one", "[app]") {
    const lol::test::TempDir dir;
    const Closer closer;
    REQUIRE(applog::open(dir.path(), no_secrets()));
    std::ofstream(dir / "lol.log", std::ios::app) << "cut sho";
    applog::info("whole");
    applog::info("next");
    const auto lines = lines_of(dir / "lol.log");
    REQUIRE(lines.size() == 3);
    CHECK(lines[0] == "cut sho");
    CHECK(lines[1].ends_with("info whole"));
    CHECK(lines[2].ends_with("info next"));
}

TEST_CASE("log: several lols at the limit rotate once and lose nothing", "[app][concurrency]") {
    const lol::test::TempDir dir;
    const Closer closer;
    fill(dir / "lol.log", kFileBytes - 64);
    constexpr int kProcesses = 8;
    constexpr int kLines = 200;
    std::vector<pid_t> children;
    for (int p = 0; p < kProcesses; ++p) {
        const pid_t pid = ::fork();
        REQUIRE(pid >= 0);
        if (pid == 0) {
            if (!applog::open(dir.path(), no_secrets())) {
                ::_exit(1);
            }
            for (int i = 0; i < kLines; ++i) {
                applog::info("process {} line {} end", p, i);
            }
            ::_exit(0);
        }
        children.push_back(pid);
    }
    for (const pid_t pid : children) {
        int status = 0;
        REQUIRE(::waitpid(pid, &status, 0) == pid);
        REQUIRE(WIFEXITED(status));
        REQUIRE(WEXITSTATUS(status) == 0);
    }
    const auto archived = lines_of(dir / "lol.1.log");
    const auto active = lines_of(dir / "lol.log");
    CHECK(archived.size() + active.size() == 1 + std::size_t{kProcesses} * kLines);
    CHECK_FALSE(fs::exists(dir / "lol.2.log"));
}

TEST_CASE("log: a full disk loses lines, never stderr; the next line that fits says so", "[app]") {
    const lol::test::TempDir dir;
    const Closer closer;
    REQUIRE(applog::open(dir.path(), no_secrets()));
    applog::info("before");

    // Files may not grow past a few bytes into the next line: what a disk filling up looks like.
    // Each change to the process is a guard: a shard runs many cases in this process, and a
    // failed REQUIRE must not leave stderr in a file or the next case's writes capped.
    const auto captured = (dir / "stderr").string();
    {
        const lol::test::ScopedSignal no_sigxfsz(SIGXFSZ, SIG_IGN);
        const lol::test::ScopedStderr into_file(captured);
        std::optional<lol::test::ScopedRlimit> fsize(
            std::in_place, RLIMIT_FSIZE, fs::file_size(dir / "lol.log") + 10);
        REQUIRE((no_sigxfsz.ok() && into_file.ok() && fsize->ok()));
        applog::info("lost one");
        applog::info("lost two");
        // Room for one short line, not for the note about the lost ones: the line wins.
        REQUIRE(fsize->set(fs::file_size(dir / "lol.log") + 60));
        applog::info("fits");
        fsize.reset();
        applog::info("after");
    }

    CHECK(slurp(captured).empty());
    const auto lines = lines_of(dir / "lol.log");
    INFO(slurp(dir / "lol.log"));
    // before, the torn start of "lost one", fits, the torn start of the note, after, the note
    REQUIRE(lines.size() == 6);
    CHECK(lines[0].ends_with("info before"));
    CHECK(lines[1].size() == 10);
    CHECK(lines[2].ends_with("info fits"));
    CHECK(lines[4].ends_with("info after"));
    CHECK(lines[5].contains("warn 2 log lines lost before the one above: "));
}

TEST_CASE("log: lines of many threads stay whole across a rotation", "[app][concurrency]") {
    const lol::test::TempDir dir;
    const Closer closer;
    fill(dir / "lol.log", kFileBytes - 4096);
    REQUIRE(applog::open(dir.path(), no_secrets()));
    constexpr int kThreads = 8;
    constexpr int kLines = 200;
    {
        std::vector<std::jthread> threads;
        for (int t = 0; t < kThreads; ++t) {
            threads.emplace_back([t] {
                for (int i = 0; i < kLines; ++i) {
                    applog::info("thread {} line {} end", t, i);
                }
            });
        }
    }
    auto lines = lines_of(dir / "lol.1.log");
    REQUIRE(lines.size() > 1);
    lines.erase(lines.begin()); // the filler
    const auto rest = lines_of(dir / "lol.log");
    lines.insert(lines.end(), rest.begin(), rest.end());
    CHECK(lines.size() == std::size_t{kThreads} * kLines);
    CHECK(std::ranges::all_of(lines, [](const auto& line) {
        return line.contains(" info thread ") && line.ends_with(" end");
    }));
}

TEST_CASE("log: lines before open() are kept, scrubbed, and written first", "[app]") {
    const lol::test::TempDir dir;
    const Closer closer;
    applog::warn("reap: group 42 survived SIGKILL, key early-secret");
    applog::info("second early line");
    REQUIRE(applog::open(dir / "logs", Scrubber{std::vector<std::string>{"early-secret"}}));
    applog::info("after open");
    const auto lines = lines_of(dir / "logs" / "lol.log");
    REQUIRE(lines.size() == 3);
    CHECK(lines[0].ends_with("warn reap: group 42 survived SIGKILL, key «redacted»"));
    CHECK(lines[1].ends_with("info second early line"));
    CHECK(lines[2].ends_with("info after open"));
}

TEST_CASE("log: before open() only the last 64 lines are kept, and the cut is said", "[app]") {
    const lol::test::TempDir dir;
    const Closer closer;
    for (int i = 0; i < 70; ++i) {
        applog::info("early {}", i);
    }
    REQUIRE(applog::open(dir / "logs", no_secrets()));
    const auto lines = lines_of(dir / "logs" / "lol.log");
    REQUIRE(lines.size() == 65);
    CHECK(lines[0].ends_with("warn 6 earlier lines dropped before the log opened"));
    CHECK(lines[1].ends_with("info early 6"));
    CHECK(lines[64].ends_with("info early 69"));
}

TEST_CASE("log: lines held before an open that never comes are never written", "[app]") {
    const lol::test::TempDir dir;
    {
        const Closer closer;
        applog::warn("setup failed before the log");
    }
    const Closer closer;
    REQUIRE(applog::open(dir / "logs", no_secrets()));
    applog::info("next session");
    const auto lines = lines_of(dir / "logs" / "lol.log");
    REQUIRE(lines.size() == 1);
    CHECK(lines[0].ends_with("info next session"));
}
