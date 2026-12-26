#include "lol/app/data_copies.hpp"
#include "lol/store/process.hpp"
#include "lol/tools/fs.hpp"

#include "support/temp_dir.hpp"
#include "support/tools_fakes.hpp"
#include <fcntl.h>
#include <sys/file.h>
#include <sys/stat.h>
#include <unistd.h>

#include <SQLiteCpp/Database.h>
#include <SQLiteCpp/Transaction.h>
#include <boost/asio/bind_cancellation_slot.hpp>
#include <boost/asio/cancellation_signal.hpp>
#include <boost/asio/co_spawn.hpp>
#include <boost/asio/io_context.hpp>
#include <boost/asio/post.hpp>
#include <boost/asio/thread_pool.hpp>
#include <boost/asio/use_future.hpp>
#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdint>
#include <filesystem>
#include <format>
#include <fstream>
#include <future>
#include <iterator>
#include <semaphore>
#include <string>
#include <thread>
#include <utility>
#include <vector>

using namespace lol::app;
using namespace std::chrono_literals;
namespace asio = boost::asio;
namespace fs = std::filesystem;
using Names = std::vector<std::string>;

namespace {

SQLite::Database open(const fs::path& file) {
    return {file, SQLite::OPEN_READWRITE | SQLite::OPEN_CREATE};
}

// A database with three posts in it.
void make(const fs::path& file) {
    fs::create_directories(file.parent_path());
    auto db = open(file);
    db.exec("CREATE TABLE posts(title TEXT); INSERT INTO posts VALUES('a'),('b'),('c')");
}

int posts(const fs::path& file) {
    SQLite::Database db(file, SQLite::OPEN_READONLY);
    return db.execAndGet("SELECT count(*) FROM posts").getInt();
}

std::string bytes(const fs::path& file) {
    std::ifstream in(file, std::ios::binary);
    return {std::istreambuf_iterator<char>{in}, {}};
}

Names below(const fs::path& dir) {
    Names out;
    if (fs::exists(dir)) {
        for (const auto& e : fs::recursive_directory_iterator(dir)) {
            out.push_back(e.path().lexically_relative(dir).generic_string());
        }
    }
    return out;
}

struct Rig {
    lol::test::TempDir dir;
    fs::path root = dir.path() / "repo";
    fs::path kept = dir.path() / "home/.lol/data";
    fs::path file = root / "instance/app.sqlite";

    Rig() { make(file); }

    // A copy of `file` from `days` ago, by a lol that is gone.
    [[nodiscard]] std::vector<DataCopy> old_copy(int days) const {
        auto copies = copy_data(kept, root, {"instance/app.sqlite"});
        const auto dead = kept / std::format("20261223-100000-999999999-{}", days);
        fs::rename(copies.at(0).copy.parent_path().parent_path(), dead);
        copies[0].copy = dead / copies[0].path;
        std::ofstream(dead / ".lol") << 999999999;
        fs::last_write_time(dead, fs::file_time_type::clock::now() - days * 24h);
        return copies;
    }
};

} // namespace

TEST_CASE("data copies: what a run deleted, emptied or migrated is there as it was", "[app]") {
    Rig r;
    const auto copies = copy_data(r.kept, r.root, {"instance/app.sqlite"});
    SECTION("deleted, and made again") {
        fs::remove(r.file);
        open(r.file).exec("CREATE TABLE posts(title TEXT)");
    }
    SECTION("emptied") {
        std::ofstream(r.file, std::ios::trunc).flush();
    }
    SECTION("migrated, as it was asked to") {
        open(r.file).exec("ALTER TABLE posts ADD COLUMN tag TEXT; DELETE FROM posts");
    }
    const auto told = settle(r.kept, copies, {"instance/app.sqlite"}, true);
    REQUIRE(told.size() == 1);
    CHECK(told[0].path == "instance/app.sqlite");
    CHECK(told[0].why_not.empty());
    CHECK(posts(told[0].copy) == 3);
    CHECK((fs::status(r.kept).permissions() & fs::perms::all) == fs::perms::owner_all);
}

TEST_CASE("data copies: of what did not change nothing is kept, nor said", "[app]") {
    Rig r;
    const auto was = bytes(r.file);
    const auto copies = copy_data(r.kept, r.root, {"instance/app.sqlite"});
    CHECK_FALSE(below(r.kept).empty());
    CHECK(settle(r.kept, copies, {}, true).empty());
    CHECK(below(r.kept).empty());
    CHECK(bytes(r.file) == was);
    CHECK(below(r.root) == Names{"instance", "instance/app.sqlite"}); // no file beside it either
}

