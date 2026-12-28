// What a row of `/resume` and `lol -r` says of a session, from its row in lol.db.
#include "lol/app/repl_desk.hpp"
#include "lol/app/unfinished.hpp"
#include "lol/store/session_lock.hpp"
#include "lol/store/sessions.hpp"
#include "lol/tools/state.hpp"
#include "lol/ui/picker.hpp"

#include "support/temp_dir.hpp"

#include <catch2/catch_test_macros.hpp>

#include <chrono>
#include <filesystem>
#include <format>
#include <fstream>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

using namespace lol;
using namespace lol::app;
using namespace std::chrono_literals;

namespace {

constexpr store::TimePoint kNow{std::chrono::seconds{1'790'000'000}};

store::Session stored(std::string run_json, std::string status = "stopped") {
    store::Session s;
    s.title = "/feature backups";
    s.model = "p/m";
    s.updated_at = kNow - 12min;
    s.status = std::move(status);
    s.tokens = {.in = 1'000, .out = 200, .cached = 30};
    s.tokens_subs = 4;
    s.run_json = std::move(run_json);
    return s;
}

// `locks`: read for a session at work alone.
std::string row_of(const store::Session& session, const std::filesystem::path& locks = {}) {
    return ui::resume_rows(std::vector{summary_of(session, kNow, locks)}, 160).at(0);
}

// A checkout with the plan `101-backups` in it.
class Checkout {
public:
    Checkout() {
        std::filesystem::create_directories(dir_.path() / kPlan / "findings");
        std::ofstream{dir_.path() / kPlan / "status.yml"} << "status: in_progress\n";
    }

    [[nodiscard]] store::Session session(const WorkState& state) const {
        auto s = stored(to_json(state));
        s.repo_root = dir_.path().string();
        s.cwd = s.repo_root;
        return s;
    }

    static constexpr std::string_view kPlan = "docs/plans/2026/12/28/101-backups";

private:
    test::TempDir dir_;
};

std::vector<tools::TodoItem> todo(int done, int open, int dropped) {
    std::vector<tools::TodoItem> items;
    const auto add = [&items](int count, tools::TodoStatus status) {
        for (int i = 0; i < count; ++i) {
            items.push_back({.text = "item", .status = status});
        }
    };
    add(done, tools::TodoStatus::done);
    add(open, tools::TodoStatus::pending);
    add(dropped, tools::TodoStatus::dropped);
    return items;
}

} // namespace

TEST_CASE("app: a /resume row of a record that does not parse is how it was without one", "[app]") {
    const auto plain =
        "12 min ago    /feature backups" + std::string(16, ' ') + "stopped · 1.2k tok";
    // None, a torn one, and shapes of a lol that keeps them another way.
    for (const std::string_view run_json :
         {"",
          "{\"run\":{\"goal\":\"x\",\"todo\":[",
          "[]",
          "{}",
          R"({"run":"x","todo":{"items":3}})",
          R"({"run":{"goal":"x","prs":"2/3","plan":"101"},"todo":[1,"two",null]})",
          R"({"run":{"goal":"x","prs":[7,{"number":"8"}],"plan":{"dir":101}},"todo":null})"}) {
        INFO(run_json);
        CHECK(row_of(stored(std::string{run_json})) == plain);
    }
}

TEST_CASE("app: a /resume row says how far an unfinished run got", "[app]") {
    const Checkout checkout;
    Unfinished run;
    run.goal = "backups";
    run.plan.dir = Checkout::kPlan;
    run.prs = {{.number = 7, .state = "merged"},
               {.number = 8, .state = "merged"},
               {.number = 9, .state = "open"},
               {.number = 3}}; // only reviewed: not the run's
    WorkState state;
    state.run = run;
    state.todo = todo(7, 5, 2);
    CHECK(row_of(checkout.session(state))
              .ends_with("  stopped · 7/12 · 1.2k tok · PRs 2/3 · 101-backups"));

    // Nothing of what is not there: no `0/0`.
    run.plan.dir.clear();
    run.prs.clear();
    state.run = run;
    state.todo.clear();
    CHECK(row_of(checkout.session(state)).ends_with("  stopped · 1.2k tok"));
}

TEST_CASE("app: a /resume row names the plan, whichever file of it the run wrote first", "[app]") {
    const Checkout checkout;
    Unfinished run;
    run.goal = "backups";
    run.plan.dir = std::format("{}/findings", Checkout::kPlan);
    WorkState state;
    state.run = run;
    CHECK(row_of(checkout.session(state)).ends_with("  stopped · 1.2k tok · 101-backups"));

    // Nor did a run write the plan that it was given.
    run.plan.dir.clear();
    run.goal = std::format("/feature {}/", Checkout::kPlan);
    state.run = run;
    CHECK(row_of(checkout.session(state)).ends_with("  stopped · 1.2k tok · 101-backups"));

    // One that is not in the checkout any more is not named.
    auto gone = checkout.session(state);
    gone.repo_root += "/gone";
    gone.cwd = gone.repo_root;
    CHECK(row_of(gone).ends_with("  stopped · 1.2k tok"));
}

TEST_CASE("app: a /resume row of a finished session names what it left open, else nothing",
          "[app]") {
    WorkState state;
    state.todo = todo(5, 2, 0);
    CHECK(row_of(stored(to_json(state), "done")).ends_with("  done · 5/7 · 1.2k tok"));
    state.todo = todo(7, 0, 1);
    CHECK(row_of(stored(to_json(state), "done")).ends_with("  done · 1.2k tok"));
    CHECK(row_of(stored(to_json(state), "paused")).ends_with("  paused · 7/7 · 1.2k tok"));
}

TEST_CASE("app: a /resume row tells a session that was cut off from one at work", "[app]") {
    const test::TempDir dir;
    const auto locks = dir.path() / "locks";
    auto session = stored("", "active");
    session.id = 83;
    CHECK(row_of(session, locks).ends_with("  stopped: cut off · 1.2k tok"));
    {
        const auto window = store::SessionLock::acquire(locks, 83);
        REQUIRE(window.has_value());
        CHECK(row_of(session, locks).ends_with("  active · 1.2k tok"));
    }
    CHECK(row_of(session, locks).ends_with("  stopped: cut off · 1.2k tok"));
    // Another one that is held says nothing of this one, nor does a lock of how it ended.
    const auto other = store::SessionLock::acquire(locks, 84);
    REQUIRE(other.has_value());
    CHECK(row_of(session, locks).ends_with("  stopped: cut off · 1.2k tok"));
    session.id = 84;
    session.status = "paused";
    CHECK(row_of(session, locks).ends_with("  paused · 1.2k tok"));
}

TEST_CASE("app: a /resume row reads what another lol wrote as far as it knows it", "[app]") {
    // Fields of a newer one beside those of today, and states no lol has yet.
    CHECK(row_of(stored(R"({"v":9,"run":{"goal":"x","phase":"ship","plan":{"dir":"",)"
                        R"("lead":1},"prs":[{"number":7,"state":"queued"},{"number":8,)"
                        R"("state":"merged"}]},"todo":[{"text":"a","status":"done"},)"
                        R"({"text":"b","status":"blocked"}]})"))
              .ends_with("  stopped · 1/2 · 1.2k tok · PRs 1/2"));
    // An older one, without a plan and PRs; an item that does not say how it stands is open.
    CHECK(
        row_of(stored(R"({"run":{"goal":"x"},"todo":[{"text":"a","status":"done"},{"text":"b"}]})"))
            .ends_with("  stopped · 1/2 · 1.2k tok"));
}
