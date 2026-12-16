#include "lol/app/log.hpp"
#include "lol/config/scrub.hpp"

#include "support/temp_dir.hpp"
#include <sys/resource.h>
#include <sys/wait.h>
#include <unistd.h>

#include <boost/regex.hpp>
#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <csignal>
#include <cstdio>
#include <filesystem>
#include <format>
#include <fstream>
#include <iterator>
#include <string>
#include <thread>
#include <vector>

namespace fs = std::filesystem;
namespace log = lol::app::log;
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

// Closes the process-wide log at the end of a case.
struct Closer {
    Closer() = default;
    Closer(const Closer&) = delete;
    Closer& operator=(const Closer&) = delete;
    Closer(Closer&&) = delete;
    Closer& operator=(Closer&&) = delete;

    ~Closer() { log::close(); }
};

} // namespace

TEST_CASE("log: a directory that cannot be created is an error; lines are dropped", "[app]") {
    const lol::test::TempDir dir;
    const Closer closer;
    std::ofstream(dir / "file") << "x";
    const auto opened = log::open(dir / "file" / "logs", no_secrets());
    REQUIRE_FALSE(opened.has_value());
    CHECK(opened.error().contains("cannot create"));
    log::info("nowhere to go");
}

TEST_CASE("log: one line per call, stamped, scrubbed, readable before close()", "[app]") {
    const lol::test::TempDir dir;
    const Closer closer;
    const auto file = dir / "logs" / "lol.log";
    REQUIRE(log::open(dir / "logs", Scrubber{std::vector<std::string>{"first-secret"}}));
    log::info("key {}", "first-secret");
    // A second session in the same process: same file, its own keys, and the first one's too.
    REQUIRE(log::open(dir / "elsewhere", Scrubber{std::vector<std::string>{"second-secret"}}));
    log::warn("key {}", "second-secret");
    log::info("key {}", "first-secret");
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
    log::close();
    log::info("after close");
    CHECK(lines_of(file).size() == 3);
}

TEST_CASE("log: keys of two sessions that overlap are redacted whole", "[app]") {
    const lol::test::TempDir dir;
    const Closer closer;
    REQUIRE(log::open(dir.path(), Scrubber{std::vector<std::string>{"abcdefgh"}}));
    REQUIRE(log::open(dir.path(), Scrubber{std::vector<std::string>{"abcdefgh-the-longer-key"}}));
    log::info("[abcdefgh-the-longer-key] [abcdefgh] [plain]");
    CHECK(slurp(dir / "lol.log").ends_with(" info [«redacted»] [«redacted»] [plain]\n"));
}

TEST_CASE("log: a process killed right after a line keeps it", "[app]") {
    const lol::test::TempDir dir;
    const auto logs = (dir / "logs").string();
    const pid_t pid = ::fork();
    REQUIRE(pid >= 0);
    if (pid == 0) {
        if (log::open(logs, no_secrets())) {
            log::info("last words");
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
    REQUIRE(log::open(dir.path(), no_secrets()));
    for (int i = 0; i < 6; ++i) {
        log::info("generation {}", i);
        std::ofstream(name(0), std::ios::app) << std::string(kFileBytes, 'x') << '\n';
    }
    log::info("generation 6");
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
    REQUIRE(log::open(dir.path(), no_secrets()));
    fill(dir / "lol.log", kFileBytes);
    fs::rename(dir / "lol.log", dir / "lol.1.log");
    std::ofstream(dir / "lol.log") << "from the other lol\n";
    log::info("from this one");
    const auto lines = lines_of(dir / "lol.log");
    REQUIRE(lines.size() == 2);
    CHECK(lines[0] == "from the other lol");
    CHECK(lines[1].ends_with("from this one"));
    CHECK_FALSE(fs::exists(dir / "lol.2.log"));
}

TEST_CASE("log: a short line follows a rotation too, though the old file had room", "[app]") {
    const lol::test::TempDir dir;
    const Closer closer;
    REQUIRE(log::open(dir.path(), no_secrets()));
    log::info("old");
    fs::rename(dir / "lol.log", dir / "lol.1.log");
    log::info("new");
    CHECK(lines_of(dir / "lol.1.log").size() == 1);
    REQUIRE(fs::exists(dir / "lol.log"));
    CHECK(lines_of(dir / "lol.log").back().ends_with("info new"));
}

TEST_CASE("log: several lols at the limit rotate once and lose nothing", "[app][concurrency]") {
    const lol::test::TempDir dir;
    fill(dir / "lol.log", kFileBytes - 64);
    constexpr int kProcesses = 8;
    constexpr int kLines = 200;
    std::vector<pid_t> children;
    for (int p = 0; p < kProcesses; ++p) {
        const pid_t pid = ::fork();
        REQUIRE(pid >= 0);
        if (pid == 0) {
            if (!log::open(dir.path(), no_secrets())) {
                ::_exit(1);
            }
            for (int i = 0; i < kLines; ++i) {
                log::info("process {} line {} end", p, i);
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
    REQUIRE(log::open(dir.path(), no_secrets()));
    log::info("before");

    // Files may not grow past a few bytes into the next line: what a disk filling up looks like.
    (void)::signal(SIGXFSZ, SIG_IGN); // ctest runs each case in its own process
    rlimit old{};
    REQUIRE(::getrlimit(RLIMIT_FSIZE, &old) == 0);
    const int saved = ::dup(STDERR_FILENO);
    const auto captured = (dir / "stderr").string();
    REQUIRE(std::freopen(captured.c_str(), "w", stderr) != nullptr);
    rlimit full = old;
    full.rlim_cur = fs::file_size(dir / "lol.log") + 10;
    REQUIRE(::setrlimit(RLIMIT_FSIZE, &full) == 0);
    log::info("lost one");
    log::info("lost two");
    // Room for one short line, not for the note about the lost ones: the line wins.
    full.rlim_cur = fs::file_size(dir / "lol.log") + 60;
    REQUIRE(::setrlimit(RLIMIT_FSIZE, &full) == 0);
    log::info("fits");
    REQUIRE(::setrlimit(RLIMIT_FSIZE, &old) == 0);
    log::info("after");
    (void)std::fflush(stderr);
    (void)::dup2(saved, STDERR_FILENO);
    (void)::close(saved);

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
    REQUIRE(log::open(dir.path(), no_secrets()));
    constexpr int kThreads = 8;
    constexpr int kLines = 200;
    {
        std::vector<std::jthread> threads;
        for (int t = 0; t < kThreads; ++t) {
            threads.emplace_back([t] {
                for (int i = 0; i < kLines; ++i) {
                    log::info("thread {} line {} end", t, i);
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
