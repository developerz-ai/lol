// contracts § 4: what was uncommitted before the request, and the evidence that sets it apart.
#include "lol/agent/files.hpp"
#include "lol/agent/judge.hpp"
#include "lol/agent/user_work.hpp"

#include "support/agent_fakes.hpp"
#include <fcntl.h>
#include <unistd.h>

#include <catch2/catch_test_macros.hpp>

#include <filesystem>
#include <fstream>
#include <iterator>
#include <stdexcept>
#include <string>
#include <thread>
#include <tuple>
#include <utility>

using namespace lol::agent;
using namespace lol::agent::test;
namespace asio = boost::asio;
namespace guards = lol::guards;

namespace {

void commit_all(const TempDir& dir) {
    REQUIRE(run_sh(dir.path(),
                   "git init -q && git add -A && git -c user.email=t@t -c user.name=t "
                   "commit -q -m init")
                .exit_code == 0);
}

guards::UserWork
record(Shell& shell, const std::filesystem::path& cwd, UserWorkLimits limits = {}) {
    return run_co(
        [](Shell& sh, std::filesystem::path d, UserWorkLimits l)
            -> asio::awaitable<guards::UserWork> { co_return co_await record_user_work(sh, d, l); },
        shell,
        cwd,
        limits);
}

Evidence collect(Shell& shell, const std::filesystem::path& cwd, const guards::UserWork& work) {
    const CommandLog log;
    return run_co(
        [](Shell& sh, std::filesystem::path d, guards::UserWork w, const CommandLog& l)
            -> asio::awaitable<Evidence> {
            EvidenceCollector c(sh, d, "HEAD", std::move(w));
            co_return co_await c.collect("done", l, "goal");
        },
        shell,
        cwd,
        work,
        log);
}

// A start the run knows only once its record is complete; the first ask ends as an Esc would.
asio::awaitable<EvidenceCollector::Start> stopped_once(int* asked, guards::UserWork work) {
    if (++*asked == 1) {
        throw std::runtime_error{"stopped"};
    }
    co_return EvidenceCollector::Start{.commit = "HEAD", .user_work = std::move(work)};
}

std::string bytes_of(const std::filesystem::path& path) {
    std::ifstream in(path, std::ios::binary);
    return {std::istreambuf_iterator<char>(in), {}};
}

// stderr into a file, as `lol … 2> err.txt` has it, for as long as this lives.
class StderrInto {
public:
    explicit StderrInto(const std::filesystem::path& file) : before_(::dup(STDERR_FILENO)) {
        const int fd = ::open(file.c_str(), O_WRONLY | O_CREAT | O_CLOEXEC, 0600);
        REQUIRE(before_ >= 0);
        REQUIRE(fd >= 0);
        ::dup2(fd, STDERR_FILENO);
        ::close(fd);
    }

    StderrInto(const StderrInto&) = delete;
    StderrInto& operator=(const StderrInto&) = delete;
    StderrInto(StderrInto&&) = delete;
    StderrInto& operator=(StderrInto&&) = delete;

    ~StderrInto() {
        ::dup2(before_, STDERR_FILENO);
        ::close(before_);
    }

private:
    int before_;
};

} // namespace

TEST_CASE("user work: every dirty path is recorded and nothing is touched",
          "[agent][judge][slow]") {
    TempDir dir;
    RealShell shell;
    dir.write("pkg/a.txt", "one\n");
    dir.write("gone.txt", "one\n");
    dir.write("old.txt", "some text to move\n");
    dir.write("clean.txt", "one\n");
    commit_all(dir);
    dir.write("pkg/a.txt", "two\n");
    dir.write("n\xc3\xa9w dir/new.txt", "new\n");
    std::filesystem::remove(dir.path() / "gone.txt");
    REQUIRE(run_sh(dir.path(), "git mv old.txt moved.txt && touch clean.txt").exit_code == 0);
    const auto index = bytes_of(dir.path() / ".git/index");

    const auto work = record(shell, dir.path() / "pkg"); // from a subdirectory
    CHECK(work.incomplete.empty());
    CHECK(work.root == std::filesystem::canonical(dir.path()));
    std::string paths;
    for (const auto& file : work.files) {
        paths += file.path + (file.untracked ? "?\n" : "\n");
        CHECK(file.hash == entry_fingerprint(work.root / file.path));
    }
    CHECK(paths == "gone.txt\nmoved.txt\nn\xc3\xa9w dir/new.txt?\nold.txt\npkg/a.txt\n");
    CHECK(bytes_of(dir.path() / ".git/index") == index);
    CHECK_FALSE(std::filesystem::exists(dir.path() / ".git/index.lock"));
}

