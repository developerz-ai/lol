#include "lol/os/places.hpp"
#include "lol/tools/fs.hpp"
#include "lol/tools/state.hpp"

#include "support/process_state.hpp"
#include "support/tools_fakes.hpp"
#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>

#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cstdint>
#include <format>
#include <optional>
#include <string>
#include <string_view>
#include <thread>
#include <utility>
#include <vector>

using namespace lol::tools;

TEST_CASE("line set: ranges that touch or overlap are one", "[tools][state]") {
    using Ranges = std::vector<std::pair<std::int64_t, std::int64_t>>;
    LineSet lines;
    const auto now = [&lines] { return Ranges(lines.ranges().begin(), lines.ranges().end()); };
    CHECK(lines.first_missing() == 1);
    lines.add(10, 20);
    CHECK(lines.first_missing() == 1);
    lines.add(30, 40);
    lines.add(5, 5);
    CHECK(now() == Ranges{{5, 5}, {10, 20}, {30, 40}});
    lines.add(6, 9); // fills a gap: touches both
    CHECK(now() == Ranges{{5, 20}, {30, 40}});
    lines.add(12, 13); // inside
    lines.add(22, 28); // touches neither
    CHECK(now() == Ranges{{5, 20}, {22, 28}, {30, 40}});
    lines.add(1, 50); // over all of them
    CHECK(now() == Ranges{{1, 50}});
    CHECK(lines.first_missing() == 51);
}

TEST_CASE("record_page: pages of the same bytes add up to a whole read", "[tools][state]") {
    FileState fs;
    const auto page = [&fs](std::uint64_t hash, std::int64_t first, std::int64_t last) {
        ShownLines shown{.total = 10};
        shown.lines.add(first, last);
        fs.record_page("/x/a", hash, std::nullopt, shown, "");
        return lol::test::must(fs.seen_as("/x/a"));
    };
    CHECK_FALSE(page(1, 1, 4).whole);
    CHECK(page(1, 1, 4).unseen == 5);
    CHECK_FALSE(page(2, 5, 10).whole); // other bytes: what was seen of the old ones is no part
    CHECK(page(2, 5, 10).unseen == 1);
    CHECK(page(2, 1, 4).whole);
    CHECK(page(2, 3, 3).whole); // a look at one line takes nothing away
    fs.record_page("/x/empty", 3, std::nullopt, ShownLines{}, "");
    CHECK(lol::test::must(fs.seen_as("/x/empty")).whole); // no line of it is missing
}

namespace {

// One file of ten lines, seen by calls that have a name, each of which may be lost.
struct SeenBy {
    FileState files{};
    std::uint64_t hash = 1; // an edit and a write make other bytes

    void page(std::int64_t first, std::int64_t last, std::string_view call) {
        ShownLines shown{.total = 10};
        shown.lines.add(first, last);
        files.record_page("/x/a", hash, std::nullopt, shown, call);
    }

    void edit(std::string_view call) {
        files.record_edit("/x/a", ++hash, std::nullopt, whole(), call);
    }

    void write(std::string_view call) {
        files.record("/x/a", ++hash, std::nullopt, FileOp::write, call);
    }

    void lose(const std::vector<std::string>& calls) { files.forget_shown(calls); }

    [[nodiscard]] bool whole() const { return lol::test::must(files.seen_as("/x/a")).whole; }

    [[nodiscard]] std::int64_t unseen() const {
        return lol::test::must(files.seen_as("/x/a")).unseen;
    }
};

} // namespace