TEST_CASE("data copies: one that lies elsewhere by now is left alone", "[app]") {
    // `~/.lol` was moved between the run and its resume.
    Rig r;
    const auto copies = copy_data(r.kept, r.root, {"instance/app.sqlite"});
    const auto was = below(r.kept);
    const auto moved = r.root / "moved" / "data";
    keep_copies(moved, copies);
    CHECK(settle(moved, copies, {}, true).empty());
    CHECK(settle("data", copies, {}, true).empty()); // no way at all from one to the other
    CHECK_FALSE(fs::exists(r.root / "moved"));
    CHECK(below(r.kept) == was);
    CHECK(posts(copies[0].copy) == 3);
}

TEST_CASE("data copies: a program that has the database open loses nothing", "[app]") {
    Rig r;
    auto app = open(r.file);
    app.exec("PRAGMA journal_mode=WAL; PRAGMA wal_autocheckpoint=0; INSERT INTO posts VALUES('d')");
    REQUIRE(fs::file_size(r.file.string() + "-wal") > 0); // the fourth post is only there
    SQLite::Transaction half(app);
    app.exec("INSERT INTO posts VALUES('not committed')");
    const auto copies = copy_data(r.kept, r.root, {"instance/app.sqlite"});
    half.commit(); // it was not in lol's way
    const auto told = settle(r.kept, copies, {"instance/app.sqlite"}, true);
    REQUIRE(told.size() == 1);
    CHECK(posts(told[0].copy) == 4);
    CHECK(posts(r.file) == 5);
}

TEST_CASE("data copies: one that nobody could copy is told with the reason", "[app]") {
    Rig r;
    make(r.root / "small.db");
    SECTION("larger than the cap") {
        const auto size = fs::file_size(r.file);
        const auto copies = copy_data(r.kept,
                                      r.root,
                                      {"instance/app.sqlite"},
                                      {.file = size - 1, .all = 10 * size, .wait = 50ms});
        const auto told = settle(r.kept, copies, {"instance/app.sqlite"}, true);
        REQUIRE(told.size() == 1);
        CHECK(told[0].copy.empty());
        CHECK(told[0].why_not.contains("larger than"));
    }
    SECTION("more than the cap in all") {
        const auto copies =
            copy_data(r.kept,
                      r.root,
                      {"instance/app.sqlite", "small.db"},
                      {.file = 1 << 20, .all = fs::file_size(r.file), .wait = 50ms});
        const auto told = settle(r.kept, copies, {"instance/app.sqlite", "small.db"}, true);
        REQUIRE(told.size() == 2);
        CHECK(told[0].why_not.empty());
        CHECK(told[1].why_not.contains("in all"));
    }
    SECTION("the run would be left without room on the disk") {
        fs::create_directories(r.kept.parent_path());
        const auto copies =
            copy_data(r.kept, r.root, {"instance/app.sqlite"}, {.free = std::uintmax_t{1} << 60U});
        const auto told = settle(r.kept, copies, {"instance/app.sqlite"}, true);
        REQUIRE(told.size() == 1);
        CHECK(told[0].why_not == "the disk is nearly full");
    }
    SECTION("locked by a writer for longer than lol waits") {
        auto app = open(r.file);
        app.exec("BEGIN EXCLUSIVE");
        const auto copies = copy_data(r.kept, r.root, {"instance/app.sqlite"}, {.wait = 50ms});
        const auto told = settle(r.kept, copies, {"instance/app.sqlite"}, true);
        REQUIRE(told.size() == 1);
        CHECK(told[0].why_not.contains("lock"));
    }
    for (const auto& name : below(r.kept)) {
        CHECK_FALSE(name.ends_with(".part"));
    }
}

TEST_CASE("data copies: a lol killed in the middle leaves no half copy that passes for one",
          "[app]") {
    Rig r;
    fs::create_directories(r.kept / "20261223-100000-999999999-1/1/instance");
    const auto half = r.kept / "20261223-100000-999999999-1/1/instance/app.sqlite.part";
    std::ofstream(half) << "SQLite form";
    const auto copies = copy_data(r.kept, r.root, {"instance/app.sqlite"});
    const auto told = settle(r.kept, copies, {"instance/app.sqlite"}, true);
    REQUIRE(told.size() == 1);
    CHECK(posts(told[0].copy) == 3);
    prune_data_copies(r.kept, fs::file_time_type::clock::now() + 6 * 24h);
    CHECK(fs::exists(half));
    prune_data_copies(r.kept, fs::file_time_type::clock::now() + 8 * 24h);
    CHECK(below(r.kept).empty());
}

