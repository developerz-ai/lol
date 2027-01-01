// lol.db against a model of what docs/idea/07-storage.md says: random lives of sessions, their
// compactions, their bills and their retention, through a clock that jumps and processes that die.
// Deterministic: the seed is printed with every failure.
#include "lol/store/db.hpp"
#include "lol/store/heavy.hpp"
#include "lol/store/maintenance.hpp"
#include "lol/store/sessions.hpp"
#include "lol/store/usage.hpp"

#include "support/store_fakes.hpp"
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>

#include <SQLiteCpp/Database.h>
#include <SQLiteCpp/Statement.h>
#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <array>
#include <chrono>
#include <csignal>
#include <cstdint>
#include <filesystem>
#include <format>
#include <map>
#include <memory>
#include <optional>
#include <random>
#include <set>
#include <string>
#include <string_view>
#include <tuple>
#include <utility>
#include <vector>

using namespace lol::store;
using lol::store::test::Child;
using lol::store::test::FakeClock;
using lol::store::test::paths_of;
using lol::store::test::read_file;
using lol::store::test::set_mtime;
using lol::store::test::TempDir;
using lol::store::test::write_file;
using namespace std::chrono_literals;

namespace fs = std::filesystem;

// ---- a clock that goes back ----------------------------------------------------------------

TEST_CASE("sessions: the one used last comes first though the clock went back", "[store]") {
    // Two systems on one machine that read its clock differently, a VM that slept: lol wrote a
    // time that has not come yet. `lol -c` must not offer that session until it has.
    const TempDir dir;
    auto db = Db::open(dir.path() / "lol.db").value();
    FakeClock clock;
    const auto used = [&](std::string_view title) {
        const auto id =
            sessions::create(db, {.cwd = "/r", .title = std::string(title)}, clock.at())->id;
        REQUIRE(messages::append(db, id, {.role = "user", .content_json = "{}"}, clock.at()));
        return id;
    };
    clock.advance(5h);
    const auto before = used("in the future");
    clock.advance(-5h);
    const auto after = used("now");
    CHECK(sessions::latest(db, "/r", 1).value().front().id == after);
    // Whatever uses it counts: a reply's bill, a message mended.
    clock.advance(1s);
    REQUIRE(usage::record(db,
                          {.session_id = before,
                           .profile = "p",
                           .provider = "v",
                           .model = "m",
                           .tokens = {},
                           .cost_usd = {}},
                          clock.at()));
    CHECK(sessions::latest(db, "/r", 1).value().front().id == before);
    clock.advance(1s);
    const auto last = messages::list(db, after).value().back().id;
    REQUIRE(messages::update(db, last, "{}", true, {}, clock.at()));
    CHECK(sessions::latest(db, "/r", 1).value().front().id == after);
    // With a clock that only goes forward the time is the clock's own.
    const auto other = sessions::create(db, {.cwd = "/other"}, clock.at())->id;
    REQUIRE(messages::append(db, other, {.role = "user", .content_json = "{}"}, clock.at()));
    CHECK(sessions::get(db, other).value().updated_at == clock.at());
}

TEST_CASE("retention: a clock that was wrong once neither keeps all nor takes the last one",
          "[store]") {
    const TempDir dir;
    auto db = Db::open(dir.path() / "lol.db").value();
    FakeClock clock;
    const auto used = [&] {
        clock.advance(1min);
        const auto id = sessions::create(db, {.cwd = "/r"}, clock.at())->id;
        REQUIRE(messages::append(db, id, {.role = "user", .content_json = "{}"}, clock.at()));
        return id;
    };
    std::vector<std::int64_t> ids;
    SECTION("years ahead: the sessions after it still grow old") {
        clock.advance(24h * 1000);
        ids.push_back(used());
        clock.advance(-24h * 1000);
        for (int i = 0; i < 6; ++i) {
            ids.push_back(used());
        }
        CHECK(sessions::prune(db, "/r", clock.at()).value().empty());
        clock.advance(24h * 8);
        const auto pruned = sessions::prune(db, "/r", clock.at()).value();
        CHECK(std::set(pruned.begin(), pruned.end()) ==
              std::set{ids[1], ids[2]}); // the last 4 stay
    }
    SECTION("weeks behind: what was used then is the last one used, and stays") {
        for (int i = 0; i < 6; ++i) {
            ids.push_back(used());
        }
        clock.advance(-24h * 30);
        const auto last = used();
        CHECK(sessions::prune(db, "/r", clock.at()).value().empty());
        clock.advance(24h * 30);
        CHECK(sessions::prune(db, "/r", clock.at()).value().empty());
        CHECK(sessions::latest(db, "/r", 1).value().front().id == last);
    }
}