TEST_CASE("forget_shown: a file is seen as long as every call that showed it stands",
          "[tools][state]") {
    // Every file was forgotten with one summary, those whose text it had kept as well.
    SeenBy a;
    SECTION("one page with all of it is enough, whatever showed it before") {
        a.page(1, 4, "r1");
        a.page(5, 10, "r2");
        a.page(1, 10, "r3");
        a.lose({"r1", "r2"});
        CHECK(a.whole());
        a.lose({"r3"});
        CHECK_FALSE(a.whole());
        CHECK(a.files.seen("/x/a")); // as far as an edit goes
        CHECK(a.unseen() == 1);
    }
    SECTION("pages that add up are all needed") {
        a.page(1, 4, "r1");
        a.page(5, 10, "r2");
        a.page(2, 3, "r3"); // adds nothing: its going takes nothing
        a.lose({"r3", "b9#1"});
        CHECK(a.whole());
        a.lose({"r1"});
        CHECK_FALSE(a.whole());
        a.page(1, 4, "r4"); // what `r2` showed was forgotten with the rest
        CHECK_FALSE(a.whole());
        CHECK(a.unseen() == 5);
    }
    SECTION("a part of it goes with its call") {
        a.page(1, 4, "r1");
        a.lose({"r1"});
        a.page(5, 10, "r2");
        CHECK_FALSE(a.whole());
        CHECK(a.unseen() == 1);
    }
    SECTION("after an edit it is what was read and the edit") {
        const auto* gone = GENERATE("r1", "e1", "e2");
        a.page(1, 10, "r1");
        a.edit("e1");
        a.edit("e2");
        a.lose({"r0"});
        CHECK(a.whole());
        a.lose({gone});
        CHECK_FALSE(a.whole());
    }
    SECTION("a write is all of it by itself") {
        a.page(1, 10, "r1");
        a.write("w1");
        a.lose({"r1"});
        CHECK(a.whole());
        a.lose({"w1"});
        CHECK_FALSE(a.whole());
    }
    SECTION("no loss is one of a call without an id") {
        a.page(1, 10, "");
        a.lose({"", "r1"});
        CHECK(a.whole());
    }
}

TEST_CASE("outlive_once: what a refused write showed outlives its call by one loss",
          "[tools][state]") {
    SeenBy a;
    a.page(1, 4, "r1");
    a.page(1, 10, "w1");
    a.files.outlive_once("/x/a");
    a.lose({"r1"}); // of another call: not that loss
    SECTION("and by no second one, whatever it names") {
        a.lose({"r1", "w1"});
        CHECK(a.whole());
        a.lose({"r7"});
        CHECK_FALSE(a.whole());
    }
    SECTION("an edit of what is gone does not bring it back") {
        a.lose({"w1"});
        a.edit("e1");
        CHECK(a.whole());
        a.lose({"r7"});
        CHECK_FALSE(a.whole());
    }
    SECTION("a read, a write or an edit in between starts anew") {
        const auto next = GENERATE(0, 1, 2);
        next == 0 ? a.page(1, 10, "n1") : next == 1 ? a.write("n1") : a.edit("n1");
        a.lose({"n1"});
        CHECK_FALSE(a.whole());
    }
}

TEST_CASE("check_fresh: unread, changed on disk, then fresh", "[tools][state]") {
    lol::test::TempDir dir;
    const auto p = put(dir, "a.txt", "one\n");
    FileState fs;
    auto unread = fs.check_fresh(p);
    REQUIRE_FALSE(unread);
    CHECK(unread.error().find("read it first") != std::string::npos);
    fs.record(p, "one\n", FileOp::read);
    CHECK(fs.check_fresh(p));
    put(dir, "a.txt", "two\n");
    auto stale = fs.check_fresh(p);
    REQUIRE_FALSE(stale);
    CHECK(stale.error().find("changed on disk since you read it") != std::string::npos);
    fs.record(p, "two\n", FileOp::write);
    CHECK(fs.check_fresh(p));
}

TEST_CASE("file state is an LRU: past the bound the least recently recorded path goes",
          "[tools][state]") {
    FileState fs;
    for (std::size_t i = 0; i < FileState::kMaxEntries; ++i) {
        fs.record(std::filesystem::path("/x") / std::to_string(i), 1, std::nullopt, FileOp::read);
    }
    // /x/0 is used again, so /x/1 is now the oldest.
    fs.record("/x/0", 1, std::nullopt, FileOp::read);
    fs.record("/x/new", 1, std::nullopt, FileOp::read);
    CHECK(fs.size() == FileState::kMaxEntries);
    CHECK(fs.seen("/x/0"));
    CHECK_FALSE(fs.seen("/x/1"));
    CHECK(fs.seen("/x/new"));
    fs.forget("/x/new");
    CHECK_FALSE(fs.seen("/x/new"));
}

