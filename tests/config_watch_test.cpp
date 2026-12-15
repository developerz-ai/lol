#include "lol/config/watch.hpp"

#include "support/temp_dir.hpp"
#include <poll.h>

#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <chrono>
#include <expected>
#include <filesystem>
#include <format>
#include <fstream>
#include <thread>
#include <vector>

using namespace std::chrono_literals;
using lol::config::Debounce;
using lol::config::FileWatcher;

namespace {

// How long a test waits for an event it expects. inotify queues events when the write returns and
// wait() returns as soon as they are read (plus one quiet debounce period), so a passing test never
// waits this long; it only bounds a failure. It is generous because a loaded machine (sanitizers,
// a shared CI runner) can stall any process for seconds, and a tight bound there is a flake, not a
// finding. Waits that expect nothing stay short: the events they would see are already queued.
constexpr auto kEvent = 10s;

// True when the watcher's fd becomes readable within kEvent: an event loop would wake.
bool wakes(const FileWatcher& watcher) {
    pollfd ready{.fd = watcher.fd(), .events = POLLIN, .revents = 0};
    return ::poll(&ready, 1, static_cast<int>(std::chrono::milliseconds{kEvent}.count())) == 1;
}

void write(const std::filesystem::path& file, std::string_view text) {
    std::ofstream out{file, std::ios::trunc};
    out << text;
}

} // namespace

TEST_CASE("watch: a missing directory is an error", "[config][watch]") {
    auto watcher = FileWatcher::create();
    REQUIRE(watcher.has_value());
    const lol::test::TempDir dir;
    const auto added = watcher->add(dir.path() / "nope" / "config.toml");
    REQUIRE_FALSE(added.has_value());
    CHECK(added.error().code == lol::config::Code::io);
}

TEST_CASE("watch: nothing changed is a timeout with no files", "[config][watch]") {
    const lol::test::TempDir dir;
    auto watcher = FileWatcher::create();
    REQUIRE(watcher.has_value());
    REQUIRE(watcher->add(dir.path() / "config.toml").has_value());
    write(dir.path() / "other.txt", "not watched");
    const auto changed = watcher->wait(0ms);
    REQUIRE(changed.has_value());
    CHECK(changed->empty());
}

TEST_CASE("watch: an edit fires on its event, a burst once", "[config][watch]") {
    const lol::test::TempDir dir;
    const auto config = dir.path() / "config.toml";
    const auto mcp = dir.path() / ".mcp.json";
    write(config, "[a]\n");
    auto watcher = FileWatcher::create(20ms);
    REQUIRE(watcher.has_value());
    REQUIRE(watcher->add(config).has_value());
    REQUIRE(watcher->add(mcp).has_value());

    write(config, "[b]\n");
    write(config, "[c]\n");
    write(mcp, "{}"); // created after the watch started
    // Ordering, not wall time: the wait ends because the events arrived, long before its
    // timeout. Latency is the kernel's delivery plus one quiet debounce period (20 ms here).
    const auto start = std::chrono::steady_clock::now();
    const auto changed = watcher->wait(kEvent);
    REQUIRE(changed.has_value());
    CHECK(std::chrono::steady_clock::now() - start < kEvent);
    CHECK(*changed == std::vector<std::filesystem::path>{mcp, config});

    // The burst was reported once.
    const auto again = watcher->wait(0ms);
    REQUIRE(again.has_value());
    CHECK(again->empty());
}

// The debounce rule on synthetic time points: no scheduler, no kernel, no flake.
TEST_CASE("watch: an isolated edit is reported one quiet period after its event, within 500 ms",
          "[config][watch]") {
    const Debounce::Clock::time_point t0{};
    const Debounce burst{lol::config::kDefaultDebounce, t0};
    CHECK(burst.report_at() == t0 + lol::config::kDefaultDebounce);
    CHECK(burst.report_at() - t0 <= 500ms); // the plan's bound, plus the kernel's delivery
}

TEST_CASE("watch: events inside the quiet period fold into one report", "[config][watch]") {
    const Debounce::Clock::time_point t0{};
    Debounce burst{50ms, t0};
    burst.event(t0 + 30ms); // before t0 + 50 ms: same burst, the report moves
    CHECK(burst.report_at() == t0 + 80ms);
    burst.event(t0 + 79ms);
    CHECK(burst.report_at() == t0 + 129ms);
    burst.event(t0 + 10ms); // late delivery of an older event never pulls it earlier
    CHECK(burst.report_at() == t0 + 129ms);
}

