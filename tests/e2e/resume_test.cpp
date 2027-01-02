// A bare `lol -r`: the session picker on a terminal, the list without one.
#include "lol/store/db.hpp"
#include "lol/store/kv.hpp"
#include "lol/store/sessions.hpp"

#include "support/fake_provider.hpp"
#include "support/fixture_repo.hpp"
#include "support/lol.hpp"
#include "support/repl.hpp"
#include "support/scripted_model.hpp"

#include <SQLiteCpp/Column.h>
#include <SQLiteCpp/Statement.h>
#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

using namespace lol::e2e;
using namespace std::chrono_literals;

namespace {

ScriptedModel two_turns() {
    ScriptedModel model{"claude-e2e-1"};
    model.main({
        {Say{"first answer\nChanged: nothing.\nVerified: nothing to run.\nDeferred: "
             "nothing.\nNext: nothing."}},
        {Say{"answer after resume\nChanged: nothing.\nVerified: nothing to run.\nDeferred: "
             "nothing.\nNext: nothing."}},
    });
    model.judge({ScriptedModel::met()});
    return model;
}

std::size_t count(std::string_view text, std::string_view needle) {
    std::size_t n = 0;
    for (auto at = text.find(needle); at != std::string_view::npos;
         at = text.find(needle, at + needle.size())) {
        ++n;
    }
    return n;
}

// Two finished sessions in `repo`: OLDER-GOAL, then NEWER-GOAL.
void two_sessions(const LolWorld& world, const FixtureRepo& repo) {
    for (const auto* goal : {"OLDER-GOAL say hello", "NEWER-GOAL say hello"}) {
        const auto ran = world.run(repo.root(), {"-p", goal});
        REQUIRE(ran.has_value());
        INFO(show(*ran));
        REQUIRE(ran->exit.code == 0);
    }
}

struct Stored {
    lol::store::Session session;
    std::vector<lol::store::StoredMessage> messages;
};

// The newest session, as lol.db holds it.
Stored newest(const LolWorld& world) {
    auto db = lol::store::Db::open(world.home() / ".lol" / "lol.db");
    REQUIRE(db.has_value());
    const auto scopes = lol::store::sessions::scopes(*db);
    REQUIRE(scopes.has_value());
    REQUIRE(scopes->size() == 1);
    const auto recent = lol::store::sessions::latest(*db, scopes->front());
    REQUIRE(recent.has_value());
    REQUIRE_FALSE(recent->empty());
    auto messages = lol::store::messages::list(*db, recent->front().id);
    REQUIRE(messages.has_value());
    return Stored{.session = recent->front(), .messages = std::move(*messages)};
}

std::vector<lol::store::StoredMessage> stored_messages(const LolWorld& world) {
    return newest(world).messages;
}

// The ids lol.db holds, used or not, oldest first.
std::vector<std::int64_t> rows(const LolWorld& world) {
    auto db = lol::store::Db::open(world.home() / ".lol" / "lol.db");
    REQUIRE(db.has_value());
    SQLite::Statement q(db->raw(), "SELECT id FROM sessions ORDER BY id");
    std::vector<std::int64_t> ids;
    while (q.executeStep()) {
        ids.push_back(q.getColumn(0).getInt64());
    }
    return ids;
}

// A lol started a day later: its daily maintenance leaves of the sessions only `kept` and its own.
void a_day_later_only(Repl& repl, std::size_t kept) {
    {
        auto db = lol::store::Db::open(repl.world().home() / ".lol" / "lol.db");
        REQUIRE(db.has_value());
        REQUIRE(lol::store::kv::set(*db, "maintenance_at", "0"));
        // The job's own stamp too: a lol before this one that lived long enough has set it.
        REQUIRE(lol::store::kv::set(*db, "maintenance_at.sessions", "0"));
    }
    repl.start();
    CHECK(repl.reads_until(20s, [&] { return rows(repl.world()).size() == kept + 1; }));
    REQUIRE(repl.quit());
}

// Does `lol -c` go on with the conversation that OLD-GOAL started?
void check_continues_old_goal(Repl& repl) {
    const auto again = repl.world().run(repl.root(), {"-c", "-p", "LATER-LINE go on"});
    REQUIRE(again.has_value());
    INFO(show(*again));
    CHECK(again->exit.code == 0);
    const auto asked = repl.asked();
    CHECK(std::ranges::any_of(asked, [](const std::string& body) {
        return body.contains("LATER-LINE") && body.contains("OLD-GOAL");
    }));
}

void old_goal(Repl& repl) {
    const auto ran = repl.world().run(repl.root(), {"-p", "OLD-GOAL say hello"});
    REQUIRE(ran.has_value());
    INFO(show(*ran));
    REQUIRE(ran->exit.code == 0);
}

} // namespace