TEST_CASE("hash_bytes is XXH64 and streams to the same digest at any split", "[tools][state]") {
    CHECK(hash_bytes("") == 0xEF46DB3751D8E999ULL);
    CHECK(hash_bytes("abc") == 0x44BC2CF5AD770999ULL);
    std::string text;
    for (int i = 0; i < 300; ++i) {
        text += static_cast<char>('a' + (i * 7) % 26);
    }
    const auto whole = hash_bytes(text);
    for (std::size_t cut : {0UZ, 1UZ, 7UZ, 31UZ, 32UZ, 33UZ, 100UZ, 299UZ, 300UZ}) {
        Hasher h;
        h.update(std::string_view(text).substr(0, cut));
        h.update(std::string_view(text).substr(cut));
        CHECK(h.digest() == whole);
    }
    CHECK(hash_bytes(text.substr(1)) != whole);
}

namespace {

// The fake clock of these tests: every mtime is set by hand, far enough in the past that a stamp
// is never racy unless a test makes it so.
void set_mtime(const std::filesystem::path& p, std::int64_t seconds) {
    const std::array<timespec, 2> times{timespec{.tv_sec = seconds, .tv_nsec = 0},
                                        timespec{.tv_sec = seconds, .tv_nsec = 0}};
    REQUIRE(::utimensat(AT_FDCWD, p.c_str(), times.data(), 0) == 0);
}

// Until a change beside `p` has a later ctime than `p`, which no one can set: the kernel takes it
// from a clock that ticks every few milliseconds, so two changes in a row can share one.
void next_tick(const lol::test::TempDir& dir, const std::filesystem::path& p) {
    const auto was = lol::test::must(stamp_of(p)).ctime_ns;
    do {
        put(dir, "probe", "x");
    } while (lol::test::must(stamp_of(dir / "probe")).ctime_ns <= was);
}

constexpr std::int64_t kLongAgo = 1'700'000'000;

} // namespace

TEST_CASE("note_disk_changes: one reminder per changed path, said once", "[tools][state]") {
    lol::test::TempDir dir;
    AgentState agent;
    const auto a = put(dir, "a.txt", "one\n");
    const auto b = put(dir, "b.txt", "same\n");
    set_mtime(a, kLongAgo);
    set_mtime(b, kLongAgo);
    agent.files.record(a, "one\n", FileOp::read);
    agent.files.record(b, "same\n", FileOp::write);

    note_disk_changes(agent);
    CHECK(agent.reminders->empty());

    put(dir, "a.txt", "two\n");
    set_mtime(a, kLongAgo + 10);
    note_disk_changes(agent);
    const auto said = agent.reminders->drain();
    REQUIRE(said.size() == 1);
    CHECK(said[0].find(a.string() + " changed on disk since you read it") != std::string::npos);
    CHECK(said[0].find("the user, another agent or a command") != std::string::npos);

    note_disk_changes(agent); // the same change is not said twice
    CHECK(agent.reminders->empty());
    CHECK_FALSE(agent.files.check_fresh(a)); // and the edit guard still holds

    std::filesystem::remove(b);
    note_disk_changes(agent);
    const auto gone = agent.reminders->drain();
    REQUIRE(gone.size() == 1);
    CHECK(gone[0].find(b.string() + " was deleted since you wrote it") != std::string::npos);
}

TEST_CASE("note_disk_changes: a file changed, then deleted, gets both reminders",
          "[tools][state]") {
    lol::test::TempDir dir;
    AgentState agent;
    const auto a = put(dir, "a.txt", "one\n");
    set_mtime(a, kLongAgo);
    agent.files.record(a, "one\n", FileOp::read);
    put(dir, "a.txt", "two!\n");
    set_mtime(a, kLongAgo + 10);
    note_disk_changes(agent);
    REQUIRE(agent.reminders->drain().size() == 1);
    std::filesystem::remove(a);
    note_disk_changes(agent);
    const auto gone = agent.reminders->drain();
    REQUIRE(gone.size() == 1);
    CHECK(gone[0].find("was deleted since you read it") != std::string::npos);
    note_disk_changes(agent);
    CHECK(agent.reminders->empty());
}