TEST_CASE("user work: past its limits the record gets coarser, then says there is none",
          "[agent][judge][slow]") {
    TempDir dir;
    RealShell shell;
    dir.write("a.txt", "one\n");
    commit_all(dir);
    dir.write("a.txt", "longer than the limit\n");
    for (const auto* name : {"d/1", "d/2", "d/3", "d/sub/4"}) {
        dir.write(name, "x");
    }
    const auto coarse = record(shell, dir.path(), {.files = 3, .hashed = 5});
    CHECK(coarse.incomplete.empty());
    REQUIRE(coarse.files.size() == 2);
    CHECK(coarse.files[0] == guards::UserFile{.path = "a.txt", .hash = {}, .untracked = false});
    CHECK(coarse.files[1] == guards::UserFile{.path = "d/", .hash = {}, .untracked = true});
    CHECK(coarse.find("d/sub/4") == &coarse.files[1]);
    CHECK(coarse.find("dx") == nullptr);

    const auto none = record(shell, dir.path(), {.files = 1});
    CHECK(none.files.empty());
    CHECK(none.incomplete == "more than 1 uncommitted files");

    const auto late = record(shell, dir.path(), {.time = std::chrono::milliseconds{-1}});
    REQUIRE(late.files.size() == 5);
    CHECK_FALSE(late.files.front().hash.has_value());
}

TEST_CASE("user work: a git that does not answer leaves no record, and says so", "[agent][judge]") {
    const TempDir dir;
    FakeShell hung;
    hung.fail("git rev-parse", "timed out after 10 s");
    CHECK(record(hung, dir.path()).incomplete == "git: timed out after 10 s");
    FakeShell broken;
    broken.on("git rev-parse", 0, dir.path().string() + "\n");
    broken.on("git --no-optional-locks status", 128, "");
    CHECK(record(broken, dir.path()).incomplete == "git status: exit 128");
}

TEST_CASE("user work: outside git it is every file there", "[agent][judge]") {
    const TempDir dir;
    FakeShell none;
    none.on("git rev-parse", 128, "");
    dir.write("a/b.txt", "x");
    dir.write("c.txt", "x");
    dir.write("tmp/lol/scratch.txt", "x");
    const auto work = record(none, dir.path());
    REQUIRE(work.files.size() == 2);
    CHECK(work.files[0].path == "a/b.txt");
    CHECK(work.files[0].untracked);
    CHECK_FALSE(record(none, dir.path(), {.files = 1}).incomplete.empty());
}

TEST_CASE("evidence: the user's uncommitted work is set apart from the run's changes",
          "[agent][judge][slow]") {
    TempDir dir;
    RealShell shell;
    for (const auto* name : {"user.txt", "both.txt", "run.txt", "restored.txt"}) {
        dir.write(name, "one\n");
    }
    commit_all(dir);
    for (const auto* name : {"user.txt", "both.txt", "restored.txt", "user-new.txt"}) {
        dir.write(name, "one\nuser\n");
    }
    const auto work = record(shell, dir.path());
    const auto untouched = collect(shell, dir.path(), work);
    CHECK(untouched.diff_stat.empty());
    CHECK(untouched.user_work == "- both.txt (unchanged since)\n- restored.txt (unchanged since)\n"
                                 "- user-new.txt (unchanged since)\n- user.txt (unchanged since)");
    CHECK(untouched.render().contains("(no changes)"));

    dir.write("both.txt", "one\nuser\nrun\n");
    dir.write("run.txt", "one\nrun\n");
    dir.write("run-new.txt", "run\n");
    dir.write("restored.txt", "one\n");
    const auto ev = collect(shell, dir.path(), work);
    CHECK(ev.diff_stat == "both.txt | +2 -0 (the user's uncommitted work was in it before the "
                          "request; changed further since)\nrun.txt | +1 -0\nnew file run-new.txt");
    CHECK(ev.user_work ==
          "- both.txt (changed further since)\n- restored.txt (no longer there as "
          "it was)\n- user-new.txt (unchanged since)\n- user.txt (unchanged since)");
    CHECK(ev.fingerprint() != untouched.fingerprint());
}