TEST_CASE("e2e: Esc in the lol -r picker exits 2 and starts no session", "[e2e]") {
    const auto model = two_turns();
    auto provider = FakeProvider::start(model.responder());
    REQUIRE(provider.has_value());
    auto repo = FixtureRepo::create("calc", {.with_origin = false});
    REQUIRE(repo.has_value());
    const LolWorld world{(*provider)->base_url()};
    two_sessions(world, *repo);

    auto lol = world.start(repo->root(), {"-r"}, /*pty=*/true);
    REQUIRE(lol.has_value());
    const bool shown = lol->wait_for_output("OLDER-GOAL", 60s);
    INFO(lol->out());
    REQUIRE(shown);
    REQUIRE(lol->write("\x1b"));
    const auto exit = lol->wait(10s);
    REQUIRE(exit.has_value());
    CHECK(exit.value_or(Exit{}).code == 2);

    // Without a terminal the same flag lists the choices: still the two, newest first.
    const auto listed = world.run(repo->root(), {"-r", "-p", "go on"});
    REQUIRE(listed.has_value());
    INFO(show(*listed));
    CHECK(listed->exit.code == 2);
    CHECK(listed->err.contains("2 sessions here"));
    CHECK(listed->err.contains("1  NEWER-GOAL"));
    CHECK(listed->err.contains("2  OLDER-GOAL"));
    CHECK(listed->err.contains("lol -r <n>"));
}

TEST_CASE("e2e: lol -r on a terminal picks a session, newest first, and resumes it", "[e2e]") {
    const auto model = two_turns();
    auto provider = FakeProvider::start(model.responder());
    REQUIRE(provider.has_value());
    auto repo = FixtureRepo::create("calc", {.with_origin = false});
    REQUIRE(repo.has_value());
    const LolWorld world{(*provider)->base_url()};
    two_sessions(world, *repo);

    auto lol = world.start(repo->root(), {"-r"}, /*pty=*/true);
    REQUIRE(lol.has_value());
    const bool shown = lol->wait_for_output("OLDER-GOAL", 60s);
    INFO(lol->out());
    REQUIRE(shown);
    CHECK(lol->out().find("NEWER-GOAL") < lol->out().find("OLDER-GOAL"));
    REQUIRE(lol->write("\x1b[B\r")); // down to the older one, Enter
    REQUIRE(lol->wait_for_output("lol · ", 30s));
    // Two more prompt marks after the banner (the Screen's, then the editor's own): the editor
    // owns the tty now. The picker draws the same mark, so count from the banner on.
    const auto drawn =
        count(std::string_view{lol->out()}.substr(0, lol->out().find("lol · ")), "❯");
    REQUIRE(lol->wait_for_output("❯", 30s, drawn + 2));
    const auto before = (*provider)->requests().size();
    REQUIRE(lol->write("RESUMED-LINE go on\r"));
    const bool answered = lol->wait_for_output("answer after resume", 30s);
    INFO(lol->out());
    CHECK(answered);

    bool continued = false;
    const auto requests = (*provider)->requests();
    for (std::size_t i = before; i < requests.size(); ++i) {
        const auto& body = requests[i].body;
        CHECK_FALSE(body.contains("NEWER-GOAL"));
        continued = continued || (body.contains("OLDER-GOAL") && body.contains("RESUMED-LINE"));
    }
    CHECK(continued);
    const auto exit = quit(*lol);
    REQUIRE(exit.has_value());
    CHECK(exit.value_or(Exit{}).code == 0);
}