TEST_CASE("note_disk_changes: stat first, the bytes are hashed only when the stamp moved",
          "[tools][state]") {
    lol::test::TempDir dir;
    AgentState agent;
    const auto a = put(dir, "a.txt", "one\n");
    set_mtime(a, kLongAgo);
    // Recorded with a hash the disk does not have, under the stamp the disk does have: stat says
    // nothing moved, so the bytes are never read and nothing is said.
    agent.files.record(a, hash_bytes("not what is on disk"), stamp_of(a), FileOp::read);
    note_disk_changes(agent);
    CHECK(agent.reminders->empty());
    // The stamp moves (here the mtime): now it is hashed, and the difference is said.
    set_mtime(a, kLongAgo + 1);
    note_disk_changes(agent);
    CHECK(agent.reminders->drain().size() == 1);
}

TEST_CASE("a rewrite that keeps the size and puts the mtime back still moves the stamp",
          "[tools][state]") {
    lol::test::TempDir dir;
    AgentState agent;
    const auto a = put(dir, "a.txt", "one\n");
    set_mtime(a, kLongAgo);
    agent.files.record(a, "one\n", FileOp::read);
    next_tick(dir, a);
    put(dir, "a.txt", "six\n"); // same size
    set_mtime(a, kLongAgo);     // the old mtime: only ctime tells
    note_disk_changes(agent);
    CHECK(agent.reminders->drain().size() == 1);
}

TEST_CASE("note_disk_changes: a stamp taken within the clock tick of its mtime is hashed anyway",
          "[tools][state]") {
    lol::test::TempDir dir;
    AgentState agent;
    const auto a = put(dir, "a.txt", "one\n");
    agent.files.record(a, "one\n", FileOp::read); // just written: racy
    put(dir, "a.txt", "two\n");                   // same size, maybe the same mtime tick
    note_disk_changes(agent);
    CHECK(agent.reminders->drain().size() == 1);
}

TEST_CASE("note_disk_changes: names the lol agent that wrote the file", "[tools][state]") {
    lol::test::TempDir dir;
    AgentState agent;
    const auto a = put(dir, "a.txt", "one\n");
    set_mtime(a, kLongAgo);
    agent.files.record(a, "one\n", FileOp::read);
    put(dir, "a.txt", "two!\n");
    note_writer(a, "reviewer-2", lol::test::must(stamp_of(a)));
    note_disk_changes(agent);
    const auto said = agent.reminders->drain();
    REQUIRE(said.size() == 1);
    CHECK(said[0].find("(by agent reviewer-2)") != std::string::npos);
    // A later write by someone else unnames it.
    put(dir, "a.txt", "three\n");
    set_mtime(a, kLongAgo + 5);
    CHECK_FALSE(writer_of(a, lol::test::must(stamp_of(a))));
}

TEST_CASE("note_disk_changes: files changed by one hand share one reminder", "[tools][state]") {
    // A formatter over 20 files put 20 reminders of 230 bytes into the next result, alike but for
    // the path.
    lol::test::TempDir dir;
    AgentState agent;
    for (int i = 0; i < 50; ++i) {
        const auto p = put(dir, std::format("f{:02}.txt", i), "a\n");
        set_mtime(p, kLongAgo);
        agent.files.record(p, "a\n", FileOp::read);
        put(dir, std::format("f{:02}.txt", i), "bb\n");
    }
    const auto theirs = dir / "f07.txt";
    note_writer(theirs, "reviewer-2", lol::test::must(stamp_of(theirs)));
    std::filesystem::remove(dir / "f08.txt");
    note_disk_changes(agent);
    auto said = agent.reminders->drain();
    REQUIRE(said.size() == 3);
    std::ranges::sort(said);
    CHECK(said[0].starts_with(theirs.string() + " changed on disk since you read it (by agent "
                                                "reviewer-2): "));
    CHECK(said[1].starts_with((dir / "f08.txt").string() + " was deleted since you read it"));
    CHECK(said[2].starts_with("48 files changed on disk since you read them (by the user, another "
                              "agent or a command): "));
    CHECK(said[2].ends_with("\n  … and 8 more"));
    CHECK(std::ranges::count(said[2], '\n') == 41);
}