namespace {

// Scripted events on a fake clock, for settle(): ready() jumps the clock to the next event when
// it falls inside the timeout, else to the timeout; collect() takes every event due.
struct Script {
    std::vector<Debounce::Clock::time_point> events; // ascending
    Debounce::Clock::time_point now;
    int collects = 0;

    std::expected<void, lol::config::Error> run(std::chrono::milliseconds quiet) {
        return lol::config::settle(
            quiet,
            [this](std::chrono::milliseconds timeout) -> std::expected<bool, lol::config::Error> {
                if (!events.empty() && events.front() <= now + timeout) {
                    now = std::max(now, events.front());
                    return true;
                }
                now += timeout;
                return false;
            },
            [this]() -> std::expected<void, lol::config::Error> {
                ++collects;
                std::erase_if(events, [&](auto at) { return at <= now; });
                return {};
            },
            [this] { return now; });
    }
};

} // namespace

TEST_CASE("watch: a write inside the quiet period moves the report", "[config][watch]") {
    const Debounce::Clock::time_point t0{};
    Script script{.events = {t0 + 40ms}, .now = t0, .collects = 0};
    REQUIRE(script.run(50ms).has_value());
    CHECK(script.collects == 1);
    CHECK(script.now == t0 + 90ms); // a full quiet period after the second write
}

TEST_CASE("watch: a write after the quiet period is left for the next report", "[config][watch]") {
    const Debounce::Clock::time_point t0{};
    Script script{.events = {t0 + 60ms}, .now = t0, .collects = 0};
    REQUIRE(script.run(50ms).has_value());
    CHECK(script.collects == 0);
    CHECK(script.now == t0 + 50ms);
    CHECK(script.events.size() == 1);
}

TEST_CASE("watch: settle reports a never-quiet file after 20 periods", "[config][watch]") {
    const Debounce::Clock::time_point t0{};
    Script script{.events = {}, .now = t0, .collects = 0};
    for (auto at = t0 + 10ms; at < t0 + 5s; at += 10ms) {
        script.events.push_back(at);
    }
    REQUIRE(script.run(50ms).has_value());
    CHECK(script.now == t0 + Debounce::kMaxPeriods * 50ms);
}

TEST_CASE("watch: a file that never stops changing is reported after 20 periods",
          "[config][watch]") {
    const Debounce::Clock::time_point t0{};
    Debounce burst{50ms, t0};
    for (auto at = t0; at < t0 + 5s; at += 10ms) {
        burst.event(at);
    }
    CHECK(burst.report_at() == t0 + Debounce::kMaxPeriods * 50ms);
}

TEST_CASE("watch: a symlinked file fires when its target is edited", "[config][watch]") {
    const lol::test::TempDir dir;
    std::filesystem::create_directories(dir.path() / "dotfiles");
    std::filesystem::create_directories(dir.path() / "home");
    const auto target = dir.path() / "dotfiles" / "config.toml";
    const auto link = dir.path() / "home" / "config.toml";
    write(target, "[a]\n");
    std::filesystem::create_symlink(target, link);
    auto watcher = FileWatcher::create(20ms);
    REQUIRE(watcher.has_value());
    REQUIRE(watcher->add(link).has_value());

    write(target, "[b]\n");
    const auto changed = watcher->wait(kEvent);
    REQUIRE(changed.has_value());
    CHECK(*changed == std::vector<std::filesystem::path>{link});
}

TEST_CASE("watch: a re-pointed symlink is followed to its new target", "[config][watch]") {
    const lol::test::TempDir dir;
    std::filesystem::create_directories(dir.path() / "a");
    std::filesystem::create_directories(dir.path() / "b");
    const auto old_target = dir.path() / "a" / "config.toml";
    const auto new_target = dir.path() / "b" / "config.toml";
    const auto link = dir.path() / "config.toml";
    write(old_target, "[a]\n");
    write(new_target, "[b]\n");
    std::filesystem::create_symlink(old_target, link);
    auto watcher = FileWatcher::create(20ms);
    REQUIRE(watcher.has_value());
    REQUIRE(watcher->add(link).has_value());

    // Re-point atomically, as `ln -sfn` through a temp link would.
    std::filesystem::create_symlink(new_target, dir.path() / "config.toml.new");
    std::filesystem::rename(dir.path() / "config.toml.new", link);
    const auto repointed = watcher->wait(kEvent);
    REQUIRE(repointed.has_value());
    CHECK(*repointed == std::vector<std::filesystem::path>{link});

    write(new_target, "[c]\n");
    const auto edited = watcher->wait(kEvent);
    REQUIRE(edited.has_value());
    CHECK(*edited == std::vector<std::filesystem::path>{link});

    write(old_target, "[d]\n"); // no longer the config
    const auto unrelated = watcher->wait(100ms);
    REQUIRE(unrelated.has_value());
    CHECK(unrelated->empty());
}