TEST_CASE("data copies: two runs in one repository keep a copy each", "[app]") {
    Rig r;
    const auto one = copy_data(r.kept, r.root, {"instance/app.sqlite"});
    open(r.file).exec("DELETE FROM posts WHERE title = 'a'");
    const auto two = copy_data(r.kept, r.root, {"instance/app.sqlite"});
    const auto first = settle(r.kept, one, {"instance/app.sqlite"}, true);
    CHECK(settle(r.kept, two, {}, true).empty()); // the other's is not in its way
    REQUIRE(first.size() == 1);
    CHECK(posts(first[0].copy) == 3);
}

TEST_CASE("data copies: a copy that is gone when its run ends is not told as one", "[app]") {
    Rig r;
    const auto copies = copy_data(r.kept, r.root, {"instance/app.sqlite"});
    fs::remove_all(r.kept);
    const auto told = settle(r.kept, copies, {"instance/app.sqlite"}, true);
    REQUIRE(told.size() == 1);
    CHECK(told[0].copy.empty());
    CHECK(told[0].why_not == "deleted, as lol keeps them for 7 days, 2 GB at most");
}

TEST_CASE("data copies: its days count from when its run was last at it", "[app]") {
    const Rig r;
    const auto copies = r.old_copy(8);
    const auto now = fs::file_time_type::clock::now();
    SECTION("the run ended, and its report names the copy") {
    }
    SECTION("the run went on in another lol, and ended there") {
        keep_copies(r.kept, copies);
    }
    CHECK(settle(r.kept, copies, {"instance/app.sqlite"}, true).size() == 1);
    prune_data_copies(r.kept, now);
    CHECK(fs::exists(copies[0].copy));
    prune_data_copies(r.kept, now + 8 * 24h);
    CHECK(below(r.kept).empty());
}

TEST_CASE("data copies: all of them together have a cap, and the oldest go first", "[app]") {
    const Rig r;
    const auto size = fs::file_size(r.file) + 32; // and whose it is
    const auto now = fs::file_time_type::clock::now();
    const auto oldest = r.old_copy(3);
    const auto older = r.old_copy(2);
    const auto under_way = copy_data(r.kept, r.root, {"instance/app.sqlite"});
    prune_data_copies(r.kept, now, 3 * size);
    CHECK(fs::exists(oldest[0].copy));
    prune_data_copies(r.kept, now, 2 * size);
    CHECK_FALSE(fs::exists(oldest[0].copy));
    CHECK(fs::exists(older[0].copy));
    prune_data_copies(r.kept, now, 0);
    CHECK_FALSE(fs::exists(older[0].copy));
    CHECK(fs::exists(under_way[0].copy)); // its run may need it yet
    (void)settle(r.kept, under_way, {"instance/app.sqlite"}, true);
    prune_data_copies(r.kept, now, 0);
    CHECK(below(r.kept).empty()); // over, though this lol still runs
}

TEST_CASE("data copies: a run that goes on in another lol is under way there", "[app]") {
    const Rig r;
    const auto now = fs::file_time_type::clock::now();
    const auto copies = r.old_copy(3);
    keep_copies(r.kept, copies); // `lol -c`
    prune_data_copies(r.kept, now, 0);
    REQUIRE(fs::exists(copies[0].copy)); // the only one there is
    CHECK(settle(r.kept, copies, {"instance/app.sqlite"}, false).size() == 1); // it stops again
    prune_data_copies(r.kept, now, 0);
    CHECK(fs::exists(copies[0].copy));
    CHECK(settle(r.kept, copies, {"instance/app.sqlite"}, true).size() == 1);
    prune_data_copies(r.kept, now, 0);
    CHECK(below(r.kept).empty());
}

TEST_CASE("data copies: what is not copied needs no room", "[app]") {
    const Rig r;
    const auto old = r.old_copy(1);
    const auto size = fs::file_size(r.file);
    const auto copies = copy_data(r.kept,
                                  r.root,
                                  {"instance/app.sqlite"},
                                  {.file = size - 1, .all = 10 * size, .kept = 2 * size});
    CHECK(copies.at(0).copy.empty());
    CHECK(fs::exists(old[0].copy)); // a report still names it
}