TEST_CASE("reminders drain once and wake on push", "[tools][state]") {
    Reminders r;
    int wakes = 0;
    r.on_push([&] { ++wakes; });
    r.push("a");
    r.push("b");
    CHECK(wakes == 2);
    CHECK(r.drain_block() == "\n<lol-reminder>a</lol-reminder>\n<lol-reminder>b</lol-reminder>");
    CHECK(r.drain().empty());
}

TEST_CASE("reminders are safe to push from many threads", "[tools][state][concurrency]") {
    Reminders r;
    std::vector<std::jthread> threads;
    for (int t = 0; t < 4; ++t) {
        threads.emplace_back([&r] {
            for (int i = 0; i < 250; ++i) {
                r.push("x");
            }
        });
    }
    threads.clear();
    CHECK(r.drain().size() == 1000);
}

TEST_CASE("write_atomic keeps the mode and leaves no temp file behind", "[tools][fs]") {
    lol::test::TempDir dir;
    const auto p = put(dir, "run.sh", "old");
    REQUIRE(::chmod(p.c_str(), 0750) == 0);
    REQUIRE(write_atomic(p, "new"));
    CHECK(slurp(dir, "run.sh") == "new");
    struct stat st{};
    REQUIRE(::stat(p.c_str(), &st) == 0);
    CHECK((st.st_mode & 07777) == 0750);
    CHECK(std::distance(std::filesystem::directory_iterator(dir.path()), {}) == 1);
}

TEST_CASE("write_private is 0600, over a file that was open too", "[tools][fs]") {
    lol::test::TempDir dir;
    const auto p = put(dir, "old.txt", "old");
    REQUIRE(::chmod(p.c_str(), 0644) == 0);
    for (const auto& file : {p, dir / "new.txt"}) {
        std::optional<lol::test::ScopedUmask> mask(std::in_place, 0600); // no owner bits
        const auto wrote = write_private(file, "secret");
        mask.reset();
        REQUIRE(wrote);
        CHECK(slurp(dir, file.filename().string()) == "secret");
        struct stat st{};
        REQUIRE(::stat(file.c_str(), &st) == 0);
        CHECK((st.st_mode & 07777) == 0600);
    }
}

TEST_CASE("write_atomic refuses a hard-linked file and writes through a symlink", "[tools][fs]") {
    lol::test::TempDir dir;
    const auto target = put(dir, "real.txt", "a");
    std::filesystem::create_hard_link(target, dir / "hard.txt");
    const auto refused = write_atomic(dir / "hard.txt", "shared");
    REQUIRE_FALSE(refused);
    CHECK(refused.error().find("2 hard links") != std::string::npos);
    CHECK(slurp(dir, "real.txt") == "a");
    std::filesystem::remove(dir / "hard.txt");

    std::filesystem::create_symlink(target, dir / "link.txt");
    REQUIRE(write_atomic(dir / "link.txt", "via link"));
    CHECK(std::filesystem::is_symlink(dir / "link.txt"));
    CHECK(slurp(dir, "real.txt") == "via link");
}

TEST_CASE("resolve_dirs refuses `..` after a file, as the kernel does (ENOTDIR)", "[tools][fs]") {
    lol::test::TempDir dir;
    (void)put(dir, "file", "x");
    (void)put(dir, "victim", "keep");
    const auto refused = resolve_dirs(dir / "file" / ".." / "victim");
    REQUIRE_FALSE(refused);
    CHECK(refused.error().find("is not a directory") != std::string::npos);
    REQUIRE_FALSE(write_atomic(dir / "file" / ".." / "victim", "new"));
    CHECK(slurp(dir, "victim") == "keep");
}

