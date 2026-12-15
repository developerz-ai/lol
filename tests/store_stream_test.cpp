#include "lol/store/sessions.hpp"
#include "lol/store/stream.hpp"

#include "support/store_fakes.hpp"

#include <SQLiteCpp/Database.h>
#include <catch2/catch_test_macros.hpp>

#include <array>
#include <charconv>
#include <format>
#include <vector>

using namespace lol::store;
using lol::store::test::Child;
using lol::store::test::FakeClock;
using lol::store::test::TempDir;

namespace {

std::int64_t new_session(Db& db, TimePoint now) {
    return sessions::create(db, {.cwd = "/r", .repo_root = "/r"}, now).value().id;
}

} // namespace

TEST_CASE("stream: a finished message refuses more writes", "[store]") {
    const TempDir dir;
    const FakeClock clock;
    auto db = Db::open(dir.path() / "lol.db").value();
    auto msg =
        StreamingMessage::begin(db, new_session(db, clock.at()), "assistant", "m", clock.now())
            .value();
    REQUIRE(msg.finish(R"({"t":"done"})", {.in = 1, .out = 2, .cached = 0}));
    CHECK(msg.finish("{}", {}).error().code == Code::invalid);
    CHECK(msg.tick([] { return std::string("{}"); }).error().code == Code::invalid);
}

TEST_CASE("stream: begin on a missing session fails", "[store]") {
    const TempDir dir;
    const FakeClock clock;
    auto db = Db::open(dir.path() / "lol.db").value();
    CHECK(StreamingMessage::begin(db, 7, "assistant", "m", clock.now()).error().code ==
          Code::not_found);
}

TEST_CASE("stream: the row is checkpointed every 2 s and rendered only then", "[store]") {
    const TempDir dir;
    FakeClock clock;
    auto db = Db::open(dir.path() / "lol.db").value();
    const auto session = new_session(db, clock.at());
    auto msg = StreamingMessage::begin(db, session, "assistant", "m", clock.now()).value();

    int renders = 0;
    std::string text;
    auto render = [&] {
        ++renders;
        return std::format(R"({{"t":"{}"}})", text);
    };
    for (int i = 0; i < 39; ++i) { // 39 deltas, 50 ms apart: 1.95 s, no checkpoint yet
        text += 'x';
        clock.advance(std::chrono::milliseconds(50));
        CHECK(!msg.tick(render).value_or(true)); // no write, and no error
    }
    CHECK(renders == 0);
    CHECK(messages::list(db, session).value().at(0).content_json == "null");

    text += 'x';
    clock.advance(std::chrono::milliseconds(50));
    CHECK(msg.tick(render).value());
    CHECK(renders == 1);
    auto row = messages::list(db, session).value().at(0);
    CHECK(row.content_json == std::format(R"({{"t":"{}"}})", std::string(40, 'x')));
    CHECK_FALSE(row.complete);

    REQUIRE(msg.finish(R"({"t":"final"})", {.in = 3, .out = 4, .cached = 5}));
    row = messages::list(db, session).value().at(0);
    CHECK(row.complete);
    CHECK(row.content_json == R"({"t":"final"})");
}

// Done-when of the store slice: SIGKILL mid-stream in a child process, then the parent resumes
// the session from the DB and has lost at most 2 s of the partial message.
TEST_CASE("crash: kill -9 mid-stream loses at most 2 s, the session resumes",
          "[store][concurrency][slow]") {
    const TempDir dir;
    const auto path = dir.path() / "lol.db";
    std::int64_t session = 0;
    {
        auto db = Db::open(path).value();
        session = new_session(db, std::chrono::system_clock::now());
        REQUIRE(messages::append(db,
                                 session,
                                 {.role = "user", .content_json = R"({"t":"go"})"},
                                 std::chrono::system_clock::now()));
    }
    // The child streams one delta per 20 ms and reports "<count> <unix ms>" per delta on a pipe,
    // after the delta went through tick(), so the parent knows exactly what had been produced and
    // when, on the child's own clock (a loaded box slows the child, not the bound).
    std::array<int, 2> fds{};
    REQUIRE(::pipe(fds.data()) == 0);
    Child child([&] {
        ::close(fds[0]);
        auto db = Db::open(path);
        if (!db) {
            return 1;
        }
        auto msg = StreamingMessage::begin(*db, session, "assistant", "m", system_now());
        if (!msg) {
            return 2;
        }
        std::string text;
        for (int n = 1;; ++n) {
            text += std::format("{:06d} ", n);
            if (!msg->tick([&] { return text; })) {
                return 3;
            }
            const std::string report = std::format("{} {}\n", n, to_ms(system_now()()));
            if (::write(fds[1], report.data(), report.size()) < 0) {
                return 4;
            }
            ::usleep(20000);
        }
    });
    ::close(fds[1]);

    // Delta n was produced at times[n - 1] (child clock).
    std::vector<std::int64_t> times;
    std::string pending;
    auto read_reports = [&] {
        std::array<char, 512> buf{};
        const ssize_t n = ::read(fds[0], buf.data(), buf.size());
        if (n <= 0) {
            return false;
        }
        pending.append(buf.data(), static_cast<std::size_t>(n));
        for (auto end = pending.find('\n'); end != std::string::npos; end = pending.find('\n')) {
            const std::string_view line(pending.data(), end);
            std::int64_t at = 0;
            const auto space = line.find(' ');
            std::from_chars(line.data() + space + 1, line.data() + line.size(), at);
            times.push_back(at);
            pending.erase(0, end + 1);
        }
        return true;
    };
    // Stream for 3.1 s of the child's time: one checkpoint at 2 s, the next not due until 4 s.
    while (times.empty() || times.back() - times.front() < 3100) {
        REQUIRE(read_reports());
    }
    child.kill(SIGKILL);
    CHECK(child.wait() == 128 + SIGKILL);
    while (read_reports()) {
    }
    ::close(fds[0]);

    // Resume: the DB opens cleanly and the session has the user turn plus the partial reply.
    auto db = Db::open(path);
    REQUIRE(db);
    CHECK(db->raw().execAndGet("PRAGMA integrity_check").getString() == "ok");
    const auto rows = messages::list(*db, session).value();
    REQUIRE(rows.size() == 2);
    CHECK(rows[1].complete == false);
    const std::string& saved = rows[1].content_json;
    REQUIRE(saved != "null");
    const auto persisted = saved.size() / 7; // "NNNNNN " per delta
    REQUIRE(persisted >= 1);
    REQUIRE(persisted <= times.size());
    CHECK(saved.substr(saved.size() - 7, 6) == std::format("{:06d}", persisted));
    // What the crash lost: deltas produced after the last checkpoint, all within 2 s of it (the
    // report follows tick(), so allow the few ms between tick's clock read and the report's).
    const std::int64_t lost_ms = times.back() - times[persisted - 1];
    INFO("lost " << lost_ms << " ms of " << times.size() << " deltas");
    CHECK(lost_ms < 2000 + 100);
    CHECK(sessions::latest(*db, "/r").value().at(0).message_count == 2);
}