TEST_CASE("watch: a symlink re-pointed at a file not yet created is followed", "[config][watch]") {
    const lol::test::TempDir dir;
    std::filesystem::create_directories(dir.path() / "a");
    std::filesystem::create_directories(dir.path() / "b");
    const auto old_target = dir.path() / "a" / "config.toml";
    const auto new_target = dir.path() / "b" / "config.toml"; // does not exist yet
    const auto link = dir.path() / "config.toml";
    write(old_target, "[a]\n");
    std::filesystem::create_symlink(old_target, link);
    auto watcher = FileWatcher::create(20ms);
    REQUIRE(watcher.has_value());
    REQUIRE(watcher->add(link).has_value());

    std::filesystem::create_symlink(new_target, dir.path() / "config.toml.new");
    std::filesystem::rename(dir.path() / "config.toml.new", link);
    REQUIRE(watcher->wait(kEvent).value() == std::vector<std::filesystem::path>{link});

    write(new_target, "[b]\n");
    const auto created = watcher->wait(kEvent);
    REQUIRE(created.has_value());
    CHECK(*created == std::vector<std::filesystem::path>{link});
}

TEST_CASE("watch: a re-pointed link in the middle of a symlink chain is followed",
          "[config][watch]") {
    const lol::test::TempDir dir;
    for (const auto* sub : {"links", "data"}) {
        std::filesystem::create_directories(dir.path() / sub);
    }
    const auto first = dir.path() / "data" / "a.toml";
    const auto second = dir.path() / "data" / "b.toml";
    const auto current = dir.path() / "links" / "current";
    const auto link = dir.path() / "config.toml";
    write(first, "[a]\n");
    write(second, "[b]\n");
    std::filesystem::create_symlink(first, current);
    std::filesystem::create_symlink(current, link); // config.toml → current → a.toml
    auto watcher = FileWatcher::create(20ms);
    REQUIRE(watcher.has_value());
    REQUIRE(watcher->add(link).has_value());

    // Only the middle link changes: config.toml itself is untouched.
    std::filesystem::create_symlink(second, dir.path() / "links" / "current.new");
    std::filesystem::rename(dir.path() / "links" / "current.new", current);
    REQUIRE(watcher->wait(kEvent).value() == std::vector<std::filesystem::path>{link});

    write(second, "[c]\n");
    const auto edited = watcher->wait(kEvent);
    REQUIRE(edited.has_value());
    CHECK(*edited == std::vector<std::filesystem::path>{link});

    write(first, "[d]\n"); // no longer the config
    const auto unrelated = watcher->wait(100ms);
    REQUIRE(unrelated.has_value());
    CHECK(unrelated->empty());
}

TEST_CASE("watch: a symlink re-pointed into a directory not yet created is followed",
          "[config][watch]") {
    const lol::test::TempDir dir;
    std::filesystem::create_directories(dir.path() / "a");
    const auto old_target = dir.path() / "a" / "config.toml";
    const auto new_dir = dir.path() / "new-dir" / "sub";
    const auto new_target = new_dir / "config.toml";
    const auto link = dir.path() / "config.toml";
    write(old_target, "[a]\n");
    std::filesystem::create_symlink(old_target, link);
    auto watcher = FileWatcher::create(20ms);
    REQUIRE(watcher.has_value());
    REQUIRE(watcher->add(link).has_value());

    std::filesystem::create_symlink(new_target, dir.path() / "config.toml.new");
    std::filesystem::rename(dir.path() / "config.toml.new", link);
    REQUIRE(watcher->wait(kEvent).value() == std::vector<std::filesystem::path>{link});

    // One level at a time: each must wake the watcher on its own, so the second level is seen
    // only if the watcher moved its ancestor watch down to the first.
    std::filesystem::create_directory(new_dir.parent_path());
    REQUIRE(wakes(*watcher));
    REQUIRE(watcher->wait(0ms).has_value()); // drains it; the target is still unreachable
    std::filesystem::create_directory(new_dir);
    REQUIRE(wakes(*watcher));
    write(new_target, "[b]\n");
    const auto created = watcher->wait(kEvent);
    REQUIRE(created.has_value());
    CHECK(*created == std::vector<std::filesystem::path>{link});

    write(new_target, "[c]\n"); // and it stays watched
    const auto edited = watcher->wait(kEvent);
    REQUIRE(edited.has_value());
    CHECK(*edited == std::vector<std::filesystem::path>{link});
}