TEST_CASE("resolve_dirs refuses `..` after a missing component and follows symlinks first",
          "[tools][fs]") {
    lol::test::TempDir dir;
    const auto refused = resolve_dirs(dir / "missing" / ".." / "x");
    REQUIRE_FALSE(refused);
    CHECK(refused.error().find("missing does not exist") != std::string::npos);
    std::filesystem::create_directories(dir / "real" / "sub");
    std::filesystem::create_directory_symlink(dir / "real" / "sub", dir / "alias");
    const auto real = std::filesystem::canonical(dir.path() / "real");
    CHECK(resolve_dirs(dir / "alias" / "..").value_or(std::filesystem::path()) == real);
    CHECK(resolve_dirs(dir / "new" / "deeper").value_or(std::filesystem::path()) ==
          std::filesystem::canonical(dir.path()) / "new" / "deeper");
}

TEST_CASE("write_atomic through a dangling symlink creates its target and keeps the link",
          "[tools][fs]") {
    lol::test::TempDir dir;
    std::filesystem::create_directories(dir / "sub");
    std::filesystem::create_symlink("sub/new.txt", dir / "link.txt");
    REQUIRE(write_atomic(dir / "link.txt", "made"));
    CHECK(std::filesystem::is_symlink(dir / "link.txt"));
    CHECK(slurp(dir, "sub/new.txt") == "made");

    std::filesystem::create_symlink("loop", dir / "loop");
    auto loop = write_atomic(dir / "loop", "x");
    REQUIRE_FALSE(loop);
    CHECK(loop.error().find("too many levels") != std::string::npos);
}

TEST_CASE("write_atomic fails with a named error in a missing directory", "[tools][fs]") {
    lol::test::TempDir dir;
    auto r = write_atomic(dir / "no" / "such" / "f.txt", "x");
    REQUIRE_FALSE(r);
    CHECK(r.error().find("create failed") != std::string::npos);
}

TEST_CASE("binary sniff follows git: NUL in the first 8 KiB", "[tools][fs]") {
    CHECK_FALSE(looks_binary("plain text"));
    CHECK(looks_binary(std::string("a\0b", 3)));
    std::string late(9000, 'a');
    late[8500] = '\0';
    CHECK_FALSE(looks_binary(late));
}

TEST_CASE("path locks serialise one path and are dropped when unused", "[tools][fs][concurrency]") {
    lol::test::TempDir dir;
    PathLocks locks;
    int inside = 0;
    int max_inside = 0;
    std::mutex m;
    {
        std::vector<std::jthread> threads;
        for (int t = 0; t < 4; ++t) {
            threads.emplace_back([&] {
                for (int i = 0; i < 50; ++i) {
                    auto g = locks.lock(dir / "same.txt");
                    {
                        const std::scoped_lock l(m);
                        max_inside = std::max(max_inside, ++inside);
                    }
                    std::this_thread::yield();
                    const std::scoped_lock l(m);
                    --inside;
                }
            });
        }
    }
    CHECK(max_inside == 1);
    CHECK(locks.size() == 0);
    auto a = locks.lock(dir / "a");
    auto b = locks.lock(dir / "b"); // different paths do not block each other
    CHECK(locks.size() == 2);
}

TEST_CASE("two hard links to one file share one lock", "[tools][fs][concurrency]") {
    lol::test::TempDir dir;
    const auto target = put(dir, "real.txt", "x");
    std::filesystem::create_hard_link(target, dir / "hard.txt");
    CHECK(lock_key(target) == lock_key(dir / "hard.txt"));
    CHECK(lock_key(target) != lock_key(dir / "other.txt"));
    PathLocks locks;
    std::atomic<bool> second{false};
    std::jthread other; // outlives the guard: joining while it is held would deadlock
    {
        auto g = locks.lock(target);
        CHECK(locks.size() == 2); // its name and its inode
        other = std::jthread([&] {
            auto h = locks.lock(dir / "hard.txt");
            second = true;
        });
        std::this_thread::sleep_for(std::chrono::milliseconds(100));
        CHECK_FALSE(second.load()); // the other link waits on the shared inode
    }
    other.join();
    CHECK(second.load());
}

