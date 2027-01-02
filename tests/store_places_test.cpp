// A checkout that was renamed or moved keeps its sessions and typed lines; in
// doubt nobody's move. The last cases do it in random order: one thread and a
// clock of their own, so a seed is one walk. `LOL_WALK_SEED=<n>` runs just that
// one, and a failure prints its seed and what happened.
#include "lol/store/db.hpp"
#include "lol/store/maintenance.hpp"
#include "lol/store/places.hpp"
#include "lol/store/session_lock.hpp"
#include "lol/store/sessions.hpp"
#include "lol/store/typed.hpp"

#include "support/store_fakes.hpp"

#include <SQLiteCpp/Database.h>
#include <SQLiteCpp/Statement.h>
#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <filesystem>
#include <format>
#include <map>
#include <optional>
#include <random>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

using namespace lol::store;
using lol::store::test::FakeClock;
using lol::store::test::make_repo;
using lol::store::test::read_file;
using lol::store::test::TempDir;
using lol::store::test::write_file;

namespace fs = std::filesystem;
using namespace std::chrono_literals;

namespace {

using Names = std::vector<std::string>;

struct Fixture {
    TempDir dir;
    FakeClock clock;
    Paths paths = lol::store::test::paths_of(dir);
    Db db = Db::open(paths.db()).value();
    fs::path work = dir.path() / "work";

    // A session with a message and a typed line, as a lol before v1.21 makes one.
    std::int64_t older_lol_in(const fs::path& where) {
        clock.advance(1s);
        const auto id =
            sessions::create(
                db, {.cwd = (where / "src").string(), .repo_root = where.string()}, clock.at())
                .value()
                .id;
        REQUIRE(messages::append(db, id, {.role = "user", .content_json = "{}"}, clock.at()));
        REQUIRE(typed::add(db, id, where.string(), "a line of " + where.filename().string()));
        return id;
    }

    // What a start there does first: the names its directory had.
    Names start_in(const fs::path& where) {
        return places::adopt(db, where.string(), paths.locks()).value();
    }

    // A lol that was started there and used.
    std::int64_t lol_in(const fs::path& where) {
        (void)start_in(where);
        const auto id = older_lol_in(where);
        REQUIRE(places::note(db, id, where.string()));
        return id;
    }

    void maintain() { REQUIRE(Maintenance(db, paths, clock.now()).sessions()); }

    std::string scope_of(std::int64_t id) { return sessions::get(db, id).value().scope; }

    Names typed_in(const fs::path& where) { return typed::lines(db, where.string()).value(); }
};

} // namespace

TEST_CASE("places: a renamed checkout has its sessions, typed lines and worktrees", "[store]") {
    Fixture f;
    const auto shop = make_repo(f.work / "shop");
    const auto in_shop = fs::path{".claude"} / "worktrees" / "x";
    lol::store::test::git(shop, {"worktree", "add", "--quiet", in_shop.string()});
    const auto id = f.lol_in(shop);
    const auto tree = f.lol_in(shop / in_shop);
    REQUIRE(f.db.exec(std::format("UPDATE typed SET repo = '{}'",
                                  shop.string()))); // as `lol -w`
    const auto neighbour = make_repo(f.work / "shop-2");
    const auto other = f.lol_in(neighbour);
    const auto renamed = f.work / "api";
    fs::rename(shop, renamed);

    CHECK(f.start_in(renamed) == Names{shop.string()});
    const auto moved = sessions::get(f.db, id).value();
    CHECK(moved.scope == renamed.string());
    CHECK(moved.repo_root == renamed.string());
    CHECK(moved.cwd == (shop / "src").string()); // for the model: where its paths pointed
    CHECK(f.scope_of(tree) == (renamed / in_shop).string());
    CHECK(f.scope_of(other) == neighbour.string());
    CHECK(f.typed_in(renamed) == Names{"a line of shop", "a line of x"});
    CHECK(f.start_in(renamed).empty()); // once
}