TEST_CASE("watch: a re-pointed directory link on the way to the target is followed",
          "[config][watch]") {
    const lol::test::TempDir dir;
    const auto releases = dir.path() / "data" / "releases";
    for (const auto* release : {"a", "b"}) {
        std::filesystem::create_directories(releases / release);
        write(releases / release / "config.toml", std::format("[{}]\n", release));
    }
    const auto current = dir.path() / "data" / "current";
    const auto link = dir.path() / "config.toml";
    std::filesystem::create_directory_symlink(releases / "a", current);
    // config.toml → data/current/config.toml, and data/current → releases/a.
    std::filesystem::create_symlink(current / "config.toml", link);
    auto watcher = FileWatcher::create(20ms);
    REQUIRE(watcher.has_value());
    REQUIRE(watcher->add(link).has_value());

    // Only the directory link changes: neither config.toml nor its own target path does.
    std::filesystem::create_directory_symlink(releases / "b", dir.path() / "data" / "current.new");
    std::filesystem::rename(dir.path() / "data" / "current.new", current);
    REQUIRE(watcher->wait(kEvent).value() == std::vector<std::filesystem::path>{link});

    write(releases / "b" / "config.toml", "[c]\n");
    const auto edited = watcher->wait(kEvent);
    REQUIRE(edited.has_value());
    CHECK(*edited == std::vector<std::filesystem::path>{link});

    write(releases / "a" / "config.toml", "[d]\n"); // no longer the config
    const auto unrelated = watcher->wait(100ms);
    REQUIRE(unrelated.has_value());
    CHECK(unrelated->empty());
}

TEST_CASE("watch: a missing directory before .. in a link target is watched", "[config][watch]") {
    // The kernel cannot pass a missing directory, even to leave it with `..`: the config becomes
    // readable only when that directory is created, so its creation alone must be reported.
    const lol::test::TempDir dir;
    std::filesystem::create_directories(dir.path() / "staging");
    std::filesystem::create_directories(dir.path() / "live");
    write(dir.path() / "real.toml", "[a]\n");
    write(dir.path() / "live" / "config.toml", "[b]\n");
    const auto shallow = dir.path() / "config.toml";
    const auto deep = dir.path() / "deep.toml";
    std::filesystem::create_symlink("missing/../real.toml", shallow);
    std::filesystem::create_symlink("staging/missing/../../live/config.toml", deep);
    auto watcher = FileWatcher::create(20ms);
    REQUIRE(watcher.has_value());
    REQUIRE(watcher->add(shallow).has_value());
    REQUIRE(watcher->add(deep).has_value());

    std::filesystem::create_directory(dir.path() / "missing");
    REQUIRE(watcher->wait(kEvent).value() == std::vector<std::filesystem::path>{shallow});
    std::filesystem::create_directory(dir.path() / "staging" / "missing");
    REQUIRE(watcher->wait(kEvent).value() == std::vector<std::filesystem::path>{deep});

    write(dir.path() / "live" / "config.toml", "[c]\n"); // reachable now, so watched
    const auto edited = watcher->wait(kEvent);
    REQUIRE(edited.has_value());
    CHECK(*edited == std::vector<std::filesystem::path>{deep});
}

TEST_CASE("watch: a link to a missing directory before .. in a link target is watched",
          "[config][watch]") {
    const lol::test::TempDir dir;
    write(dir.path() / "real.toml", "[a]\n");
    std::filesystem::create_directory_symlink(dir.path() / "missing", dir.path() / "alias");
    const auto config = dir.path() / "config.toml";
    std::filesystem::create_symlink("alias/../real.toml", config); // alias → missing
    auto watcher = FileWatcher::create(20ms);
    REQUIRE(watcher.has_value());
    REQUIRE(watcher->add(config).has_value());

    std::filesystem::create_directory(dir.path() / "missing"); // alone makes it readable
    const auto created = watcher->wait(kEvent);
    REQUIRE(created.has_value());
    CHECK(*created == std::vector<std::filesystem::path>{config});
}