TEST_CASE("a path lock outlives a rename that replaces the file's inode",
          "[tools][fs][concurrency]") {
    lol::test::TempDir dir;
    const auto p = put(dir, "f.txt", "old");
    PathLocks locks;
    std::atomic<bool> third{false};
    std::jthread other; // outlives the guard: joining while it is held would deadlock
    {
        auto first = locks.lock(p);
        // what an atomic write does: a new inode renamed over the name
        const auto tmp = put(dir, "f.txt.tmp", "new");
        std::filesystem::rename(tmp, p);
        other = std::jthread([&] {
            auto g = locks.lock(p); // the new inode, the same name
            third = true;
        });
        std::this_thread::sleep_for(std::chrono::milliseconds(100));
        CHECK_FALSE(third.load());
    }
    other.join();
    CHECK(third.load());
}

TEST_CASE("read_file stops at its cap instead of loading a file that grew", "[tools][fs]") {
    lol::test::TempDir dir;
    const auto p = put(dir, "big.log", std::string(100, 'x'));
    const auto over = read_file_upto(p, 10);
    REQUIRE(over.has_value());
    CHECK_FALSE(over->has_value());
    const auto named = read_file(p, 10);
    REQUIRE_FALSE(named.has_value());
    CHECK(named.error().find("over 10 bytes") != std::string::npos);
    CHECK(read_file(p, 100).value_or("") == std::string(100, 'x'));
}

TEST_CASE("write_target resolves a symlinked directory before `..`, as the kernel does",
          "[tools][fs]") {
    lol::test::TempDir dir;
    (void)put(dir, "real/file", "REAL");
    std::filesystem::create_directories(dir / "real" / "sub");
    (void)put(dir, "file", "OTHER"); // what a lexical `alias/..` would name
    std::filesystem::create_directory_symlink(dir / "real" / "sub", dir / "alias");
    std::filesystem::create_symlink("alias/../file", dir / "link");
    const auto real = std::filesystem::canonical(dir.path() / "real") / "file";
    CHECK(write_target(dir / "link").value_or(std::filesystem::path()) == real);
    REQUIRE(write_atomic(dir / "link", "new"));
    CHECK(slurp(dir, "real/file") == "new"); // the file a read through the link sees
    CHECK(slurp(dir, "file") == "OTHER");    // never the unrelated neighbour
    CHECK(std::filesystem::is_symlink(dir / "link"));
}

TEST_CASE("resolve expands only ~ and ~/, never a name that starts with ~", "[tools][state]") {
    const auto home = std::filesystem::path(lol::os::kTmp) / "lol-home";
    const lol::test::ScopedEnv env({{"HOME", home.c_str()}});
    lol::test::ToolHarness h;
    const auto ctx = h.ctx();
    CHECK(ctx.resolve("~notes") == h.dir.path() / "~notes");
    CHECK(ctx.resolve("~") == home);
    CHECK(ctx.resolve("~/a/b.txt") == home / "a/b.txt");
    CHECK(ctx.resolve("rel.txt") == h.dir.path() / "rel.txt");
}

TEST_CASE("resolve applies `..` after a symlinked directory the kernel's way", "[tools][state]") {
    lol::test::ToolHarness h;
    std::filesystem::create_directories(h.dir / "real" / "sub");
    std::filesystem::create_directory_symlink(h.dir / "real" / "sub", h.dir / "alias");
    const auto ctx = h.ctx();
    const auto real = std::filesystem::canonical(h.dir.path() / "real");
    CHECK(ctx.resolve("alias/../file") == real / "file"); // never the cwd's `file`
    std::filesystem::create_directories(h.dir / "sub");
    CHECK(ctx.resolve("sub/../x.txt") == std::filesystem::canonical(h.dir.path()) / "x.txt");
    // a `..` past a directory that is not there stays as given: the filesystem call then fails
    CHECK(ctx.resolve("gone/../x.txt") == h.dir.path() / "gone/../x.txt");
}