TEST_CASE("data copies: a new one makes room for itself first", "[app]") {
    const Rig r;
    const auto old = r.old_copy(1);
    const auto size = fs::file_size(r.file);
    const auto copies = copy_data(
        r.kept, r.root, {"instance/app.sqlite"}, {.all = size, .kept = size, .wait = 50ms});
    CHECK_FALSE(fs::exists(old[0].copy));
    CHECK(posts(copies.at(0).copy) == 3);
}

TEST_CASE("data copies: a run that may go on keeps every copy", "[app]") {
    Rig r;
    make(r.root / "small.db");
    const auto copies = copy_data(r.kept, r.root, {"instance/app.sqlite", "small.db"});
    CHECK(settle(r.kept, copies, {"small.db"}, false).size() == 1);
    CHECK(posts(copies[0].copy) == 3); // it may change that one yet
    CHECK(settle(r.kept, copies, {"small.db"}, true).size() == 1);
    CHECK_FALSE(fs::exists(copies[0].copy));
    CHECK(posts(copies[1].copy) == 3);
}

TEST_CASE("data copies: the report says where they are, and which there is not", "[app]") {
    CHECK(copies_text({}).empty());
    const DataCopy one{.path = "data/a.db", .copy = "/h/.lol/data/x-1/data/a.db"};
    const DataCopy two{.path = "b.db", .copy = "/h/.lol/data/x-1/b.db"};
    const DataCopy none{.path = "big.db", .copy = {}, .why_not = "larger than 100 MB"};
    CHECK(copies_text({one}) == "\n  As it was before: /h/.lol/data/x-1/data/a.db");
    CHECK(copies_text({one, two, none}) == "\n  As they were before: /h/.lol/data/x-1/"
                                           "\n  No copy of big.db: larger than 100 MB.");
}

TEST_CASE("data copies: an Esc while lol copies stops the run, and leaves no copy",
          "[app][concurrency]") {
    Rig r;
    make(r.root / "small.db");
    auto app = open(r.file);
    app.exec("BEGIN EXCLUSIVE"); // the copy waits for it, so the Esc comes in the middle
    asio::io_context io;
    asio::thread_pool pool{1};
    asio::cancellation_signal esc;
    auto copies = asio::co_spawn(io,
                                 data_before(pool.get_executor(), r.kept, r.root),
                                 asio::bind_cancellation_slot(esc.slot(), asio::use_future));
    io.run_for(50ms);
    esc.emit(asio::cancellation_type::terminal);
    io.run();
    CHECK_THROWS_AS(copies.get(), boost::system::system_error); // else the run would go on
    CHECK(below(r.kept).empty());
}

TEST_CASE("data copies: whose they are is noted before the first of them is made", "[app]") {
    // Before, a lol that made room while a large first copy was under way took it for one of a
    // run that is over.
    Rig r;
    auto app = open(r.file);
    app.exec("BEGIN EXCLUSIVE"); // the copy waits
    std::jthread copying(
        [&r] { (void)copy_data(r.kept, r.root, {"instance/app.sqlite"}, {.wait = 60s}); });
    const auto noted = [&r] {
        const auto files = below(r.kept);
        return std::ranges::any_of(files, [](const auto& f) { return f.ends_with("/.lol"); });
    };
    const bool before_the_copy = lol::test::poll_until(noted);
    prune_data_copies(r.kept, fs::file_time_type::clock::now(), 0);
    CHECK(before_the_copy);
    CHECK(noted());
    app.exec("COMMIT");
}

TEST_CASE("data copies: a lol that makes room takes none that another one makes just then",
          "[app][concurrency]") {
    // Before, it listed the new directory while nothing in it said whose it is, and deleted it when
    // the copy was made.
    const Rig r;
    const std::jthread other([&r](const std::stop_token& stop) {
        while (!stop.stop_requested()) {
            prune_data_copies(r.kept, fs::file_time_type::clock::now(), 0);
        }
    });
    int gone = 0;
    for (int run = 0; run < 100; ++run) {
        const auto copies = copy_data(r.kept, r.root, {"instance/app.sqlite"});
        gone += fs::exists(copies.at(0).copy) ? 0 : 1;
        (void)settle(r.kept, copies, {}, true);
    }
    CHECK(gone == 0);
}