TEST_CASE("watch: a directory on the way to a link target moved away and recreated",
          "[config][watch]") {
    const lol::test::TempDir dir;
    const auto inner = dir.path() / "outer" / "inner";
    std::filesystem::create_directories(inner);
    write(inner / "config.toml", "[a]\n");
    const auto config = dir.path() / "config.toml";
    std::filesystem::create_symlink(inner / "config.toml", config);
    auto watcher = FileWatcher::create(20ms);
    REQUIRE(watcher.has_value());
    REQUIRE(watcher->add(config).has_value());

    std::filesystem::rename(dir.path() / "outer", dir.path() / "old");
    REQUIRE(watcher->wait(kEvent).value() == std::vector<std::filesystem::path>{config});
    std::filesystem::create_directories(inner);
    write(inner / "config.toml", "[b]\n");
    REQUIRE(watcher->wait(kEvent).value() == std::vector<std::filesystem::path>{config});

    write(inner / "config.toml", "[c]\n"); // the new tree is watched
    const auto edited = watcher->wait(kEvent);
    REQUIRE(edited.has_value());
    CHECK(*edited == std::vector<std::filesystem::path>{config});
    write(dir.path() / "old" / "inner" / "config.toml", "[d]\n"); // the moved one is not
    const auto unrelated = watcher->wait(100ms);
    REQUIRE(unrelated.has_value());
    CHECK(unrelated->empty());
}

TEST_CASE("watch: a directory link in the watched path replaced by a real directory",
          "[config][watch]") {
    const lol::test::TempDir dir;
    std::filesystem::create_directories(dir.path() / "a");
    write(dir.path() / "a" / "config.toml", "[a]\n");
    const auto current = dir.path() / "current";
    std::filesystem::create_directory_symlink(dir.path() / "a", current);
    const auto config = current / "config.toml"; // the path given goes through the link
    auto watcher = FileWatcher::create(20ms);
    REQUIRE(watcher.has_value());
    REQUIRE(watcher->add(config).has_value());

    std::filesystem::remove(current);
    std::filesystem::create_directory(current);
    REQUIRE(watcher->wait(kEvent).value() == std::vector<std::filesystem::path>{config});
    write(config, "[b]\n"); // the file in the real directory is watched now
    const auto created = watcher->wait(kEvent);
    REQUIRE(created.has_value());
    CHECK(*created == std::vector<std::filesystem::path>{config});
    write(dir.path() / "a" / "config.toml", "[c]\n"); // the old target is not
    const auto unrelated = watcher->wait(100ms);
    REQUIRE(unrelated.has_value());
    CHECK(unrelated->empty());
}

TEST_CASE("watch: two links into a tree replaced before the next wait both leave the old tree",
          "[config][watch]") {
    const lol::test::TempDir dir;
    const auto inner = dir.path() / "outer" / "inner";
    std::filesystem::create_directories(inner);
    write(inner / "config.toml", "[a]\n");
    const auto first = dir.path() / "first.toml";
    const auto second = dir.path() / "second.toml";
    std::filesystem::create_symlink(inner / "config.toml", first);
    std::filesystem::create_symlink(inner / "config.toml", second);
    auto watcher = FileWatcher::create(20ms);
    REQUIRE(watcher.has_value());
    REQUIRE(watcher->add(first).has_value());
    REQUIRE(watcher->add(second).has_value());

    // Replaced at once: by the time wait() runs, the new tree is already there.
    std::filesystem::rename(dir.path() / "outer", dir.path() / "old");
    std::filesystem::create_directories(inner);
    write(inner / "config.toml", "[b]\n");
    REQUIRE(watcher->wait(kEvent).value() == std::vector<std::filesystem::path>{first, second});

    write(dir.path() / "old" / "inner" / "config.toml", "[c]\n"); // neither config any more
    const auto unrelated = watcher->wait(100ms);
    REQUIRE(unrelated.has_value());
    CHECK(unrelated->empty());
    write(inner / "config.toml", "[d]\n");
    REQUIRE(watcher->wait(kEvent).value() == std::vector<std::filesystem::path>{first, second});
}

