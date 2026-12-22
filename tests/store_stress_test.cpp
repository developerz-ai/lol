// Many lols on one lol.db, killed with -9 at random (docs/idea/07-storage.md: SQLite stays). Every
// message a writer saw committed must be there afterwards, in order, and the file must be whole.
#include "lol/store/db.hpp"
#include "lol/store/sessions.hpp"

#include "support/store_fakes.hpp"
#include <sys/wait.h>
#include <unistd.h>

#include <SQLiteCpp/Database.h>
#include <catch2/catch_test_macros.hpp>

#include <array>
#include <cerrno>
#include <chrono>
#include <csignal>
#include <cstdint>
#include <format>
#include <map>
#include <memory>
#include <random>
#include <vector>

using namespace lol::store;
using lol::store::test::Child;
using lol::store::test::TempDir;

namespace {

// How long a writer waits for the lock before it asks again. SQLite sleeps up to 100 ms between two
// looks inside one long wait, so the next victim got its turn only after thousands of commits of
// the others; with a short wait it is killed as often, under the same ten writers, but sooner.
constexpr std::chrono::milliseconds kBusyWait{10};
// How often it asks again before it gives up: over 100 s.
constexpr int kBusyTries = 10'000;

// What a writer reports after each commit: its session and the seq it got.
struct Saved {
    std::int64_t session = 0;
    std::int64_t seq = 0;
};

// One lol: a session of its own, then messages as fast as SQLite takes them. A commit is reported
// on the pipe only after it returned, so a report is a promise the row is on disk.
class Writer {
public:
    Writer(const std::filesystem::path& db_path, int index) : fds_(make_pipe()) {
        child_ = std::make_unique<Child>([&db_path, index, out = fds_[1], in = fds_[0]] {
            ::close(in);
            auto db = Db::open(db_path);
            if (!db) {
                return 2;
            }
            db->raw().setBusyTimeout(static_cast<int>(kBusyWait.count()));
            // Busy past the timeout is the load, not a loss: ask again, as for a message below.
            const auto create = [&] {
                return sessions::create(
                    *db,
                    {.cwd = std::format("/w/{}", index), .repo_root = std::format("/w/{}", index)},
                    std::chrono::system_clock::now());
            };
            auto made = create();
            for (int busy = 0; !made && made.error().code == Code::busy && busy < kBusyTries;
                 ++busy) {
                made.~expected();
                std::construct_at(&made, create());
            }
            if (!made) {
                return 3;
            }
            // The session is this writer's alone: message i, once committed, has seq i + 1.
            for (std::int64_t i = 0;; ++i) {
                for (int busy = 0;; ++busy) {
                    auto id = messages::append(
                        *db,
                        made->id,
                        {.role = "user", .content_json = std::format(R"({{"i":{}}})", i)},
                        std::chrono::system_clock::now());
                    if (id) {
                        break;
                    }
                    // Busy past the timeout: the same message again, nothing was promised.
                    if (id.error().code != Code::busy || busy == kBusyTries) {
                        return 5;
                    }
                }
                const Saved saved{.session = made->id, .seq = i + 1};
                if (::write(out, &saved, sizeof saved) != sizeof saved) {
                    return 4;
                }
            }
        });
        ::close(fds_[1]);
    }

    Writer(const Writer&) = delete;
    Writer& operator=(const Writer&) = delete;
    Writer(Writer&&) = delete;
    Writer& operator=(Writer&&) = delete;

    ~Writer() {
        child_.reset();
        ::close(fds_[0]);
    }

    // Blocks for the next report; false once the writer is dead and its pipe drained.
    bool next(Saved& saved) const {
        for (;;) {
            const auto n = ::read(fds_[0], &saved, sizeof saved);
            if (n == static_cast<ssize_t>(sizeof saved)) {
                return true;
            }
            if (n < 0 && errno == EINTR) {
                continue;
            }
            return false;
        }
    }

    [[nodiscard]] pid_t pid() const { return child_->pid(); }

    // Its exit code, or 128 + the signal that ended it.
    int wait() { return child_->wait(); }

private:
    static std::array<int, 2> make_pipe() {
        std::array<int, 2> fds{};
        REQUIRE(::pipe(fds.data()) == 0);
        return fds;
    }

    std::array<int, 2> fds_;
    std::unique_ptr<Child> child_;
};

} // namespace

TEST_CASE("stress: 10 writers on one lol.db, 40 killed with -9: nothing reported is lost",
          "[store][slow][concurrency]") {
    const TempDir dir;
    const auto path = dir.path() / "lol.db";
    REQUIRE(Db::open(path));

    constexpr int kWriters = 10;
    constexpr int kKills = 40;
    std::mt19937 rng{20261220};
    std::map<std::int64_t, std::int64_t> promised; // session → highest seq reported
    const auto note = [&promised](const Saved& s) {
        auto& top = promised[s.session];
        CHECK(s.seq > top); // a writer's own messages only grow
        top = std::max(top, s.seq);
    };

    std::vector<std::unique_ptr<Writer>> writers;
    for (int i = 0; i < kWriters; ++i) {
        writers.push_back(std::make_unique<Writer>(path, i));
    }
    for (int kill = 0; kill < kKills; ++kill) {
        auto& victim = writers[std::uniform_int_distribution<std::size_t>{0, kWriters - 1}(rng)];
        // Let it commit a few, then kill it wherever it is: mid-statement, mid-commit, mid-report.
        const int before = std::uniform_int_distribution<int>{1, 25}(rng);
        Saved saved;
        for (int n = 0; n < before; ++n) {
            // One that stopped by itself (lol.db would not open, a write failed) fails the test:
            // only a kill may end a writer.
            if (!victim->next(saved)) {
                // 2: would not open, 3: no session, 4: the pipe, 5: busy or another error.
                FAIL("a writer stopped by itself, exit " << victim->wait());
            }
            note(saved);
        }
        ::kill(victim->pid(), SIGKILL);
        while (victim->next(saved)) { // what it reported before it died
            note(saved);
        }
        CHECK(victim->wait() == 128 + SIGKILL);
        victim = std::make_unique<Writer>(path, kWriters + kill);
    }
    for (auto& w : writers) {
        ::kill(w->pid(), SIGKILL);
        Saved saved;
        while (w->next(saved)) {
            note(saved);
        }
        CHECK(w->wait() == 128 + SIGKILL);
    }
    writers.clear();

    auto db = Db::open(path).value();
    CHECK(db.raw().execAndGet("PRAGMA integrity_check").getString() == "ok");
    SQLite::Statement dangling(db.raw(), "PRAGMA foreign_key_check");
    CHECK_FALSE(dangling.executeStep());
    REQUIRE(promised.size() >= kWriters);
    for (const auto& [session, seq] : promised) {
        INFO("session " << session);
        const auto rows = messages::list(db, session).value();
        REQUIRE(static_cast<std::int64_t>(rows.size()) >= seq);
        for (std::size_t i = 0; i < rows.size(); ++i) {
            CHECK(rows[i].seq == static_cast<std::int64_t>(i) + 1);
            CHECK(rows[i].content_json == std::format(R"({{"i":{}}})", i));
        }
        CHECK(sessions::get(db, session).value().message_count ==
              static_cast<std::int64_t>(rows.size()));
    }
}