TEST_CASE("places: a directory outside a repo is known as well", "[store]") {
    Fixture f;
    const auto notes = f.work / "notes";
    fs::create_directories(notes);
    (void)f.lol_in(notes);
    fs::rename(notes, f.work / "diary");
    CHECK(f.start_in(f.work / "diary") == Names{notes.string()});
}

TEST_CASE("places: a session that began before the `git init` is known as well", "[store]") {
    Fixture f;
    const auto shop = f.work / "shop";
    fs::create_directories(shop);
    const auto id = f.lol_in(shop);
    (void)make_repo(shop);
    fs::rename(shop, f.work / "api");
    CHECK(f.start_in(f.work / "api") == Names{shop.string()});
    CHECK(f.scope_of(id) == (f.work / "api").string());
}

TEST_CASE("places: in doubt no session moves", "[store]") {
    Fixture f;
    const auto shop = make_repo(f.work / "shop");
    const auto id = f.lol_in(shop);
    const auto renamed = f.work / "api";

    SECTION("another repository, with no history here") {
        CHECK(f.start_in(make_repo(f.work / "new")).empty());
    }
    SECTION("a copy, the first one still there") {
        fs::copy(shop, renamed, fs::copy_options::recursive);
        CHECK(f.start_in(renamed).empty());
    }
    SECTION("a new clone where the old one was") {
        fs::remove_all(shop);
        CHECK(f.start_in(make_repo(renamed)).empty());
    }
    SECTION("the old path is there again") {
        fs::rename(shop, renamed);
        fs::create_directories(shop);
        CHECK(f.start_in(renamed).empty());
    }
    SECTION("the directory it was in cannot be seen from here, as in a container") {
        fs::rename(f.work, f.dir.path() / "mnt");
        CHECK(f.start_in(f.dir.path() / "mnt" / "shop").empty());
    }
    CHECK(f.scope_of(id) == shop.string());
}

TEST_CASE("places: a session of a lol before v1.21 stays, nobody knows which "
          "directory it was in",
          "[store]") {
    Fixture f;
    const auto shop = make_repo(f.work / "shop");
    const auto older = f.older_lol_in(shop);
    const auto id = f.lol_in(shop);
    f.maintain();
    fs::rename(shop, f.work / "api");
    CHECK(f.start_in(f.work / "api") == Names{shop.string()});
    CHECK(f.scope_of(id) == (f.work / "api").string());
    CHECK(f.scope_of(older) == shop.string());
}

TEST_CASE("places: a session with the number of a deleted one is not taken for it", "[store]") {
    Fixture f;
    const auto shop = make_repo(f.work / "shop");
    const auto deleted = f.lol_in(shop);
    REQUIRE(sessions::remove(f.db, deleted)); // as a lol before v1.21 does: the mark stays
    const auto blog = make_repo(f.work / "blog");
    REQUIRE(f.older_lol_in(blog) == deleted);
    fs::rename(shop, f.work / "api");
    fs::remove_all(blog);
    CHECK(f.start_in(f.work / "api").empty());
    CHECK(f.scope_of(deleted) == blog.string());
}

TEST_CASE("places: a lol still open under the old name keeps its session, and "
          "the next start asks",
          "[store]") {
    Fixture f;
    const auto shop = make_repo(f.work / "shop");
    const auto id = f.lol_in(shop);
    const auto renamed = f.work / "api";
    auto window = std::optional{SessionLock::acquire(f.paths.locks(), id).value()};
    fs::rename(shop, renamed);
    CHECK(f.start_in(renamed).empty());
    (void)f.lol_in(renamed);
    f.maintain(); // of the lol that is open here now
    window.reset();
    CHECK(f.start_in(renamed) == Names{shop.string()});
    CHECK(f.scope_of(id) == renamed.string());
}

TEST_CASE("places: a checkout that took another's name brings its sessions, "
          "after a maintenance too",
          "[store]") {
    Fixture f;
    const auto app = make_repo(f.work / "app");
    const auto next = make_repo(f.work / "app-next");
    (void)f.lol_in(app);
    const auto id = f.lol_in(next);
    fs::remove_all(app);
    fs::rename(next, app);
    f.maintain(); // by a lol in any other project
    CHECK(f.start_in(app) == Names{next.string()});
    CHECK(f.scope_of(id) == app.string());
}