TEST_CASE("watch: a directory shared by a config and its target moved and recreated",
          "[config][watch]") {
    const lol::test::TempDir dir;
    const auto outer = dir.path() / "outer";
    const auto make_tree = [&](std::string_view text) {
        std::filesystem::create_directories(outer / "home");
        std::filesystem::create_directories(outer / "data");
        write(outer / "data" / "config.toml", text);
        std::filesystem::create_symlink(outer / "data" / "config.toml",
                                        outer / "home" / "config.toml");
    };
    make_tree("[a]\n");
    const auto config = outer / "home" / "config.toml";
    auto watcher = FileWatcher::create(20ms);
    REQUIRE(watcher.has_value());
    REQUIRE(watcher->add(config).has_value());

    std::filesystem::rename(outer, dir.path() / "old");
    make_tree("[b]\n");
    REQUIRE(watcher->wait(kEvent).value() == std::vector<std::filesystem::path>{config});

    write(outer / "data" / "config.toml", "[c]\n"); // the new tree is watched
    REQUIRE(watcher->wait(kEvent).value() == std::vector<std::filesystem::path>{config});
    write(dir.path() / "old" / "data" / "config.toml", "[d]\n"); // the old one is not
    const auto unrelated = watcher->wait(100ms);
    REQUIRE(unrelated.has_value());
    CHECK(unrelated->empty());
}

TEST_CASE("watch: a re-pointed chain that still reaches the old target keeps watching it",
          "[config][watch]") {
    const lol::test::TempDir dir;
    for (const auto* sub : {"a", "b"}) {
        std::filesystem::create_directories(dir.path() / sub);
    }
    write(dir.path() / "a" / "config.toml", "[a]\n");
    std::filesystem::create_symlink(dir.path() / "a" / "config.toml",
                                    dir.path() / "b" / "config.toml"); // b's links back to a's
    const auto current = dir.path() / "current";
    std::filesystem::create_directory_symlink(dir.path() / "a", current);
    const auto config = current / "config.toml";
    auto watcher = FileWatcher::create(20ms);
    REQUIRE(watcher.has_value());
    REQUIRE(watcher->add(config).has_value());

    std::filesystem::create_directory_symlink(dir.path() / "b", dir.path() / "current.new");
    std::filesystem::rename(dir.path() / "current.new", current);
    REQUIRE(watcher->wait(kEvent).value() == std::vector<std::filesystem::path>{config});
    write(dir.path() / "a" / "config.toml", "[b]\n"); // still the config, through b
    const auto edited = watcher->wait(kEvent);
    REQUIRE(edited.has_value());
    CHECK(*edited == std::vector<std::filesystem::path>{config});
}

TEST_CASE("watch: a directory left again with .. is watched", "[config][watch]") {
    const lol::test::TempDir dir;
    std::filesystem::create_directories(dir.path() / "staging");
    write(dir.path() / "real.toml", "[a]\n");
    const auto config = dir.path() / "config.toml";
    std::filesystem::create_symlink("staging/../real.toml", config);
    auto watcher = FileWatcher::create(20ms);
    REQUIRE(watcher.has_value());
    REQUIRE(watcher->add(config).has_value());

    std::filesystem::remove(dir.path() / "staging"); // the config is unreadable now
    const auto removed = watcher->wait(kEvent);
    REQUIRE(removed.has_value());
    CHECK(*removed == std::vector<std::filesystem::path>{config});
}

TEST_CASE("watch: a target directory moved away, re-pointed, then recreated stays unwatched",
          "[config][watch]") {
    const lol::test::TempDir dir;
    for (const auto* sub : {"a", "b"}) {
        std::filesystem::create_directories(dir.path() / sub);
        write(dir.path() / sub / "config.toml", "[x]\n");
    }
    const auto config = dir.path() / "config.toml";
    std::filesystem::create_symlink(dir.path() / "a" / "config.toml", config);
    auto watcher = FileWatcher::create(20ms);
    REQUIRE(watcher.has_value());
    REQUIRE(watcher->add(config).has_value());

    std::filesystem::rename(dir.path() / "a", dir.path() / "a.old");
    REQUIRE(watcher->wait(kEvent).value() == std::vector<std::filesystem::path>{config});
    std::filesystem::create_symlink(dir.path() / "b" / "config.toml", dir.path() / "link.new");
    std::filesystem::rename(dir.path() / "link.new", config);
    REQUIRE(watcher->wait(kEvent).value() == std::vector<std::filesystem::path>{config});
    std::filesystem::create_directories(dir.path() / "a"); // the old target's place, recreated
    write(dir.path() / "a" / "config.toml", "[y]\n");
    const auto unrelated = watcher->wait(100ms);
    REQUIRE(unrelated.has_value());
    CHECK(unrelated->empty());
    write(dir.path() / "b" / "config.toml", "[z]\n");
    REQUIRE(watcher->wait(kEvent).value() == std::vector<std::filesystem::path>{config});
}

