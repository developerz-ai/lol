#include "lol/store/kv.hpp"
#include "lol/store/sessions.hpp"
#include "lol/store/writer.hpp"

#include "support/store_fakes.hpp"

#include <SQLiteCpp/Database.h>
#include <catch2/catch_test_macros.hpp>

#include <format>
#include <thread>

using namespace lol::store;
using lol::store::test::Child;
using lol::store::test::TempDir;

TEST_CASE("writer: a failing job rolls back alone and its error reaches flush", "[store]") {
    const TempDir dir;
    auto writer = Writer::open(dir.path() / "lol.db").value();
    writer->post([](Db& db) { return kv::set(db, "before", "1"); });
    writer->post([](Db& db) -> Result<void> {
        if (auto set = kv::set(db, "half", "1"); !set) {
            return set;
        }
        return fail(Code::io, "boom");
    });
    writer->post([](Db& db) { return kv::set(db, "after", "1"); });
    auto flushed = writer->flush();
    REQUIRE_FALSE(flushed);
    CHECK(flushed.error().message == "boom");
    CHECK(writer->flush()); // the error is reported once

    auto db = Db::open(dir.path() / "lol.db").value();
    CHECK(kv::get(db, "before").value() == "1");
    CHECK(kv::get(db, "after").value() == "1");
    CHECK_FALSE(kv::get(db, "half").value());
}

TEST_CASE("writer: an unopenable path is an error, not a thread", "[store]") {
    const TempDir dir;
    lol::store::test::write_file(dir.path() / "f", "x");
    CHECK_FALSE(Writer::open(dir.path() / "f" / "lol.db"));
}

TEST_CASE("writer: jobs posted together commit in one transaction", "[store]") {
    const TempDir dir;
    // A window long enough that all 100 posts land in the first batch; flush ends it early.
    auto writer = Writer::open(dir.path() / "lol.db", std::chrono::seconds(10)).value();
    for (int i = 0; i < 100; ++i) {
        writer->post([i](Db& db) { return kv::set(db, std::format("k{}", i), "v"); });
    }
    REQUIRE(writer->flush());
    CHECK(writer->batches() == 1);
}

TEST_CASE("writer: the destructor commits what was posted", "[store]") {
    const TempDir dir;
    {
        auto writer = Writer::open(dir.path() / "lol.db", std::chrono::seconds(10)).value();
        writer->post([](Db& db) { return kv::set(db, "last", "words"); });
    }
    auto db = Db::open(dir.path() / "lol.db").value();
    CHECK(kv::get(db, "last").value() == "words");
}

TEST_CASE("writer: many threads posting at once lose nothing", "[store][concurrency]") {
    const TempDir dir;
    auto writer = Writer::open(dir.path() / "lol.db", std::chrono::milliseconds(5)).value();
    const auto session =
        std::make_shared<std::int64_t>(0); // created through the writer like everything else
    writer->post([session](Db& db) -> Result<void> {
        auto created = sessions::create(db, {.cwd = "/r", .repo_root = "/r"}, system_now()());
        if (!created) {
            return std::unexpected(created.error());
        }
        *session = created->id;
        return {};
    });
    REQUIRE(writer->flush());
    constexpr int kThreads = 6;
    constexpr int kEach = 200;
    {
        std::vector<std::jthread> threads;
        threads.reserve(kThreads);
        for (int t = 0; t < kThreads; ++t) {
            threads.emplace_back([&writer, session, t] {
                for (int i = 0; i < kEach; ++i) {
                    writer->post([session, t, i](Db& db) -> Result<void> {
                        auto id = messages::append(
                            db,
                            *session,
                            {.role = "assistant", .content_json = std::format("[{},{}]", t, i)},
                            system_now()());
                        if (!id) {
                            return std::unexpected(id.error());
                        }
                        return {};
                    });
                }
            });
        }
    }
    REQUIRE(writer->flush());
    CHECK(writer->batches() < kThreads * kEach);
    auto db = Db::open(dir.path() / "lol.db").value();
    CHECK(sessions::get(db, *session).value().message_count == kThreads * kEach);
    CHECK(db.raw().execAndGet("SELECT COUNT(DISTINCT seq) FROM messages").getInt() ==
          kThreads * kEach);
}

TEST_CASE("two processes writing the same DB at once: no lost rows, no busy errors",
          "[store][concurrency][slow]") {
    const TempDir dir;
    const auto path = dir.path() / "lol.db";
    std::int64_t session = 0;
    {
        auto db = Db::open(path).value();
        session = sessions::create(db, {.cwd = "/r", .repo_root = "/r"}, system_now()()).value().id;
    }
    constexpr int kEach = 300;
    auto writer = [&](int who) {
        return [&path, session, who] {
            auto db = Db::open(path);
            if (!db) {
                return 1;
            }
            for (int i = 0; i < kEach; ++i) {
                auto m = messages::append(
                    *db,
                    session,
                    {.role = "assistant", .content_json = std::format("[{},{}]", who, i)},
                    system_now()());
                if (!m) {
                    return 2;
                }
                auto u = usage::record(*db,
                                       {.session_id = session,
                                        .profile = "p",
                                        .provider = "x",
                                        .model = "m",
                                        .tokens = {.in = 1, .out = 1, .cached = 0},
                                        .cost_usd = 0.001},
                                       system_now()());
                if (!u) {
                    return 3;
                }
            }
            return 0;
        };
    };
    Child a(writer(1));
    Child b(writer(2));
    CHECK(a.wait() == 0);
    CHECK(b.wait() == 0);

    auto db = Db::open(path).value();
    const Session s = sessions::get(db, session).value();
    CHECK(s.message_count == 2 * kEach);
    CHECK(s.tokens.in == 2 * kEach);
    CHECK(db.raw().execAndGet("SELECT COUNT(*) FROM messages").getInt() == 2 * kEach);
    CHECK(db.raw().execAndGet("SELECT MAX(seq) FROM messages").getInt() == 2 * kEach);
    CHECK(db.raw().execAndGet("PRAGMA integrity_check").getString() == "ok");
}