TEST_CASE("places: two checkouts that take turns at one path keep their own sessions", "[store]") {
    Fixture f;
    const auto shop = make_repo(f.work / "shop");
    const auto blog = make_repo(f.work / "blog");
    const auto turns = f.work / "turns";
    const auto of_shop = f.lol_in(shop);
    const auto of_blog = f.lol_in(blog);

    fs::rename(shop, turns);
    CHECK(f.start_in(turns) == Names{shop.string()});
    CHECK(f.scope_of(of_shop) == turns.string());
    fs::rename(turns, shop);
    fs::rename(blog, turns);
    f.maintain();
    CHECK(f.start_in(turns) == Names{blog.string()});
    CHECK(f.scope_of(of_shop) == shop.string()); // or `lol -c` takes it on in blog's tree
    CHECK(f.typed_in(shop) == Names{"a line of shop"});
    const auto there = f.lol_in(turns); // and one that began at that path
    fs::rename(turns, blog);
    fs::rename(shop, turns);
    f.maintain();
    (void)f.start_in(turns);
    CHECK(f.scope_of(of_shop) == turns.string());
    CHECK(f.scope_of(of_blog) == blog.string());
    fs::rename(turns, shop);
    CHECK(f.start_in(blog) == Names{turns.string()});
    CHECK(f.scope_of(there) == blog.string());
    (void)f.start_in(shop);
    CHECK(f.scope_of(of_shop) == shop.string());
    CHECK(f.scope_of(of_blog) == blog.string());
}

TEST_CASE("places: the sessions of directories that are gone, this one's first", "[store]") {
    Fixture f;
    const auto shop = make_repo(f.work / "shop");
    (void)f.lol_in(shop);
    CHECK(places::sessions_of_gone(f.db, shop.string(), 5).value().empty());
    const auto old = f.dir.path() / "old" / "api";
    const auto mine = f.lol_in(make_repo(old));
    fs::rename(old.parent_path(),
               f.dir.path() / "new"); // in doubt: as on a disk not mounted
    const auto first = f.older_lol_in(f.work / "gone-1");
    const auto second = f.older_lol_in(f.work / "gone-2");
    const auto here = (f.dir.path() / "new" / "api").string();
    CHECK(f.start_in(here).empty());
    const auto ids = [&](std::size_t limit) {
        std::vector<std::int64_t> out;
        const auto found = places::sessions_of_gone(f.db, here, limit).value();
        for (const auto& s : found) {
            out.push_back(s.id);
        }
        return out;
    };
    CHECK(ids(5) == std::vector{mine, second, first});
    CHECK(ids(1) == std::vector{mine});

    REQUIRE(places::move_session(f.db, mine, here, here, here));
    CHECK(f.scope_of(mine) == here);
    CHECK(f.typed_in(here) == Names{"a line of api"});
}

TEST_CASE("places: the mark of a session goes with it", "[store]") {
    Fixture f;
    const auto shop = make_repo(f.work / "shop");
    const auto id = f.lol_in(shop);
    const auto marks = [&] {
        return f.db.raw().execAndGet("SELECT COUNT(*) FROM kv WHERE key LIKE 'place%'").getInt();
    };
    f.maintain();
    CHECK(marks() == 1);
    REQUIRE(sessions::remove(f.db, id));
    f.maintain();
    CHECK(marks() == 0);
}

namespace {

// Projects that are made, moved, copied and deleted, and lols that are started
// in them. What it knows of a session is from what it did, never from lol.db.
class Walk {
public:
    explicit Walk(std::uint64_t seed) : dice_(seed) {
        for (const auto* parent : {"a", "b"}) {
            fs::create_directories(root_ / parent);
        }
    }

    // Empty: nothing is wrong.
    std::string go(int steps) {
        for (int i = 0; i < steps && wrong_.empty(); ++i) {
            f_.clock.advance(below(4) == 0 ? std::chrono::hours{1 + below(72)} : 1s);
            step();
        }
        return wrong_.empty() ? wrong_ : wrong_ + "\n" + trail_;
    }