TEST_CASE("watch: two files through a re-pointed directory link, the old target then moved",
          "[config][watch]") {
    const lol::test::TempDir dir;
    for (const auto* sub : {"a", "b"}) {
        std::filesystem::create_directories(dir.path() / sub);
        write(dir.path() / sub / "config.toml", "[x]\n");
        write(dir.path() / sub / "other.toml", "[x]\n");
    }
    const auto current = dir.path() / "current";
    std::filesystem::create_directory_symlink(dir.path() / "a", current);
    const auto config = current / "config.toml";
    const auto other = dir.path() / "a" / "other.toml";
    auto watcher = FileWatcher::create(20ms);
    REQUIRE(watcher.has_value());
    REQUIRE(watcher->add(config).has_value());
    REQUIRE(watcher->add(other).has_value());

    std::filesystem::create_directory_symlink(dir.path() / "b", dir.path() / "current.new");
    std::filesystem::rename(dir.path() / "current.new", current);
    REQUIRE(watcher->wait(kEvent).value() == std::vector<std::filesystem::path>{config});
    std::filesystem::rename(dir.path() / "a", dir.path() / "a.old");
    REQUIRE(watcher->wait(kEvent).value() == std::vector<std::filesystem::path>{other});

    write(dir.path() / "b" / "other.toml", "[y]\n"); // neither file
    const auto unrelated = watcher->wait(100ms);
    REQUIRE(unrelated.has_value());
    CHECK(unrelated->empty());
    write(dir.path() / "b" / "config.toml", "[z]\n");
    REQUIRE(watcher->wait(kEvent).value() == std::vector<std::filesystem::path>{config});
}

TEST_CASE("watch: a link re-pointed during the debounce of its own edit is followed",
          "[config][watch]") {
    const lol::test::TempDir dir;
    for (const auto* sub : {"a", "b"}) {
        std::filesystem::create_directories(dir.path() / sub);
        write(dir.path() / sub / "config.toml", "[x]\n");
    }
    const auto config = dir.path() / "config.toml";
    std::filesystem::create_symlink(dir.path() / "a" / "config.toml", config);
    auto watcher = FileWatcher::create(2s); // room for the writer below to land in the burst
    REQUIRE(watcher.has_value());
    REQUIRE(watcher->add(config).has_value());

    write(dir.path() / "a" / "config.toml", "[y]\n"); // starts the burst: config reported
    // Once wait() has drained that edit (the fd is no longer readable), re-point the link: the
    // second drain reports config again, which must still move the watches to b. If the writer
    // is late, the re-point lands in the next wait instead, and the test holds either way.
    std::jthread writer{[&] {
        pollfd pending{.fd = watcher->fd(), .events = POLLIN, .revents = 0};
        for (int i = 0; i < 5000 && ::poll(&pending, 1, 0) == 1; ++i) {
            std::this_thread::sleep_for(1ms);
        }
        std::filesystem::create_symlink(dir.path() / "b" / "config.toml", dir.path() / "link.new");
        std::filesystem::rename(dir.path() / "link.new", config);
    }};
    REQUIRE(watcher->wait(kEvent).value() == std::vector<std::filesystem::path>{config});
    writer.join();
    REQUIRE(watcher->wait(0ms).has_value()); // takes a late re-point, if any

    write(dir.path() / "b" / "config.toml", "[z]\n"); // the final target is watched
    const auto edited = watcher->wait(kEvent);
    REQUIRE(edited.has_value());
    CHECK(*edited == std::vector<std::filesystem::path>{config});
}

TEST_CASE("watch: queued edits are reported without waiting on the timeout", "[config][watch]") {
    // The report needs no wall time beyond one quiet debounce period: with the events already
    // queued, a zero timeout reports them. A watcher that held reports until a deadline, or
    // polled on a timer, returns nothing here.
    const lol::test::TempDir dir;
    const auto config = dir.path() / "config.toml";
    auto watcher = FileWatcher::create(20ms);
    REQUIRE(watcher.has_value());
    REQUIRE(watcher->add(config).has_value());
    write(config, "[a]\n");
    const auto changed = watcher->wait(0ms);
    REQUIRE(changed.has_value());
    CHECK(*changed == std::vector<std::filesystem::path>{config});
}