TEST_CASE("evidence: the file lol prints its own stderr into is nobody's change, and no new fact",
          "[agent][judge][slow]") {
    const TempDir dir;
    RealShell shell;
    dir.write("a.txt", "one\n");
    commit_all(dir);
    const auto err = dir.path() / "err.txt";
    const StderrInto redirected(err);
    const auto work = record(shell, dir.path());
    REQUIRE(work.files.size() == 1);
    const auto first = collect(shell, dir.path(), work);
    CHECK(first.user_work == "- err.txt (lol's own output)");
    dir.write("err.txt", "lol: waiting for the provider\n"); // the same file, grown
    const auto second = collect(shell, dir.path(), work);
    CHECK(second.user_work == first.user_work);
    CHECK(second.diff_stat.empty());
    CHECK(second.work() == first.work()); // else no round is ever the same as the last
    CHECK(second.fingerprint() == first.fingerprint());
}

TEST_CASE("evidence: without a record nothing is said about who changed what",
          "[agent][judge][slow]") {
    TempDir dir;
    RealShell shell;
    dir.write("a.txt", "one\n");
    commit_all(dir);
    dir.write("a.txt", "two\n");
    const auto ev = collect(
        shell, dir.path(), {.root = dir.path(), .files = {}, .incomplete = "git: timed out"});
    CHECK(ev.diff_stat == "a.txt | +1 -1");
    CHECK(ev.user_work == "unknown (git: timed out): who made which of these changes is not known");
}

TEST_CASE("evidence: long lists are cut and say how much is missing", "[agent][judge]") {
    const TempDir dir;
    FakeShell shell;
    std::string numstat;
    guards::UserWork work{.root = dir.path(), .files = {}, .incomplete = {}};
    for (int i = 0; i < 300; ++i) {
        numstat += std::format("1\t0\trun{:03}", i);
        numstat.push_back('\0');
        work.files.push_back({.path = std::format("user{:03}", i), .hash = 0, .untracked = false});
    }
    shell.on("git diff", 0, numstat);
    shell.on("git status", 0, "");
    shell.on("command -v gh", 127, "");
    const auto ev = collect(shell, dir.path(), work);
    CHECK(ev.diff_stat.ends_with("run199 | +1 -0\n… and 100 more"));
    CHECK(ev.user_work.ends_with("- user049 (committed since)\n… and 250 more"));
}

TEST_CASE("user work: what changed while the run stood still joins its record",
          "[agent][judge][slow]") {
    TempDir dir;
    RealShell shell;
    for (const auto* name : {"user.txt", "run.txt", "both.txt"}) {
        dir.write(name, "one\n");
    }
    commit_all(dir);
    dir.write("user.txt", "two\n");
    auto work = record(shell, dir.path());
    dir.write("run.txt", "by the run\n");
    dir.write("both.txt", "by the run\n");
    work.as_of = wall_clock_ns();
    std::this_thread::sleep_for(std::chrono::milliseconds{20}); // file times are coarser
    add_later(work, record(shell, dir.path()));
    REQUIRE(work.files.size() == 1);

    dir.write("both.txt", "by the user, later\n");
    dir.write("new.txt", "by the user, later\n");
    const auto now = record(shell, dir.path());
    add_later(work, now);
    REQUIRE(work.files.size() == 3);
    CHECK(work.files[0].path == "both.txt");
    CHECK(work.files[0].hash == entry_fingerprint(dir.path() / "both.txt"));
    CHECK(work.files[1].path == "new.txt");
    CHECK(work.files[2].path == "user.txt");
    CHECK(work.find("run.txt") == nullptr);

    std::filesystem::remove(dir.path() / "run.txt");
    add_later(work, record(shell, dir.path()));
    CHECK(work.find("run.txt") != nullptr); // they deleted it
    add_later(work, {.root = work.root, .incomplete = "git: timed out"});
    CHECK(work.incomplete == "git: timed out"); // nobody knows what changed
}