    [[nodiscard]] int brought() const { return brought_; }

private:
    struct Made {
        std::string directory; // its .id
        fs::path path;
        bool marked = true; // false: by a lol before v1.21
    };

    std::size_t below(std::size_t n) {
        return std::uniform_int_distribution<std::size_t>{0, n - 1}(dice_);
    }

    void say(std::string_view what) { trail_ += std::format("  {}\n", what); }

    static std::string directory_at(const fs::path& path) { return read_file(path / ".id"); }

    std::string name(const fs::path& path) const { return path.lexically_relative(root_).string(); }

    // Each path that could hold a project, and those that do.
    std::vector<fs::path> free_paths() const {
        std::vector<fs::path> out;
        for (const auto* parent : {"a", "b", "c"}) {
            for (const auto* dir : {"x", "y", "z"}) {
                if (fs::exists(root_ / parent) && !fs::exists(root_ / parent / dir)) {
                    out.push_back(root_ / parent / dir);
                }
            }
        }
        return out;
    }

    std::vector<fs::path> projects() const {
        std::vector<fs::path> out;
        for (const auto* parent : {"a", "b", "c"}) {
            for (const auto* dir : {"x", "y", "z"}) {
                if (fs::exists(root_ / parent / dir)) {
                    out.push_back(root_ / parent / dir);
                }
            }
        }
        return out;
    }

    void make(const fs::path& at, bool worktree = false) {
        fs::create_directories(at);
        write_file(at / ".id", std::to_string(++made_dirs_));
        if (worktree) {
            write_file(at / ".git", "gitdir: elsewhere");
        } else if (below(3) != 0) { // else a directory outside a repo
            fs::create_directories(at / ".git");
        }
    }

    void step() {
        const auto free = free_paths();
        const auto there = projects();
        const auto any = [this](const std::vector<fs::path>& of) {
            return of.at(below(of.size()));
        };
        const auto what = below(16);
        if (there.empty() || (what == 0 && !free.empty())) {
            const auto at = any(free);
            make(at);
            say(std::format("make {}: {}", name(at), directory_at(at)));
        } else if (what <= 3 && !free.empty()) {
            const auto from = any(there);
            const auto to = any(free);
            fs::rename(from, to);
            say(std::format("move {} to {}", name(from), name(to)));
        } else if (what == 4 && !free.empty()) {
            const auto from = any(there);
            const auto to = any(free);
            fs::copy(from, to, fs::copy_options::recursive);
            write_file(to / ".id", std::to_string(++made_dirs_));
            fs::remove_all(to / ".claude");
            say(std::format("copy {} to {}: {}", name(from), name(to), directory_at(to)));
        } else if (what == 5) {
            const auto at = any(there);
            fs::remove_all(at);
            say("delete " + name(at));
        } else if (what == 6) { // a directory of projects has another name, or
                                // cannot be seen
            std::vector<fs::path> names{root_ / "a", root_ / "b", root_ / "c"};
            const auto absent = std::ranges::find_if(names, [](auto& p) { return !fs::exists(p); });
            const auto to = *absent;
            names.erase(absent);
            const auto from = any(names);
            fs::rename(from, to);
            say(std::format("move {} to {}", name(from), name(to)));
        } else if (what == 7) {
            f_.maintain();
            say("maintenance");
        } else if (what == 8) {
            const auto tree = any(there) / ".claude" / "worktrees" / "w";
            if (!fs::exists(tree)) {
                make(tree, true);
                say(std::format("worktree {}: {}", name(tree), directory_at(tree)));
            }
        } else if (what == 9 && !windows_.empty()) {
            windows_.erase(windows_.begin());
            say("close the first window");
        } else {
            start(any(there));
        }
    }