TEST_CASE("e2e: lol -r and /resume say how far a run that stopped had got", "[e2e]") {
    Repl repl{two_turns()};
    two_sessions(repl.world(), repl.repo());
    const auto plan = repl.root() / "docs/plans/2026/12/28/101-backups";
    std::filesystem::create_directories(plan);
    std::ofstream{plan / "status.yml"} << "status: in_progress\n";
    {
        auto db = lol::store::Db::open(repl.world().home() / ".lol" / "lol.db");
        REQUIRE(db.has_value());
        const auto older = rows(repl.world()).front();
        REQUIRE(lol::store::sessions::set_status(*db, older, "stopped: needs input"));
        REQUIRE(lol::store::sessions::set_run(
            *db,
            older,
            R"({"run":{"goal":"OLDER-GOAL","plan":{"dir":"docs/plans/2026/12/28/101-backups"},)"
            R"("prs":[{"number":7,"state":"merged"},{"number":8,"state":"open"}]},)"
            R"("todo":[{"text":"a","status":"done"},{"text":"b","status":"in_progress"},)"
            R"({"text":"c","status":"pending"},{"text":"d","status":"dropped"}]})"));
    }
    const auto check_rows = [&repl] {
        REQUIRE(repl.shows(" tok · PRs 1/2 · 101-backups"));
        const auto shown = repl.rows();
        const auto older = shown.rfind("OLDER-GOAL say hello");
        REQUIRE(older != std::string::npos);
        const auto row = shown.substr(older, shown.find('\n', older) - older);
        INFO(shown);
        CHECK(row.contains("  stopped: needs input · 1/3 · "));
        // The finished one says no more than that.
        const auto newer = shown.rfind("NEWER-GOAL say hello");
        REQUIRE(newer != std::string::npos);
        CHECK(shown.substr(newer, shown.find('\n', newer) - newer).contains("  done · "));
    };
    repl.launch({"-r"}, "");
    check_rows();
    repl.press("\x1b");
    CHECK(repl.left());

    repl.start();
    repl.mark();
    repl.type("/resume");
    check_rows();
    repl.esc();
    REQUIRE(repl.shows("nothing picked"));
    REQUIRE(repl.quit());
}

TEST_CASE("e2e: lol -c shows how the last line ended, not the one before", "[e2e]") {
    // Failure first: a line whose first request failed left the report before it as its own.
    ScriptedModel model{"claude-e2e-1"};
    model.main({{Say{"THE-FIRST-ANSWER"}}});
    model.refuses_once(1, "REFUSED-FOR-GOOD");
    Repl repl{model};
    repl.start();
    repl.type("first line");
    REQUIRE(repl.done());
    repl.mark();
    repl.type("second line");
    REQUIRE(repl.shows("REFUSED-FOR-GOOD"));
    REQUIRE(repl.quit());
    repl.start({"-c"});
    CHECK(repl.shows("REFUSED-FOR-GOOD"));
    CHECK_FALSE(repl.rows().contains("THE-FIRST-ANSWER"));
    REQUIRE(repl.quit());
}

TEST_CASE("e2e: what follows a /compact is there after a resume", "[e2e]") {
    ScriptedModel model{"claude-e2e-1"};
    const ScriptedModel::Turn turn{Say{"an answer\nChanged: nothing.\nVerified: nothing to "
                                       "run.\nDeferred: nothing.\nNext: nothing."}};
    model.main(std::vector<ScriptedModel::Turn>(8, turn));
    model.judge({ScriptedModel::met()});
    Repl repl{model};
    repl.start();
    const auto say = [&repl](std::string_view line) {
        repl.mark();
        repl.type(line);
        REQUIRE(repl.done()); // /compact wants it idle
    };
    say("FIRST-LINE go");
    say("SECOND-LINE go");
    say("THIRD-LINE go");
    repl.mark();
    repl.type("/compact");
    REQUIRE(repl.shows("compacted"));
    say("AFTER-COMPACT go");
    REQUIRE(repl.quit());

    const auto resumed = repl.world().run(repl.root(), {"-c", "-p", "RESUMED go"});
    REQUIRE(resumed.has_value());
    INFO(show(*resumed));
    CHECK(std::ranges::any_of(repl.asked(), [](const std::string& body) {
        return body.contains("RESUMED go") && body.contains("AFTER-COMPACT go") &&
               body.contains("Summary of the session so far");
    }));
}

