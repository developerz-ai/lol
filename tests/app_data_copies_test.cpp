#include "lol/app/data_copies.hpp"

#include "support/temp_dir.hpp"

#include <SQLiteCpp/Database.h>
#include <SQLiteCpp/Transaction.h>
#include <boost/asio/bind_cancellation_slot.hpp>
#include <boost/asio/cancellation_signal.hpp>
#include <boost/asio/co_spawn.hpp>
#include <boost/asio/io_context.hpp>
#include <boost/asio/thread_pool.hpp>
#include <boost/asio/use_future.hpp>
#include <catch2/catch_test_macros.hpp>

#include <chrono>
#include <cstdint>
#include <filesystem>
#include <format>
#include <fstream>
#include <iterator>
#include <string>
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