    void start(fs::path at) {
        const auto checkout = at;
        if (fs::exists(at / ".claude") && below(2) == 0) {
            at = at / ".claude" / "worktrees" / "w";
        }
        const auto here = directory_at(at);
        if (below(6) == 0) {
            used(f_.older_lol_in(at), {.directory = here, .path = at, .marked = false});
            say(std::format("an older lol in {}", name(at)));
            return;
        }
        for (const auto& scope : {at, checkout}) {
            brought_ += static_cast<int>(f_.start_in(scope).size());
        }
        say("start in " + name(at));
        look(at, here);
        const auto found = sessions::latest(f_.db, at.string()).value();
        const auto how = below(4);
        std::int64_t id = 0;
        if (how == 0 && !found.empty()) { // lol -c
            id = found.front().id;
            say(std::format("  goes on with {}", id));
        } else if (const auto gone = places::sessions_of_gone(f_.db, at.string(), 5).value();
                   how == 1 && !gone.empty()) { // lol --resume=id:<n>
            id = gone.at(below(gone.size())).id;
            say(std::format("  takes {}", id));
            if (!held(id)) {
                REQUIRE(
                    places::move_session(f_.db, id, at.string(), at.string(), checkout.string()));
            }
        } else {
            id = f_.older_lol_in(at);
            say(std::format("  makes {}", id));
        }
        if (held(id)) {
            return;
        }
        REQUIRE(places::note(f_.db, id, at.string()));
        used(id, {.directory = here, .path = at});
        if (how == 2) { // opened and closed without a message
            REQUIRE(sessions::remove(f_.db, id));
            say("  unused");
        } else if (below(4) == 0) {
            windows_.emplace(id, SessionLock::acquire(f_.paths.locks(), id).value());
            say("  stays open");
        }
    }

    void used(std::int64_t id, Made made) { sessions_.insert_or_assign(id, std::move(made)); }

    [[nodiscard]] bool held(std::int64_t id) const { return windows_.contains(id); }

    // What a lol started `at` this directory finds there, and what it does not.
    void look(const fs::path& at, const std::string& here) {
        for (const auto& [id, made] : sessions_) {
            const auto row = sessions::get(f_.db, id);
            if (!row) {
                continue; // retention
            }
            const fs::path scope = row->scope;
            // By the path it was made at, as ever: a new clone goes on with the old
            // one's.
            if (scope == at && made.directory != here && made.path != at) {
                wrong_ =
                    std::format("session {} of directory {}, made at {}, is found in directory "
                                "{} at {}",
                                id,
                                made.directory,
                                name(made.path),
                                here,
                                name(at));
            }
            const bool may_stay = scope == made.path ? fs::exists(scope) : false;
            if (made.directory == here && made.marked && scope != at && !may_stay && !held(id) &&
                fs::exists(scope.parent_path())) {
                wrong_ = std::format("session {} of directory {} is lost at {}, which is at {} now",
                                     id,
                                     here,
                                     name(scope),
                                     name(at));
            }
        }
    }

    Fixture f_;
    fs::path root_ = f_.work;
    std::mt19937_64 dice_;
    std::map<std::int64_t, Made> sessions_;
    std::map<std::int64_t, SessionLock> windows_;
    std::string trail_;
    std::string wrong_;
    int made_dirs_ = 0;
    int brought_ = 0;
};

void walks(std::uint64_t first, std::uint64_t count) {
    // NOLINTNEXTLINE(concurrency-mt-unsafe): nothing else runs yet
    if (const char* only = std::getenv("LOL_WALK_SEED"); only != nullptr) {
        first = std::strtoull(only, nullptr, 10);
        count = 1;
    }
    int bad = 0;
    int brought = 0;
    for (auto seed = first; seed < first + count && bad < 3; ++seed) {
        Walk walk{seed};
        if (const auto wrong = walk.go(120); !wrong.empty()) {
            ++bad;
            FAIL_CHECK(std::format("LOL_WALK_SEED={}\n{}", seed, wrong));
        }
        brought += walk.brought();
    }
    CHECK((count == 1 || brought > 0)); // sessions did follow their directories
}

} // namespace

TEST_CASE("places: in any order of moves and starts, a session is found where "
          "it was made",
          "[store][walk]") {
    walks(1, 40);
}

TEST_CASE("places: the same, for a minute", "[store][walk][slow][nightly]") {
    walks(1'000, 1'500);
}