TEST_CASE("watch: a symlink replaced by a file and back is still watched", "[config][watch]") {
    const lol::test::TempDir dir;
    std::filesystem::create_directories(dir.path() / "a");
    const auto target = dir.path() / "a" / "config.toml";
    const auto link = dir.path() / "config.toml";
    write(target, "[a]\n");
    std::filesystem::create_symlink(target, link);
    auto watcher = FileWatcher::create(20ms);
    REQUIRE(watcher.has_value());
    REQUIRE(watcher->add(link).has_value());

    std::filesystem::remove(link);
    write(link, "[plain]\n"); // a regular file now
    REQUIRE(watcher->wait(kEvent).value() == std::vector<std::filesystem::path>{link});

    std::filesystem::remove(link);
    std::filesystem::create_symlink(target, link); // a symlink again
    REQUIRE(watcher->wait(kEvent).value() == std::vector<std::filesystem::path>{link});

    write(target, "[b]\n"); // the target is followed again
    REQUIRE(watcher->wait(kEvent).value() == std::vector<std::filesystem::path>{link});
    std::filesystem::remove(link);
    write(link, "[plain2]\n"); // and the link's own path is still watched
    const auto replaced = watcher->wait(kEvent);
    REQUIRE(replaced.has_value());
    CHECK(*replaced == std::vector<std::filesystem::path>{link});
}

TEST_CASE("watch: fd() wakes when a removed directory comes back", "[config][watch]") {
    const lol::test::TempDir dir;
    const auto lol_dir = dir.path() / "lol";
    std::filesystem::create_directories(lol_dir);
    const auto config = lol_dir / "config.toml";
    auto watcher = FileWatcher::create(20ms);
    REQUIRE(watcher.has_value());
    REQUIRE(watcher->add(config).has_value());

    std::filesystem::remove_all(lol_dir);
    const auto removed = watcher->wait(kEvent);
    REQUIRE(removed.has_value());
    CHECK(*removed == std::vector<std::filesystem::path>{config});

    // An event loop only polls fd(): recreating the directory must make it readable.
    std::filesystem::create_directories(lol_dir);
    pollfd ready{.fd = watcher->fd(), .events = POLLIN, .revents = 0};
    REQUIRE(::poll(&ready, 1, 500) == 1);
    write(config, "[b]\n");
    const auto back = watcher->wait(kEvent);
    REQUIRE(back.has_value());
    CHECK(*back == std::vector<std::filesystem::path>{config});
}

TEST_CASE("watch: a directory moved away and recreated is watched again", "[config][watch]") {
    const lol::test::TempDir dir;
    const auto lol_dir = dir.path() / "lol";
    std::filesystem::create_directories(lol_dir);
    const auto config = lol_dir / "config.toml";
    write(config, "[a]\n");
    auto watcher = FileWatcher::create(20ms);
    REQUIRE(watcher.has_value());
    REQUIRE(watcher->add(config).has_value());

    std::filesystem::rename(lol_dir, dir.path() / "old");
    const auto moved = watcher->wait(kEvent);
    REQUIRE(moved.has_value());
    CHECK(*moved == std::vector<std::filesystem::path>{config});

    std::filesystem::create_directories(lol_dir);
    write(config, "[b]\n");
    const auto rearmed = watcher->wait(kEvent); // re-arms, reports the file
    REQUIRE(rearmed.has_value());
    CHECK(*rearmed == std::vector<std::filesystem::path>{config});

    write(config, "[c]\n");
    const auto edited = watcher->wait(kEvent);
    REQUIRE(edited.has_value());
    CHECK(*edited == std::vector<std::filesystem::path>{config});
}

TEST_CASE("watch: an atomic save (temp file + rename) fires", "[config][watch]") {
    const lol::test::TempDir dir;
    const auto config = dir.path() / "config.toml";
    write(config, "[a]\n");
    auto watcher = FileWatcher::create(20ms);
    REQUIRE(watcher.has_value());
    REQUIRE(watcher->add(config).has_value());

    write(dir.path() / ".config.toml.tmp", "[b]\n");
    std::filesystem::rename(dir.path() / ".config.toml.tmp", config);
    const auto changed = watcher->wait(kEvent);
    REQUIRE(changed.has_value());
    CHECK(*changed == std::vector<std::filesystem::path>{config});
}