// ---- a damaged page --------------------------------------------------------------------------

TEST_CASE("messages: a damaged page costs the messages on it, not the session", "[store]") {
    const TempDir dir;
    const auto path = dir.path() / "lol.db";
    constexpr int kMessages = 12;
    constexpr int kHurt = 5;
    // Each fills most of a page: a page holds one.
    const auto text = [](int i) {
        return std::format(R"("m{:02} {}")", i, std::string(3'000, 'x'));
    };
    std::int64_t id = 0;
    {
        auto db = Db::open(path).value();
        const FakeClock clock;
        id = sessions::create(db, {.cwd = "/r"}, clock.at())->id;
        for (int i = 0; i < kMessages; ++i) {
            REQUIRE(
                messages::append(db, id, {.role = "user", .content_json = text(i)}, clock.at()));
        }
    } // the last one out writes the WAL back
    auto bytes = read_file(path);
    constexpr std::size_t kPage = 4096;
    const auto at = bytes.find(std::format(R"("m{:02} )", kHurt));
    REQUIRE(at != std::string::npos);
    bytes.replace(at / kPage * kPage, kPage, std::string(kPage, '\xFF'));
    write_file(path, bytes);

    auto db = Db::open(path).value();
    const auto listed = messages::list(db, id);
    REQUIRE(listed.has_value());
    REQUIRE(listed->size() == kMessages);
    for (int i = 0; i < kMessages; ++i) {
        const auto& message = listed->at(static_cast<std::size_t>(i));
        INFO("message " << i);
        CHECK(message.seq == i + 1);
        CHECK(message.content_json == (i == kHurt ? std::string{} : text(i)));
    }
}

// ---- a slot that cannot be given back ------------------------------------------------------

TEST_CASE("heavy: a slot whose release failed is free again with the next try", "[store]") {
    // The build that filled the disk: its slot's row cannot be deleted. This lol lives on, so no
    // sweep of dead pids would ever free it, and every heavy command would wait for good.
    const TempDir dir;
    auto db = Db::open(dir.path() / "lol.db", 10ms).value();
    auto other = Db::open(dir.path() / "lol.db").value();
    const FakeClock clock;
    const heavy::Request gate{.repo = "/r", .cmd = "gate"};
    {
        auto ticket = heavy::Ticket::enqueue(db, gate, 1, clock.at()).value();
        auto slot = ticket.try_take(clock.at()).value();
        REQUIRE(slot.has_value());
        auto waiting = std::optional(heavy::Ticket::enqueue(db, gate, 1, clock.at()).value());
        REQUIRE(other.exec("BEGIN IMMEDIATE")); // no write gets through, as on a full disk
        slot.reset();
        waiting.reset();
        REQUIRE(other.exec("COMMIT"));
        CHECK(heavy::holders(other).value().size() == 1);
    }
    auto next = heavy::Ticket::enqueue(db, gate, 1, clock.at()).value();
    const auto taken = next.try_take(clock.at()).value();
    CHECK(taken.has_value());
    // The new slot may have got the old one's number: it is held all the same.
    CHECK(heavy::sweep(db).value() == 0);
    CHECK(heavy::holders(db).value().size() == 1);
}

// ---- a file that cannot go -------------------------------------------------------------------

TEST_CASE("maintenance: a scratch file that cannot be removed is named, the rest goes", "[store]") {
    if (::geteuid() == 0) {
        SKIP("root may remove anything");
    }
    // What a container left behind as root: it stopped the job there, every day anew.
    const TempDir dir;
    const auto paths = paths_of(dir);
    auto db = Db::open(paths.db()).value();
    FakeClock clock;
    clock.past_the_files(std::chrono::days(30));
    const auto repo = dir.path() / "repo";
    REQUIRE(sessions::create(db, {.cwd = repo.string(), .repo_root = repo.string()}, clock.at()));
    const auto scratch = repo / "tmp" / "lol";
    const auto old = clock.at() - Maintenance::kScratchAge - 1h;
    std::vector<fs::path> files;
    for (const char* name : {"a/one.log", "m/locked.log", "z/last.log"}) {
        files.push_back(scratch / name);
        write_file(files.back(), "x");
        set_mtime(files.back(), old);
    }
    REQUIRE(::chmod((scratch / "m").c_str(), 0500) == 0);
    Maintenance maintenance(db, paths, clock.now());
    const auto done = maintenance.scratch();
    REQUIRE(::chmod((scratch / "m").c_str(), 0700) == 0);
    REQUIRE(done.has_value());
    CHECK_FALSE(fs::exists(files[0]));
    CHECK(fs::exists(files[1]));
    CHECK_FALSE(fs::exists(files[2]));
    CHECK(done->contains("removed 2 scratch files"));
    CHECK(done->contains("1 left"));
    CHECK(done->contains(files[1].string()));
}

// ---- retention against its own words ---------------------------------------------------------

namespace {

// A session as retention sees it.
struct Kept {
    std::int64_t id = 0;
    TimePoint used_at;
    bool used = true;
    bool open = false;   // a run that is not done
    bool judged = false; // and somebody judges it
};

// 07 § Retention, by hand: which of `all` (one scope) go at `now`.
std::set<std::int64_t> goes(std::vector<Kept> all, TimePoint now, std::size_t keep) {
    std::set<std::int64_t> out;
    std::erase_if(all, [&](const Kept& s) {
        if (!s.used) {
            out.insert(s.id);
        }
        return !s.used;
    });
    std::ranges::sort(
        all, std::ranges::greater{}, [](const Kept& s) { return std::pair{s.used_at, s.id}; });
    if (!all.empty()) { // the newest first, whatever it is, then the open runs, then the rest
        std::stable_partition(
            std::next(all.begin()), all.end(), [](const Kept& s) { return s.open; });
    }
    std::erase_if(all, [&](const Kept& s) {
        return s.open && s.judged && now - s.used_at <= kUnfinishedKept;
    });
    for (std::size_t i = keep; i < all.size(); ++i) {
        if (now - all[i].used_at > kRecentKept) {
            out.insert(all[i].id);
        }
    }
    return out;
}

void check_retention(unsigned seed, int rounds) {
    INFO("seed " << seed);
    std::mt19937 rng(seed);
    const auto one_of = [&rng](const auto& options) {
        return options.at(std::uniform_int_distribution<std::size_t>{0, options.size() - 1}(rng));
    };
    const FakeClock clock;
    const TempDir dir;
    auto db = Db::open(dir.path() / "lol.db").value();
    using std::chrono::milliseconds;
    const std::array<milliseconds, 10> ages{0ms,
                                            1ms,
                                            24h * 3,
                                            kRecentKept - 1ms,
                                            kRecentKept,
                                            kRecentKept + 1ms,
                                            kUnfinishedKept - 1ms,
                                            kUnfinishedKept,
                                            kUnfinishedKept + 1ms,
                                            24h * 90};

    struct Run {
        std::string_view json;
        bool goal = false;
        bool judged = false;
    };

    const std::array<Run, 7> runs{
        Run{.json = ""},
        Run{.json = "{}"},
        Run{.json = "{\"run\":"}, // cut off: no run anyone can take up
        Run{.json = R"({"todo":[1]})"},
        Run{.json = R"({"run":{"goal":"g","judged":true}})", .goal = true, .judged = true},
        Run{.json = R"({"run":{"goal":"g","judged":false}})", .goal = true},
        Run{.json = R"({"run":{"goal":"g"}})", .goal = true},
    };
    for (int round = 0; round < rounds; ++round) {
        REQUIRE(db.exec("DELETE FROM sessions"));
        std::vector<Kept> all;
        for (auto n = rng() % 14; n > 0; --n) {
            const auto run = one_of(runs);
            const bool done = rng() % 3 == 0;
            const bool said = rng() % 4 != 0;
            const auto at = clock.at() - one_of(ages);
            SQLite::Statement insert(db.raw(),
                                     "INSERT INTO sessions (cwd, scope, created_at, updated_at,"
                                     " status, message_count, run_json)"
                                     " VALUES ('/r', '/r', 0, ?, ?, ?, ?)");
            insert.bind(1, to_ms(at));
            insert.bind(2, done ? "done" : "active");
            insert.bind(3, said ? 2 : 0);
            insert.bind(4, std::string(run.json));
            insert.exec();
            all.push_back({.id = db.raw().getLastInsertRowid(),
                           .used_at = at,
                           .used = said || !run.json.empty(),
                           .open = run.goal && !done,
                           .judged = run.judged});
        }
        const auto want = goes(all, clock.at(), 4);
        const auto listed = sessions::latest(db, "/r", 1).value();
        const auto pruned = sessions::prune(db, "/r", clock.at()).value();
        const std::set<std::int64_t> got(pruned.begin(), pruned.end());
        if (got != want) {
            INFO("round " << round << " of " << all.size() << " sessions");
            CHECK(got == want);
            return;
        }
        // What `lol -c` offers is never what retention would have taken.
        CHECK((listed.empty() || !got.contains(listed.front().id)));
        CHECK(sessions::prune(db, "/r", clock.at()).value().empty());
    }
}

} // namespace

TEST_CASE("retention: what goes is what the storage doc says goes", "[store]") {
    check_retention(20261223, 300);
}

TEST_CASE("retention: what goes is what the storage doc says goes, at length",
          "[store][slow][nightly]") {
    for (unsigned seed = 1; seed <= 5; ++seed) {
        check_retention(seed, 3'000);
    }
}

// ---- a random life -----------------------------------------------------------------------------

namespace {

using Key = std::tuple<std::string, std::string, std::string>;

struct Bill {
    Tokens tokens;
    std::optional<double> cost;

    void add(const Tokens& t, std::optional<double> c) {
        tokens.in += t.in;
        tokens.out += t.out;
        tokens.cached += t.cached;
        if (c) {
            cost = cost.value_or(0) + *c;
        }
    }

    friend bool operator==(const Bill& a, const Bill& b) {
        return a.tokens.in == b.tokens.in && a.tokens.out == b.tokens.out &&
               a.tokens.cached == b.tokens.cached && a.cost == b.cost;
    }
};

// A session as its user knows it.
struct Life {
    std::string scope;
    std::optional<std::int64_t> lead; // of a subagent
    std::vector<std::string> history;
    // The tail the last compaction kept, in `history` now: the archive has it already.
    std::size_t kept_from = 0;
    std::size_t kept = 0;
    std::vector<std::string> archive;
    Bill own;
    std::int64_t subs = 0;
    std::optional<double> cost;
};

class World {
public:
    explicit World(unsigned seed) : rng_(seed) {}

    void live(int steps) {
        for (int step = 0; step < steps; ++step) {
            clock_.advance(std::chrono::milliseconds{1 + (rng_() % 1000)});
            // At times the disk has no room for one page more.
            full_ = rng_() % 8 == 0;
            const auto pages = db_.raw().execAndGet("PRAGMA page_count").getInt64();
            REQUIRE(db_.exec(
                std::format("PRAGMA max_page_count = {}", full_ ? pages : std::int64_t{1} << 30)));
            act();
            if (step % 16 == 0 || step + 1 == steps) {
                INFO("step " << step);
                check();
            }
        }
        CHECK(refused_ > 0);
        CHECK(db_.raw().execAndGet("PRAGMA integrity_check").getString() == "ok");
    }

private:
    // Whether it was done. What a full disk refused must have changed nothing: check() sees it.
    template <typename T>
    bool done(const Result<T>& result) {
        if (!result) {
            INFO(result.error().message);
            REQUIRE((full_ && result.error().code == Code::full));
            ++refused_;
        }
        return result.has_value();
    }

    std::int64_t pick(std::size_t n) { return static_cast<std::int64_t>(rng_() % n); }

    void act() {
        if (lives_.empty()) {
            open(std::nullopt);
            return;
        }
        const auto at = std::next(lives_.begin(), pick(lives_.size()));
        const auto id = at->first;
        switch (rng_() % 20) {
        case 0:
            open(std::nullopt);
            break;
        case 1:
            open(at->second.lead.value_or(id)); // a subagent of its
            break;
        case 2:
        case 3:
            compact(id);
            break;
        case 4:
            clock_.advance(rng_() % 2 == 0 ? std::chrono::hours{30} : std::chrono::hours{-7});
            break;
        case 5:
            if (rng_() % 4 == 0) {
                if (done(sessions::remove(db_, id))) {
                    forget(id);
                }
            } else if (!full_) { // one that stops half way says nothing of those already gone
                const auto gone = sessions::prune(db_, at->second.scope, clock_.at());
                REQUIRE(gone.has_value());
                for (const auto old : *gone) {
                    forget(old);
                }
            }
            break;
        case 6:
        case 7:
        case 8:
        case 9:
        case 10:
            bill(id);
            break;
        default:
            say(id);
            break;
        }
    }

    void open(std::optional<std::int64_t> lead) {
        const std::string scope = lead ? lives_.at(*lead).scope : std::format("/r{}", pick(2));
        const auto made = sessions::create(db_, {.parent_id = lead, .cwd = scope}, clock_.at());
        if (!done(made)) {
            return;
        }
        lives_[made->id] =
            Life{.scope = scope, .lead = lead, .history = {}, .archive = {}, .own = {}, .cost = {}};
        say(made->id); // used at once: an unused one is not this test's matter
    }

    void forget(std::int64_t id) {
        std::erase_if(lives_, [&](const auto& l) { return l.first == id || l.second.lead == id; });
        std::erase_if(last_used_, [&](const auto& l) { return l.second == id; });
    }

    // A session is used once it has a message; a bill alone does not make it one.
    void used(const Life& life, std::int64_t id) {
        if (lives_.at(life.lead.value_or(id)).history.empty()) {
            return;
        }
        last_used_[life.scope] = life.lead.value_or(id);
    }

    void say(std::int64_t id) {
        auto& life = lives_.at(id);
        const auto text = std::format(R"("m{}")", ++said_);
        if (!done(messages::append(db_, id, {.role = "user", .content_json = text}, clock_.at()))) {
            return;
        }
        life.history.push_back(text);
        if (!life.lead) {
            used(life, id);
        }
    }

    // The history becomes a summary, at times a pinned message, and the tail it kept.
    void compact(std::int64_t id) {
        auto& life = lives_.at(id);
        if (life.history.empty()) {
            return;
        }
        const auto keep = static_cast<std::size_t>(pick(life.history.size() + 1));
        const auto kept = life.history.size() - keep;
        std::vector<std::string> next{std::format(R"("summary {}")", ++said_)};
        if (rng_() % 2 == 0) {
            next.push_back(life.history.front());
        }
        const auto lead = next.size();
        next.insert(next.end(),
                    life.history.begin() + static_cast<std::ptrdiff_t>(kept),
                    life.history.end());
        auto txn = Txn::begin(db_).value();
        if (!done(messages::clear(db_, id))) {
            return;
        }
        for (const auto& text : next) {
            if (!done(messages::append(
                    db_, id, {.role = "user", .content_json = text}, clock_.at()))) {
                return;
            }
        }
        if (!done(txn.commit())) {
            return;
        }
        for (std::size_t i = 0; i < life.history.size(); ++i) {
            if (i < life.kept_from || i >= life.kept_from + life.kept) {
                life.archive.push_back(life.history[i]);
            }
        }
        life.history = std::move(next);
        // A pin that stands right before the tail it came before is part of that tail.
        const bool joined = lead == 2 && kept == 1;
        life.kept_from = joined ? 1 : lead;
        life.kept = joined ? keep + 1 : keep;
        if (!life.lead) {
            used(life, id);
        }
    }

    void bill(std::int64_t id) {
        auto& life = lives_.at(id);
        const Key key{"p", std::format("v{}", pick(2)), std::format("m{}", pick(2))};
        const Tokens tokens{.in = pick(1000), .out = pick(1000), .cached = pick(1000)};
        // In 1/1024 of a dollar: sums that are exact in any order.
        const auto cost =
            rng_() % 3 == 0 ? std::nullopt : std::optional(static_cast<double>(pick(4096)) / 1024);
        const bool worker = !life.lead && rng_() % 4 == 0;
        if (!done(usage::record(db_,
                                {.session_id = id,
                                 .profile = std::get<0>(key),
                                 .provider = std::get<1>(key),
                                 .model = std::get<2>(key),
                                 .tokens = tokens,
                                 .cost_usd = cost,
                                 .subagent = worker},
                                clock_.at()))) {
            return;
        }
        total_[key].add(tokens, cost);
        const auto all = tokens.in + tokens.out + tokens.cached;
        const auto pay = [&](Life& who) {
            if (cost) {
                who.cost = who.cost.value_or(0) + *cost;
            }
        };
        if (worker) {
            life.subs += all;
        } else {
            life.own.add(tokens, std::nullopt);
        }
        pay(life);
        if (life.lead) {
            auto& lead = lives_.at(*life.lead);
            lead.subs += all;
            pay(lead);
        }
        used(life, id);
    }

    void check() {
        for (const auto& [id, life] : lives_) {
            INFO("session " << id);
            const auto session = sessions::get(db_, id).value();
            CHECK(session.tokens.in == life.own.tokens.in);
            CHECK(session.tokens.out == life.own.tokens.out);
            CHECK(session.tokens.cached == life.own.tokens.cached);
            CHECK(session.tokens_subs == life.subs);
            CHECK(session.cost_usd == life.cost);
            CHECK(session.message_count == std::ssize(life.history));
            CHECK(texts(messages::list(db_, id).value(), true) == life.history);
            CHECK(texts(messages::archived(db_, id).value(), false) == life.archive);
        }
        CHECK(db_.raw().execAndGet("SELECT COUNT(*) FROM sessions").getInt64() ==
              std::ssize(lives_));
        // Nothing paid is ever forgotten, whatever retention took.
        std::map<Key, Bill> totals;
        const auto stored = usage::totals(db_, TimePoint{}).value();
        for (const auto& t : stored) {
            totals[{t.profile, t.provider, t.model}] = {.tokens = t.tokens, .cost = t.cost_usd};
        }
        CHECK((totals == total_));
        for (const auto& [scope, id] : last_used_) {
            INFO("scope " << scope);
            const auto listed = sessions::latest(db_, scope, 1).value();
            CHECK(listed.at(0).id == id);
        }
    }

    static std::vector<std::string> texts(const std::vector<StoredMessage>& rows, bool numbered) {
        std::vector<std::string> out;
        for (const auto& row : rows) {
            out.push_back(row.content_json);
            if (numbered) {
                CHECK(row.seq == std::ssize(out));
            }
        }
        return out;
    }

    std::mt19937 rng_;
    TempDir dir_;
    Db db_ = Db::open(dir_.path() / "lol.db").value();
    FakeClock clock_;
    std::map<std::int64_t, Life> lives_;
    std::map<Key, Bill> total_;
    std::map<std::string, std::int64_t> last_used_;
    int said_ = 0;
    bool full_ = false;
    int refused_ = 0;
};

} // namespace

TEST_CASE("lol.db: a random life keeps every message, every bill and its order", "[store]") {
    constexpr unsigned kSeed = 20261223;
    INFO("seed " << kSeed);
    World(kSeed).live(600);
}

TEST_CASE("lol.db: long random lives keep every message, every bill and their order",
          "[store][slow][nightly]") {
    for (unsigned seed = 1; seed <= 5; ++seed) {
        INFO("seed " << seed);
        World(seed).live(4'000);
    }
}

// ---- a bill counted once -----------------------------------------------------------------------

TEST_CASE("usage: a bill counts exactly once though its lol is killed", "[store][concurrency]") {
    // Each reply is billed with its own number: what was reported before the kill is there once,
    // what was not is there once or not at all.
    const TempDir dir;
    const auto path = dir.path() / "lol.db";
    constexpr int kLols = 6;
    std::array<int, 2> pipe{};
    REQUIRE(::pipe(pipe.data()) == 0);
    std::vector<std::int64_t> ids;
    {
        auto db = Db::open(path).value(); // closed before the forks: SQLite's rule
        for (int i = 0; i < kLols; ++i) {
            ids.push_back(sessions::create(db, {.cwd = std::format("/r{}", i)}, TimePoint{1h})->id);
        }
    }

    struct Told {
        std::int64_t session = 0;
        std::int64_t reply = 0;
    };

    std::vector<std::unique_ptr<Child>> lols;
    for (const auto id : ids) {
        lols.push_back(std::make_unique<Child>([&, id] {
            auto mine = Db::open(path);
            for (std::int64_t reply = 1; mine; ++reply) {
                if (!usage::record(*mine,
                                   {.session_id = id,
                                    .profile = "p",
                                    .provider = "v",
                                    .model = "m",
                                    .tokens = {.in = reply, .out = 1, .cached = 0},
                                    .cost_usd = {}},
                                   TimePoint{1h})) {
                    continue; // busy: the same bill again would be the next number, no matter
                }
                const Told told{.session = id, .reply = reply};
                if (::write(pipe[1], &told, sizeof told) != sizeof told) {
                    return 1;
                }
            }
            return 2;
        }));
    }
    ::close(pipe[1]);
    std::map<std::int64_t, std::set<std::int64_t>> told;
    std::mt19937 rng(20261223);
    Told one;
    std::size_t killed = 0;
    auto until_kill = 20 + (rng() % 40);
    while (::read(pipe[0], &one, sizeof one) == sizeof one) {
        told[one.session].insert(one.reply);
        if (killed < lols.size() && --until_kill == 0) {
            lols[killed++]->kill(SIGKILL);
            until_kill = 5 + (rng() % 40);
        }
    }
    ::close(pipe[0]);
    CHECK(killed == lols.size());
    lols.clear();
    auto db = Db::open(path).value();
    for (const auto id : ids) {
        INFO("session " << id);
        SQLite::Statement q(db.raw(), "SELECT tokens_in FROM usage WHERE session_id = ?");
        q.bind(1, id);
        std::int64_t sum = 0;
        std::int64_t rows = 0;
        std::set<std::int64_t> seen;
        while (q.executeStep()) {
            sum += q.getColumn(0).getInt64();
            ++rows;
            seen.insert(q.getColumn(0).getInt64());
        }
        CHECK(std::ssize(seen) == rows); // none twice
        CHECK(std::ranges::includes(seen, told[id]));
        CHECK(rows <= std::ssize(told[id]) + 1);
        const auto session = sessions::get(db, id).value();
        CHECK(session.tokens.in == sum);
        CHECK(session.tokens.out == rows);
    }
}