TEST_CASE("data copies: what a lol killed while it made room left goes before anybody's copy",
          "[app]") {
    // Before, it counted towards the cap for seven days, and good copies went in its place.
    const Rig r;
    const auto now = fs::file_time_type::clock::now();
    const auto size = fs::file_size(r.file) + 32; // and whose it is
    const auto good = r.old_copy(3);
    const auto run = r.old_copy(2)[0].copy.parent_path().parent_path();
    const auto left = r.kept / (".gone-" + run.filename().string());
    fs::rename(run, left);
    SECTION("they are over the cap") {
        prune_data_copies(r.kept, now, size);
    }
    SECTION("there is room for all") {
        prune_data_copies(r.kept, now, 9 * size);
    }
    CHECK_FALSE(fs::exists(left));
    CHECK(fs::exists(good[0].copy));
}

TEST_CASE("data copies: one that an earlier build is making is not taken for a remnant", "[app]") {
    const Rig r;
    const auto now = fs::file_time_type::clock::now();
    const auto making = r.kept / ".20261226-100000-999999999-9"; // it says whose it is in a moment
    const auto living = r.kept / ".20261226-100000-999999999-8";
    fs::create_directories(making);
    fs::create_directories(living);
    const auto self = lol::store::self();
    std::ofstream(living / ".lol") << self.pid << ' ' << self.start << '\n';
    prune_data_copies(r.kept, now, 0);
    CHECK(fs::exists(making));
    prune_data_copies(r.kept, now + 10min, 0);
    CHECK_FALSE(fs::exists(making)); // that build was killed
    CHECK(fs::exists(living));
}

#ifdef __linux__ // only its /proc tells that somebody waits for a lock

namespace {

// Another lol that holds the lock of the copies, until reset.
lol::tools::UniqueFd locked(const fs::path& under) {
    lol::tools::UniqueFd fd(::open(under.c_str(), O_RDONLY | O_DIRECTORY | O_CLOEXEC));
    REQUIRE(::flock(fd.get(), LOCK_EX) == 0);
    return fd;
}

// Does anybody wait for it?
bool awaited(const fs::path& under) {
    struct stat dir{};
    REQUIRE(::stat(under.c_str(), &dir) == 0);
    const auto inode = std::format(":{} ", dir.st_ino);
    std::ifstream locks("/proc/locks");
    for (std::string line; std::getline(locks, line);) {
        if (line.contains("-> FLOCK") && line.contains(inode)) {
            return true;
        }
    }
    return false;
}

} // namespace

TEST_CASE("data copies: a run that goes on and a lol that makes room take turns",
          "[app][concurrency]") {
    // Before, one took a directory for ended while the other one claimed it.
    const Rig r;
    const auto copies = r.old_copy(3);
    const auto run = copies[0].copy.parent_path().parent_path();
    const auto owner = [&run] {
        int pid = 0;
        std::ifstream(run / ".lol") >> pid;
        return pid;
    };
    auto other = locked(r.kept);
    SECTION("room is made when the other one is through") {
        std::jthread prunes(
            [&r] { prune_data_copies(r.kept, fs::file_time_type::clock::now(), 0); });
        CHECK(lol::test::poll_until([&r] { return awaited(r.kept); }));
        CHECK(fs::exists(copies[0].copy));
        const auto self = lol::store::self();
        std::ofstream(run / ".lol") << self.pid << ' ' << self.start << '\n'; // it goes on
        other.reset();
        prunes.join();
        CHECK(fs::exists(copies[0].copy));
    }
    SECTION("also when the other one went on and ended, which left no owner") {
        const auto now = fs::file_time_type::clock::now();
        fs::last_write_time(run, now - std::chrono::days{30});
        std::jthread prunes([&] { prune_data_copies(r.kept, now); });
        CHECK(lol::test::poll_until([&r] { return awaited(r.kept); }));
        fs::remove(run / ".lol");
        fs::last_write_time(run, now);
        other.reset();
        prunes.join();
        CHECK(fs::exists(copies[0].copy));
    }
    SECTION("a run goes on when the other one is through") {
        std::jthread claims([&] { keep_copies(r.kept, copies); });
        CHECK(lol::test::poll_until([&r] { return awaited(r.kept); }));
        CHECK(owner() == 999999999);
        other.reset();
        claims.join();
        CHECK(owner() == ::getpid());
    }
}