TEST_CASE("e2e: a line that joined an unanswered one is there after a resume", "[e2e]") {
    ScriptedModel model{"claude-e2e-1"};
    const ScriptedModel::Turn turn{Say{"an answer\nChanged: nothing.\nVerified: nothing to "
                                       "run.\nDeferred: nothing.\nNext: nothing."}};
    model.main({turn, turn});
    model.judge({ScriptedModel::met()});
    // The first line gets no answer (a 400 is not retried), as after an Esc mid-stream.
    auto provider = FakeProvider::start([answer = model.responder()](const HttpRequest& request) {
        if (request.body.contains("UNANSWERED-LINE") && !request.body.contains("JOINED-LINE")) {
            return HttpResponse{
                .status = 400,
                .content_type = "application/json",
                .body =
                    R"({"type":"error","error":{"type":"invalid_request_error","message":"no"}})",
                .event_gap = {}};
        }
        return answer(request);
    });
    REQUIRE(provider.has_value());
    auto repo = FixtureRepo::create("calc", {.with_origin = false});
    REQUIRE(repo.has_value());
    const LolWorld world{(*provider)->base_url()};

    const auto failed = world.run(repo->root(), {"-p", "UNANSWERED-LINE go"});
    REQUIRE(failed.has_value());
    INFO(show(*failed));
    CHECK(failed->exit.code == 2); // the provider refused, the work did not fail
    const auto unanswered = stored_messages(world);
    REQUIRE(unanswered.size() == 1);
    const auto joined = world.run(repo->root(), {"-c", "-p", "JOINED-LINE go"});
    REQUIRE(joined.has_value());
    INFO(show(*joined));
    CHECK(joined->exit.code == 0);
    // Its row was updated in place: a rewrite of the history would have created it again.
    const auto answered = stored_messages(world);
    REQUIRE(answered.size() == 2);
    CHECK(answered[0].content_json.contains("JOINED-LINE"));
    CHECK(answered[0].id == unanswered[0].id);
    CHECK(answered[0].created_at == unanswered[0].created_at);

    const auto before = (*provider)->requests().size();
    const auto resumed = world.run(repo->root(), {"-c", "-p", "RESUMED go"});
    REQUIRE(resumed.has_value());
    bool whole = false;
    const auto requests = (*provider)->requests();
    for (std::size_t i = before; i < requests.size(); ++i) {
        const auto& body = requests[i].body;
        whole = whole || (body.contains("RESUMED go") && body.contains("JOINED-LINE go"));
    }
    CHECK(whole);
}

TEST_CASE("e2e: lol -c goes on with the session's model when no provider lists its models",
          "[e2e]") {
    const auto model = two_turns();
    const auto listing = std::make_shared<std::atomic<bool>>(true);
    auto provider = FakeProvider::start([answer = model.responder(),
                                         listing](const HttpRequest& request) {
        if (request.method == "GET" && !*listing) {
            return HttpResponse{
                .status = 404, .content_type = "text/plain", .body = "no list", .event_gap = {}};
        }
        return answer(request);
    });
    REQUIRE(provider.has_value());
    auto repo = FixtureRepo::create("calc", {.with_origin = false});
    REQUIRE(repo.has_value());
    const LolWorld world{(*provider)->base_url()};
    const auto first =
        world.run(repo->root(), {"-m", "env.anthropic/claude-e2e-1", "-p", "say hello"});
    REQUIRE(first.has_value());
    INFO(show(*first));
    REQUIRE(first->exit.code == 0);

    *listing = false;
    const auto resumed = world.run(repo->root(), {"-c", "-p", "go on"});
    REQUIRE(resumed.has_value());
    INFO(show(*resumed));
    CHECK(resumed->exit.code == 0);
    CHECK(resumed->out.contains("answer after resume"));
}