TEST_CASE("user work: the next line has the last one's record, without what is committed since",
          "[agent][judge]") {
    const TempDir dir;
    const auto file = [](std::string path) {
        return lol::guards::UserFile{.path = std::move(path), .hash = 1};
    };
    const lol::guards::UserWork record{
        .root = dir.path(),
        .files = {file("committed.txt"), file("gone/"), file("new/"), file("theirs.txt")},
        .as_of = wall_clock_ns()};
    // `lols.txt` was changed before the last line ended.
    lol::guards::UserWork now{.root = dir.path(),
                              .files = {file("lols.txt"), file("new/a.txt"), file("theirs.txt")}};
    dir.write("lols.txt", "x");
    const auto at = record.as_of + 1'000'000'000;
    auto later = record;
    later.as_of = at;
    CHECK(carried(later, now).files ==
          std::vector<lol::guards::UserFile>{file("new/"), file("theirs.txt")});
    CHECK(carried(later, now).as_of == at);

    // Without a list of then, or of now, or of this checkout, nobody knows whose what is.
    auto none = later;
    none.incomplete = "git: timed out";
    CHECK(carried(none, now) == now);
    none = later;
    none.root = "/elsewhere";
    CHECK(carried(none, now) == now);
    none = later;
    none.as_of = 0;
    CHECK(carried(none, now) == now);
    now.incomplete = "git: timed out";
    CHECK(carried(later, now) == now);
}

TEST_CASE(
    "user work: a record that grows past the limit while runs stand still is no list any more",
    "[agent][judge]") {
    TempDir dir;
    lol::guards::UserWork work{.root = dir.path(), .as_of = 1};
    const auto later = [&](std::string name) {
        dir.write(name, "by the user\n");
        add_later(work, {.root = work.root, .files = {{.path = std::move(name), .hash = 1}}}, 2);
    };
    later("a.txt");
    later("b.txt");
    later("b.txt"); // known
    CHECK(work.files.size() == 2);
    CHECK(work.incomplete.empty());
    later("c.txt");
    CHECK(work.files.empty());
    CHECK(work.incomplete == "more than 2 uncommitted files"); // as a fresh record has it
}

TEST_CASE("evidence: the user's work that was committed is said to be", "[agent][judge][slow]") {
    TempDir dir;
    RealShell shell;
    dir.write("a.txt", "one\n");
    commit_all(dir);
    dir.write("a.txt", "two\n");
    const auto work = record(shell, dir.path());
    commit_all(dir);
    CHECK(collect(shell, dir.path(), work).user_work == "- a.txt (committed since)");
}

TEST_CASE("evidence: a start known at the first collect is asked again after a failure, then kept",
          "[agent][judge][slow]") {
    TempDir dir;
    RealShell shell;
    dir.write("user.txt", "one\n");
    commit_all(dir);
    dir.write("user.txt", "one\nuser\n");
    const auto work = record(shell, dir.path());
    int asked = 0;
    const CommandLog log;
    const auto [stopped, first, second] = run_co(
        [](Shell& sh, std::filesystem::path d, guards::UserWork w, int& n, const CommandLog& l)
            -> asio::awaitable<std::tuple<std::string, std::string, std::string>> {
            EvidenceCollector c(sh, d, [&n, w] { return stopped_once(&n, w); });
            std::string why;
            try {
                (void)co_await c.collect("done", l, "goal");
            } catch (const std::runtime_error& e) {
                why = e.what();
            }
            auto ev = co_await c.collect("done", l, "goal");
            auto again = co_await c.collect("done", l, "goal");
            co_return std::tuple{why, std::move(ev.user_work), std::move(again.user_work)};
        },
        shell,
        dir.path(),
        work,
        asked,
        log);
    CHECK(stopped == "stopped");
    CHECK(first == "- user.txt (unchanged since)");
    CHECK(second == first);
    CHECK(asked == 2);
}

TEST_CASE("user work: a git status cut at its cap is an incomplete record, not a short list",
          "[agent][judge]") {
    // A list cut at the cap misses files: the user's work in them would count as the run's.
    struct CutShell final : Shell {
        std::string root;

        asio::awaitable<std::expected<ShellResult, std::string>>
        run(std::string command, std::filesystem::path /*cwd*/) override {
            if (command.starts_with("git rev-parse")) {
                co_return ShellResult{0, root + "\n", false};
            }
            co_return ShellResult{0, "1 .M N... 100644 100644 100644 a a a.txt", true};
        }
    };

    const TempDir dir;
    CutShell shell;
    shell.root = dir.path().string();
    const auto work = record(shell, dir.path());
    CHECK(work.incomplete.contains("git status"));
    CHECK(work.incomplete.contains("cut"));
}