TEST_CASE("data copies: nobody waits while a lol looks through them or deletes",
          "[app][concurrency]") {
    const Rig r;
    const auto good = r.old_copy(3);
    const auto left = r.kept / ".gone-20261226-100000-999999999-9";
    fs::create_directories(left / "instance");
    auto other = locked(r.kept);
    std::atomic<bool> through = false;
    std::jthread prunes([&] {
        prune_data_copies(r.kept, fs::file_time_type::clock::now());
        through = true;
    });
    CHECK(lol::test::poll_until([&] { return through || awaited(r.kept); }));
    CHECK(through);
    other.reset();
    prunes.join();
    CHECK_FALSE(fs::exists(left));
    CHECK(fs::exists(good[0].copy));
}

#endif

TEST_CASE("data copies: a process that has the pid of a lol that is gone keeps nothing", "[app]") {
    const Rig r;
    const auto now = fs::file_time_type::clock::now();
    const auto old = r.old_copy(3);
    const auto run = old[0].copy.parent_path().parent_path();
    // This test runs, and started at another time than the lol that wrote this.
    std::ofstream(run / ".lol") << ::getpid() << " 1\n";
    prune_data_copies(r.kept, now, 0);
    CHECK(below(r.kept).empty());
    // As a lol before v1.11 left it, the pid alone: nobody can tell, so it stays.
    const auto older = r.old_copy(2);
    std::ofstream(older[0].copy.parent_path().parent_path() / ".lol") << ::getpid();
    prune_data_copies(r.kept, now, 0);
    CHECK(fs::exists(older[0].copy));
}

TEST_CASE("data copies: a place that cannot be made is told, and nothing is left there", "[app]") {
    const Rig r;
    fs::create_directories(r.kept.parent_path());
    std::ofstream(r.kept) << "a file";
    const auto copies = copy_data(r.kept, r.root, {"instance/app.sqlite"});
    CHECK(copies.at(0).copy.empty());
    CHECK_FALSE(copies.at(0).why_not.empty());
    CHECK(bytes(r.kept) == "a file");
}

TEST_CASE("data copies: what changed is read on the pool, and whoever asks waits for it",
          "[app][concurrency]") {
    const Rig r;
    make(r.root / "small.db");
    const auto before = data_files(r.root);
    const auto copies = copy_data(r.kept, r.root, {"instance/app.sqlite", "small.db"});
    fs::remove(r.file); // put back: only its bytes say that it is as it was
    fs::copy_file(copies[0].copy, r.file);
    open(r.root / "small.db").exec("DELETE FROM posts");
    std::binary_semaphore busy{0};
    asio::io_context io;
    asio::thread_pool pool{1};
    asio::post(pool, [&busy] { busy.acquire(); });
    auto changed = asio::co_spawn(
        io, data_changed_since(pool.get_executor(), before, copies, r.root), asio::use_future);
    auto rows = asio::co_spawn(
        io, data_rows_since(pool.get_executor(), before, copies, r.root), asio::use_future);
    io.run_for(20ms);
    CHECK(changed.wait_for(0s) == std::future_status::timeout); // the pool has no thread for it yet
    busy.release();
    io.restart();
    io.run();
    CHECK(changed.get() == std::vector<DataChange>{{"small.db", "changed"}});
    CHECK(rows.get() == std::format("small.db: changed; as it was: {}\n", copies[1].copy.string()));
    auto nobody_looked = asio::co_spawn(
        io, data_rows_since(pool.get_executor(), {}, copies, r.root), asio::use_future);
    io.restart();
    io.run();
    CHECK(nobody_looked.get().empty());
}

TEST_CASE("data copies: an Esc while lol compares ends that, and says nothing of the files",
          "[app][concurrency]") {
    // Large enough to be in the middle, and holes, so that it takes no room.
    const Rig r;
    const auto large = r.root / "large.db";
    const auto copy = r.dir.path() / "large.db";
    make(large);
    fs::copy_file(large, copy);
    auto before = data_files(r.root);
    for (const auto& file : {large, copy}) {
        fs::resize_file(file, std::uintmax_t{8} << 30U);
    }
    asio::io_context io;
    asio::thread_pool pool{1};
    asio::cancellation_signal esc;
    // All that the read uses is handed over, and none of it may go before the read has ended.
    std::vector<DataCopy> copies{{.path = "large.db", .copy = copy}};
    auto changed = asio::co_spawn(
        io,
        data_changed_since(pool.get_executor(), std::move(before), std::move(copies), r.root),
        asio::bind_cancellation_slot(esc.slot(), asio::use_future));
    io.run_for(20ms);
    esc.emit(asio::cancellation_type::terminal);
    io.restart();
    io.run();
    CHECK_THROWS_AS(changed.get(), boost::system::system_error); // else it would say `changed`
}
