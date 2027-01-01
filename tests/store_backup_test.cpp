#include "lol/store/backup.hpp"

#include "support/process_state.hpp"
#include "support/temp_dir.hpp"
#include <sys/resource.h>

#include <SQLiteCpp/Database.h>
#include <catch2/catch_test_macros.hpp>

#include <atomic>
#include <chrono>
#include <csignal>
#include <filesystem>
#include <set>
#include <string>
#include <thread>

using lol::store::back_up;
using namespace std::chrono_literals;
namespace fs = std::filesystem;

namespace {

SQLite::Database open(const fs::path& file) {
    return {file, SQLite::OPEN_READWRITE | SQLite::OPEN_CREATE, 5000};
}

std::set<std::string> names_in(const fs::path& dir) {
    std::set<std::string> out;
    for (const auto& e : fs::directory_iterator(dir)) {
        out.insert(e.path().filename().string());
    }
    return out;
}

} // namespace

TEST_CASE("backup: a database left with its -wal is copied, and nothing is made beside it",
          "[store]") {
    const lol::test::TempDir dir;
    const auto left = dir.path() / "left";
    fs::create_directories(left);
    {
        auto app = open(dir.path() / "a.db");
        app.exec("PRAGMA journal_mode=WAL; CREATE TABLE t(v); INSERT INTO t VALUES(1),(2)");
        for (const auto* const part : {"a.db", "a.db-wal"}) { // as a crash or a restore leaves it
            fs::copy_file(dir.path() / part, left / part);
        }
    }
    const auto copied = back_up(left / "a.db", dir.path() / "copy.db", 50ms);
    INFO((copied ? "" : copied.error().message));
    REQUIRE(copied.has_value());
    CHECK(names_in(left) == std::set<std::string>{"a.db", "a.db-wal"});
    CHECK(names_in(dir.path()) == std::set<std::string>{"a.db", "copy.db", "left"});
    CHECK(open(dir.path() / "copy.db").execAndGet("SELECT count(*) FROM t").getInt() == 2);
}

// The copy there was is the only one: what a full disk cut short must not take its place.
TEST_CASE("backup: on a full disk it says so, and the copy there was stays", "[store]") {
    const lol::test::TempDir dir;
    const auto file = dir.path() / "a.db";
    const auto copy = dir.path() / "copy.db";
    const auto make = [&file](const char* mode) {
        open(file).exec(std::string("PRAGMA journal_mode=") + mode +
                        "; CREATE TABLE t(v); INSERT INTO t VALUES(1)");
    };
    const auto grow = [&file] { open(file).exec("INSERT INTO t VALUES(zeroblob(900000))"); };
    for (const auto* const mode : {"DELETE", "WAL"}) { // read through SQLite, and as plain files
        INFO(mode);
        fs::remove(file);
        make(mode);
        REQUIRE(back_up(file, copy, 50ms).has_value());
        grow();
        const auto names = names_in(dir.path());
        {
            const lol::test::ScopedSignal quiet(SIGXFSZ, SIG_IGN);
            const lol::test::ScopedRlimit full(RLIMIT_FSIZE, 64UZ * 1024);
            REQUIRE((quiet.ok() && full.ok()));
            CHECK_FALSE(back_up(file, copy, 50ms).has_value());
        }
        CHECK(names_in(dir.path()) == names);
        CHECK(open(copy).execAndGet("SELECT count(*) FROM t").getInt() == 1);
        CHECK(back_up(file, copy, 50ms).has_value());
        CHECK(open(copy).execAndGet("SELECT count(*) FROM t").getInt() == 2);
    }
}

TEST_CASE("backup: a program that begins to write in the middle tears no copy",
          "[store][concurrency]") {
    const lol::test::TempDir dir;
    const auto file = dir.path() / "a.db";
    // A commit gives the first and the last row the next number: two numbers are two commits.
    open(file).exec("PRAGMA journal_mode=WAL; CREATE TABLE t(v, fill);"
                    "WITH RECURSIVE n(i) AS (SELECT 1 UNION ALL SELECT i + 1 FROM n WHERE i < 2000)"
                    "INSERT INTO t SELECT 0, zeroblob(12000) FROM n");
    // It writes a few times for each copy, then waits for the next one: however slow the machine,
    // a copy that met a write finds the file alone in the end.
    constexpr int kOver = -1;
    std::atomic<int> copies = 0;
    const std::jthread program([&file, &copies] {
        for (int seen = 0;;) {
            copies.wait(seen);
            seen = copies;
            if (seen == kOver) {
                return;
            }
            for (int n = 0; n < 3; ++n) {
                open(file).exec(
                    "PRAGMA synchronous=OFF; UPDATE t SET v = v + 1 WHERE rowid IN (1, 2000)");
                std::this_thread::sleep_for(3ms); // closed: the file lies there alone
            }
        }
    });

    struct Ends { // the program, also when a check below throws
        std::atomic<int>& copies;

        ~Ends() {
            copies = kOver;
            copies.notify_one();
        }
    } const ends{copies};

    for (int i = 0; i < 25; ++i) {
        copies = i + 1;
        copies.notify_one();
        const auto to = dir.path() / ("copy" + std::to_string(i));
        const auto copied = back_up(file, to, 10s);
        INFO((copied ? "" : copied.error().message));
        REQUIRE(copied.has_value());
        auto copy = open(to);
        CHECK(copy.execAndGet("PRAGMA integrity_check").getString() == "ok");
        CHECK(
            copy.execAndGet("SELECT count(DISTINCT v) FROM t WHERE rowid IN (1, 2000)").getInt() ==
            1);
    }
}