TEST_CASE("e2e: a key cut by the title's length limit leaves no part of it in lol.db", "[e2e]") {
    const auto model = two_turns();
    auto provider = FakeProvider::start(model.responder());
    REQUIRE(provider.has_value());
    auto repo = FixtureRepo::create("calc", {.with_origin = false});
    REQUIRE(repo.has_value());
    const LolWorld world{(*provider)->base_url()};
    const std::string key = "e2e-not-a-real-key"; // LolWorld's ANTHROPIC_API_KEY
    const auto ran = world.run(repo->root(), {"-p", std::string(69, 'a') + " " + key});
    REQUIRE(ran.has_value());
    INFO(show(*ran));
    REQUIRE(ran->exit.code == 0);
    const auto title = newest(world).session.title;
    INFO(title);
    CHECK(title.starts_with("aaaa"));
    CHECK_FALSE(title.contains("e2e-"));
}

TEST_CASE("e2e: opening lol and leaving without a word costs no conversation", "[e2e]") {
    Repl repl{two_turns()};
    old_goal(repl);
    const auto before = rows(repl.world());
    REQUIRE(before.size() == 1);
    for (int i = 0; i < 4; ++i) {
        repl.start();
        REQUIRE(repl.quit());
        CHECK(rows(repl.world()) == before);
    }
    check_continues_old_goal(repl);
}

TEST_CASE("e2e: /clear and then /exit leaves only the conversation before it", "[e2e]") {
    Repl repl{two_turns()};
    repl.start();
    repl.type("OLD-GOAL say hello");
    REQUIRE(repl.done());
    repl.mark();
    repl.type("/clear");
    REQUIRE(repl.shows("· session "));
    REQUIRE(repl.quit());
    CHECK(rows(repl.world()).size() == 1);
    check_continues_old_goal(repl);
}

TEST_CASE("e2e: a lol killed before its first line leaves nothing that counts", "[e2e]") {
    Repl repl{two_turns()};
    old_goal(repl);
    const auto before = rows(repl.world());
    repl.start();
    REQUIRE(rows(repl.world()).size() == 2);
    repl.kill();
    check_continues_old_goal(repl);
    a_day_later_only(repl, before.size());
    CHECK(rows(repl.world()) == before);
}

TEST_CASE("e2e: the empty sessions of an earlier lol neither resume nor count", "[e2e]") {
    Repl repl{two_turns()};
    old_goal(repl);
    const auto before = rows(repl.world());
    {
        auto db = lol::store::Db::open(repl.world().home() / ".lol" / "lol.db");
        REQUIRE(db.has_value());
        for (int i = 0; i < 4; ++i) { // newer than the conversation, each in the same repo
            REQUIRE(db->exec("INSERT INTO sessions (cwd, repo_root, scope, model, created_at,"
                             " updated_at) SELECT cwd, repo_root, scope, model, created_at + 1,"
                             " updated_at + 1 FROM sessions ORDER BY id LIMIT 1"));
        }
    }
    check_continues_old_goal(repl);
    a_day_later_only(repl, before.size());
    CHECK(rows(repl.world()) == before);
}

TEST_CASE("e2e: lol -c on a model its provider lists no more goes on with the default, said once",
          "[e2e]") {
    auto model = two_turns();
    model.also_lists("claude-e2e-old");
    const auto removed = std::make_shared<std::atomic<bool>>(false);
    auto provider =
        FakeProvider::start([answer = model.responder(), removed](const HttpRequest& request) {
            auto response = answer(request);
            if (request.method == "GET" && *removed) {
                for (auto at = response.body.find("claude-e2e-old"); at != std::string::npos;
                     at = response.body.find("claude-e2e-old")) {
                    response.body.replace(
                        at, std::string_view{"claude-e2e-old"}.size(), "claude-e2e-new");
                }
            }
            return response;
        });
    REQUIRE(provider.has_value());
    auto repo = FixtureRepo::create("calc", {.with_origin = false});
    REQUIRE(repo.has_value());
    const LolWorld world{(*provider)->base_url()};
    const auto first =
        world.run(repo->root(), {"-m", "env.anthropic/claude-e2e-old", "-p", "say hello"});
    REQUIRE(first.has_value());
    INFO(show(*first));
    REQUIRE(first->exit.code == 0);

    *removed = true;
    {
        // The model lists are cached for hours: as when it was retired days ago, none is left.
        auto db = lol::store::Db::open(world.home() / ".lol" / "lol.db");
        REQUIRE(db.has_value());
        SQLite::Statement forget(db->raw(),
                                 "DELETE FROM kv WHERE key LIKE 'catalog:%' OR key LIKE "
                                 "'enriched:%' OR key LIKE 'relisted:%'");
        (void)forget.exec();
    }
    const auto resumed = world.run(repo->root(), {"-c", "-p", "go on"});
    REQUIRE(resumed.has_value());
    INFO(show(*resumed));
    CHECK(resumed->exit.code == 0);
    CHECK(resumed->err.contains("claude-e2e-old is no longer listed"));
    CHECK(resumed->out.contains("answer after resume"));
    const auto requests = (*provider)->requests();
    REQUIRE_FALSE(requests.empty());
    CHECK_FALSE(requests.back().body.contains("claude-e2e-old"));
}

TEST_CASE("e2e: a project directory that was renamed keeps its sessions and typed lines", "[e2e]") {
    const auto model = two_turns();
    const auto provider = FakeProvider::start(model.responder());
    REQUIRE(provider.has_value());
    const auto repo = FixtureRepo::create("calc", {});
    REQUIRE(repo.has_value());
    const LolWorld world{(*provider)->base_url()};
    const auto first = world.run(repo->root(), {"-p", "OLDER-GOAL say hello"});
    REQUIRE(first.has_value());
    INFO(show(*first));
    REQUIRE(first->exit.code == 0);

    const auto renamed = repo->root().parent_path() / "renamed";
    std::filesystem::rename(repo->root(), renamed);
    const auto again = world.run(renamed, {"-c", "-p", "go on"});
    REQUIRE(again.has_value());
    INFO(show(*again));
    INFO(model.misses_text());
    CHECK(again->exit.code == 0);
    CHECK(again->err.contains("was " + repo->root().string()));
    const auto note = "The working directory was " + repo->root().string();
    CHECK(std::ranges::any_of((*provider)->requests(), [&note](const HttpRequest& asked) {
        return asked.body.contains(note) && asked.body.contains("OLDER-GOAL");
    }));
    auto db = lol::store::Db::open(world.home() / ".lol" / "lol.db").value();
    const auto moved = lol::store::sessions::latest(db, renamed.string()).value();
    REQUIRE(moved.size() == 1);
    CHECK(moved.at(0).repo_root == renamed.string());
    CHECK(lol::store::sessions::latest(db, repo->root().string()).value().empty());
}

TEST_CASE("e2e: the sessions of a directory that is gone are named, and come by their number",
          "[e2e]") {
    const auto model = two_turns();
    const auto provider = FakeProvider::start(model.responder());
    REQUIRE(provider.has_value());
    const auto repo = FixtureRepo::create("calc", {});
    REQUIRE(repo.has_value());
    const LolWorld world{(*provider)->base_url()};
    const auto first = world.run(repo->root(), {"-p", "OLDER-GOAL say hello"});
    REQUIRE(first.has_value());
    INFO(show(*first));
    REQUIRE(first->exit.code == 0);
    {
        // As a lol before v1.21 left it: nothing says which directory that was.
        auto db = lol::store::Db::open(world.home() / ".lol" / "lol.db").value();
        REQUIRE(db.exec("DELETE FROM kv WHERE key LIKE 'place:%'"));
    }
    const auto renamed = repo->root().parent_path() / "renamed";
    std::filesystem::rename(repo->root(), renamed);

    const auto none = world.run(renamed, {"-c", "-p", "go on"});
    REQUIRE(none.has_value());
    INFO(show(*none));
    CHECK(none->exit.code == 2);
    CHECK(none->err.contains("no session to resume here"));
    CHECK(none->err.contains("OLDER-GOAL"));
    CHECK(none->err.contains(repo->root().string()));
    CHECK(none->err.contains("lol --resume=id:1"));

    const auto named = world.run(renamed, {"--resume=id:1", "-p", "go on"});
    REQUIRE(named.has_value());
    INFO(show(*named));
    INFO(model.misses_text());
    CHECK(named->exit.code == 0);
    CHECK((*provider)->requests().back().body.contains("OLDER-GOAL"));
    auto db = lol::store::Db::open(world.home() / ".lol" / "lol.db").value();
    CHECK(lol::store::sessions::latest(db, renamed.string()).value().size() == 1);
}
