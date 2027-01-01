// What ends a run, and what must not go on after it: background agents after a failure, an Esc or
// the cap, what the user had queued, the escape codes a model writes.
#include "lol/app/unfinished.hpp"
#include "lol/store/db.hpp"
#include "lol/store/session_lock.hpp"
#include "lol/store/sessions.hpp"
#include "lol/ui/text.hpp"

#include "support/repl.hpp"
#include <signal.h> // NOLINT(modernize-deprecated-headers): kill(2)
#include <sys/stat.h>

#include <boost/regex.hpp>
#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <filesystem>
#include <format>
#include <fstream>
#include <string>
#include <string_view>

using namespace lol::e2e;
using namespace std::chrono_literals;

namespace {

constexpr const char* kModel = "claude-e2e-1";

// `task` for a worker that works on beside main.
Call background(const char* id, std::string_view marker) {
    return Call{
        id,
        "task",
        std::format(R"({{"role":"worker","prompt":"{}","why":"test","background":true}})", marker)};
}

bool ends(const std::filesystem::path& pid_file) {
    pid_t pid = 0;
    std::ifstream(pid_file) >> pid;
    return pid > 1 && within(20s, [pid] { return ::kill(pid, 0) != 0; });
}

// A `git`, first on lol's PATH, whose next `diff` waits: the one lol takes before a run starts.
class SlowGit {
public:
    explicit SlowGit(Repl& repl) : dir_(repl.world().home() / "slow-git") {
        std::filesystem::create_directories(dir_);
        REQUIRE(::mkfifo((dir_ / "go").c_str(), 0600) == 0);
        std::ofstream(dir_ / "git")
            << std::format("#!/bin/sh\n"
                           "case \" $* \" in *' diff '*)\n" // `git -c … diff` too
                           "  if rm '{0}/hold' 2>/dev/null; then\n"
                           "    touch '{0}/held'; read -r go < '{0}/go'\n"
                           "  fi ;;\n"
                           "esac\n"
                           "exec /usr/bin/git \"$@\"\n",
                           dir_.string());
        std::filesystem::permissions(dir_ / "git", std::filesystem::perms::owner_all);
        repl.world().path_first(dir_);
    }

    void hold_next() const { std::ofstream(dir_ / "hold") << ""; }

    [[nodiscard]] bool held(Repl& repl) const {
        return repl.reads_until(60s, [&] { return std::filesystem::exists(dir_ / "held"); });
    }

    void release() const { REQUIRE(release_fifo(dir_ / "go")); }

private:
    std::filesystem::path dir_;
};

lol::store::Db open_db(Repl& repl) {
    auto db = lol::store::Db::open(repl.world().home() / ".lol" / "lol.db");
    REQUIRE(db.has_value());
    return std::move(*db);
}

} // namespace

TEST_CASE("e2e: Esc right after Enter keeps the goal and its files for the next line", "[e2e]") {
    ScriptedModel model{kModel};
    // The request goes out beside git, so the Esc may come after the first answer.
    model.main({{Say{report("first")}}, {Say{report("went on")}}});
    model.judge({ScriptedModel::met()});
    Repl repl{model};
    const SlowGit git{repl};
    std::ofstream(repl.root() / "notes.txt") << "NOTE-CONTENT\n";
    repl.start();
    git.hold_next();
    repl.type("/goal THE-GOAL as in @notes.txt");
    REQUIRE(git.held(repl)); // lol still records the checkout; the request goes out beside it
    repl.esc();
    git.release();
    REQUIRE(repl.shows("⏸ paused · THE-GOAL"));
    repl.type("NEXT-LINE");
    REQUIRE(repl.shows("judge: met"));
    CHECK(repl.asked_with("NOTE-CONTENT") > 0);
    CHECK(repl.quit());
}

TEST_CASE("e2e: Esc while a command's template is prepared keeps its run for the next line",
          "[e2e]") {
    ScriptedModel model{kModel};
    model.main({{Say{report("went on")}}});
    model.judge({ScriptedModel::met()});
    Repl repl{model};
    const Gate here{repl.root(), "prep"};
    std::filesystem::create_directories(repl.root() / ".claude" / "commands");
    std::ofstream(repl.root() / ".claude" / "commands" / "slow.md")
        << "THE-TASK !`" << here.command() << "`\n";
    repl.start();
    repl.type("/slow");
    REQUIRE(repl.reaches(here));
    repl.esc();
    here.open();
    REQUIRE(repl.shows("⏸ paused"));
    CHECK(repl.asked().empty());
    repl.type("NEXT-LINE");
    REQUIRE(repl.shows("went on"));
    CHECK(repl.asked_with("THE-TASK") > 0);
    CHECK(repl.quit());
}

TEST_CASE("e2e: lol says so when the goal of an early Esc could not be saved", "[e2e]") {
    ScriptedModel model{kModel};
    Repl repl{model};
    const Gate here{repl.root(), "prep"};
    std::filesystem::create_directories(repl.root() / ".claude" / "commands");
    std::ofstream(repl.root() / ".claude" / "commands" / "slow.md")
        << "THE-TASK !`" << here.command() << "`\n";
    repl.start();
    auto db = open_db(repl);
    REQUIRE(db.exec("CREATE TRIGGER full BEFORE INSERT ON messages "
                    "BEGIN SELECT RAISE(ABORT, 'disk full'); END"));
    repl.type("/slow");
    REQUIRE(repl.reaches(here));
    repl.esc();
    here.open();
    CHECK(repl.shows("could not be saved"));
    CHECK(repl.shows("⏸ paused"));
    CHECK(repl.quit());
}

TEST_CASE("e2e: lol says once that a session is not saved, and once that it is again", "[e2e]") {
    // Hours of work went on with nothing stored and not a word, until the run was over.
    ScriptedModel model{kModel};
    const Gate gate{"", "step"};
    model.main({{Call{"t0", "bash", R"({"command":"echo one"})"}},
                {Call{"t1", "bash", R"({"command":"echo two"})"}},
                {Call{"t2", "bash", gate.bash()}},
                {Call{"t3", "bash", R"({"command":"echo four"})"}},
                {Say{report("THE-END")}}});
    model.judge({ScriptedModel::met()});
    Repl repl{model};
    const Gate here{repl.root(), "step"};
    repl.start();
    auto db = open_db(repl);
    REQUIRE(db.exec("CREATE TRIGGER full BEFORE INSERT ON messages "
                    "BEGIN SELECT RAISE(ABORT, 'disk full'); END"));
    repl.type("/goal THE-GOAL");
    REQUIRE(repl.reaches(here));
    CHECK(repl.shows("this session cannot be saved: "));
    REQUIRE(db.exec("DROP TRIGGER full"));
    here.open();
    REQUIRE(repl.done());
    CHECK(repl.shows("this session is saved again"));
    CHECK(repl.quit());
    const auto said = repl.rows();
    INFO(said);
    for (const std::string_view once : {"cannot be saved: ", "is saved again"}) {
        const auto at = said.find(once);
        REQUIRE(at != std::string::npos);
        CHECK(said.find(once, at + 1) == std::string::npos);
    }
    const auto stored = lol::store::messages::list(db, 1);
    REQUIRE(stored.has_value());
    CHECK(std::ranges::any_of(*stored,
                              [](const auto& m) { return m.content_json.contains("echo one"); }));
}

TEST_CASE("e2e: a summary that cannot be saved changes nothing", "[e2e]") {
    ScriptedModel model{kModel};
    model.main({{Say{report("first")}}, {Say{report("second")}}});
    model.judge({ScriptedModel::met()});
    Repl repl{model};
    repl.start({"FIRST-GOAL"});
    REQUIRE(repl.done());
    auto db = open_db(repl);
    REQUIRE(db.exec("CREATE TRIGGER full BEFORE INSERT ON messages "
                    "BEGIN SELECT RAISE(ABORT, 'disk full'); END"));
    repl.mark();
    repl.type("/compact");
    CHECK(repl.shows("/compact: the summary could not be saved"));
    REQUIRE(db.exec("DROP TRIGGER full"));
    repl.mark();
    repl.type("SECOND-GOAL");
    REQUIRE(repl.done());
    CHECK(std::ranges::any_of(repl.asked(), [](const std::string& body) {
        return body.contains("FIRST-GOAL") && body.contains("SECOND-GOAL");
    }));
    CHECK(repl.quit());
}

TEST_CASE("e2e: Esc before a run on news has started keeps the news for the next line", "[e2e]") {
    ScriptedModel model{kModel};
    model.main({{background("t0", "AGENT-A")}, {Say{report("went on")}}});
    model.refuses_once(1, "no such thing");
    const Gate gate{"", "agent"};
    model.agent("AGENT-A", {{Call{"a0", "bash", gate.bash()}}, {Say{"A-REPORT"}}});
    model.judge({ScriptedModel::met()});
    Repl repl{model};
    const SlowGit git{repl};
    const Gate here{repl.root(), "agent"};
    repl.start({"/goal go"});
    REQUIRE(repl.stopped());
    REQUIRE(repl.reaches(here));
    git.hold_next();
    here.open();
    REQUIRE(git.held(repl)); // the run on A's report
    repl.esc();
    git.release();
    REQUIRE(repl.shows("⏸ paused"));
    CHECK(repl.asked_with("A-REPORT") == 0);
    repl.type("go on");
    REQUIRE(repl.shows("judge: met"));
    CHECK(repl.asked_with("A-REPORT") > 0);
    CHECK(repl.quit());
}

TEST_CASE("e2e: a git that hangs does not hold up /exit", "[e2e]") {
    ScriptedModel model{kModel};
    Repl repl{model};
    const SlowGit git{repl};
    repl.start();
    git.hold_next();
    repl.type("go");
    REQUIRE(git.held(repl));
    CHECK(repl.quit()); // 10 s at most
}

TEST_CASE("e2e: Esc on the agents of a failed run pauses it for lol -c too", "[e2e]") {
    ScriptedModel model{kModel};
    model.main({{background("t0", "AGENT-A")}});
    model.refuses_once(1, "no such thing");
    const Gate gate{"", "agent"};
    model.agent("AGENT-A", {{Call{"a0", "bash", gate.bash()}}, {Say{"never said"}}});
    Repl repl{model};
    const Gate here{repl.root(), "agent"};
    repl.start({"/goal go"});
    REQUIRE(repl.stopped());
    REQUIRE(repl.reaches(here));
    const auto asked = repl.asked().size();
    repl.mark();
    repl.esc();
    CHECK(repl.shows("⏸ paused · go"));
    CHECK(repl.quit());
    repl.start({"-c"});
    CHECK(repl.shows("⏸ paused · go"));
    CHECK(repl.stays_quiet(asked));
    CHECK(repl.quit());
}

TEST_CASE("e2e: a file name never drives the terminal through Tab", "[e2e]") {
    Repl repl{ScriptedModel{kModel}};
    std::ofstream(repl.root() / "evil\x1b]52;c;U0VDUkVU\x07name") << "";
    std::ofstream(repl.root() / "evil-twin") << "";
    std::ofstream(repl.root() / "evil[id].tsx") << "";
    repl.start();
    REQUIRE(repl.shows("0 tok")); // the status line's first paint: Tab has its names by then
    repl.press("look at @evi\t");
    CHECK(repl.shows("evil[id].tsx")); // brackets are no markup
    CHECK(repl.shows("evil-twin"));
    repl.press("\t\t\t");
    repl.esc(); // the menu
    repl.esc(); // the text
    CHECK(repl.quit());
    CHECK_FALSE(repl.out().contains("\x1b]52")); // in all it ever wrote
    CHECK_FALSE(repl.out().contains("U0VDUkVU"));
}

TEST_CASE("e2e: a run whose end could not be saved is closed by the next save", "[e2e]") {
    ScriptedModel model{kModel};
    model.main({{Say{report("THE-END")}}});
    model.judge({ScriptedModel::met()});
    Repl repl{model};
    repl.start();
    auto db = open_db(repl);
    // As a full disk does, for a while.
    REQUIRE(db.exec("CREATE TRIGGER full BEFORE INSERT ON messages "
                    "WHEN NEW.content_json LIKE '%THE-END%' "
                    "BEGIN SELECT RAISE(ABORT, 'disk full'); END"));
    repl.type("/goal THE-GOAL");
    REQUIRE(repl.done());
    const auto before = lol::store::sessions::get(db, 1);
    REQUIRE(before.has_value());
    CHECK(before->run_json.contains("THE-GOAL"));
    REQUIRE(db.exec("DROP TRIGGER full"));
    repl.type("!echo hi"); // saves the messages, and with them that the run is over
    REQUIRE(repl.shows("(exit 0, "));
    CHECK(repl.reads_until(20s, [&] {
        const auto stored = lol::store::sessions::get(db, 1);
        return stored && stored->status == "done" && !stored->run_json.contains("THE-GOAL");
    }));
    CHECK(repl.quit());
}

TEST_CASE("e2e: lol says so when a line queued at /exit could not be kept", "[e2e]") {
    ScriptedModel model{kModel};
    const Gate gate{"", "step"};
    model.main({{Call{"t0", "bash", gate.bash()}}});
    Repl repl{model};
    const Gate here{repl.root(), "step"};
    repl.start({"go"});
    REQUIRE(repl.reaches(here));
    auto db = open_db(repl);
    for (const auto* on : {"INSERT", "UPDATE"}) {
        REQUIRE(db.exec(std::format("CREATE TRIGGER full_{0} BEFORE {0} ON messages "
                                    "BEGIN SELECT RAISE(ABORT, 'disk full'); END",
                                    on)));
    }
    repl.type("LEFT-LINE");
    REQUIRE(repl.shows("⧗ queued  LEFT-LINE"));
    repl.mark();
    CHECK(repl.quit());
    CHECK(repl.since().contains("not kept: LEFT-LINE"));
    CHECK_FALSE(repl.since().contains("kept for lol -c"));
}

TEST_CASE("e2e: a /resume that cannot open the session leaves the agents at work", "[e2e]") {
    ScriptedModel model{kModel};
    model.main({{background("t0", "AGENT-A")}, {Say{"HEARD-IT"}}});
    model.judge({ScriptedModel::met()});
    const Gate gate{"", "agent"};
    model.agent("AGENT-A", {{Call{"a0", "bash", gate.bash()}}, {Say{"A-REPORT"}}});
    Repl repl{model};
    repl.start();
    // Session 1 was used, or it would go with its lol.
    REQUIRE(open_db(repl).exec(R"(UPDATE sessions SET run_json = '{"todo":[]}')"));
    CHECK(repl.quit());
    model.refuses_once(1, "no such thing");
    const Gate here{repl.root(), "agent"};
    repl.start({"go"});
    REQUIRE(repl.stopped());
    REQUIRE(repl.reaches(here));
    const auto other =
        lol::store::SessionLock::acquire(repl.world().home() / ".lol" / "locks", 1); // a window
    REQUIRE(other.has_value());
    repl.mark();
    repl.type("/resume");
    CHECK(repl.shows("/resume: "));
    here.open();
    CHECK(repl.shows("HEARD-IT"));
    CHECK(repl.quit());
}

TEST_CASE("e2e: Esc after a failed run stops its background agents", "[e2e]") {
    ScriptedModel model{kModel};
    // Once more when it reads how its agent ended.
    model.main({{background("t0", "AGENT-A")}, {Say{report("went on")}}, {Say{report("read it")}}});
    model.refuses_once(1, "no such thing");
    const Gate gate{"", "agent"};
    model.agent("AGENT-A", {{Call{"a0", "bash", gate.bash()}}, {Say{"never said"}}});
    model.judge({ScriptedModel::met()});
    Repl repl{model};
    const Gate here{repl.root(), "agent"};
    repl.start({"/goal go"});
    REQUIRE(repl.shows("no such thing"));
    REQUIRE(repl.reaches(here));
    repl.mark();
    const auto asked = repl.asked().size();
    repl.esc();
    CHECK(repl.shows("stopped before it finished", 20s));
    CHECK(repl.stays_quiet(asked)); // its end is no reason to ask the model
    repl.type("go on");
    CHECK(repl.shows("judge: met"));
    CHECK(repl.quit());
}

TEST_CASE("e2e: --max-cost stops the background agents of a run that is over", "[e2e]") {
    ScriptedModel model{kModel};
    model.main({{background("t0", "AGENT-A"), background("t1", "AGENT-B")}});
    model.refuses_once(1, "no such thing");
    const Gate a{"", "a"};
    const Gate b{"", "b"};
    model.agent("AGENT-A", {{Call{"a0", "bash", a.bash()}}, {Say{"A is done"}}});
    model.agent("AGENT-B",
                {{Call{"b0", "bash", R"({"command":"echo $$ > b.pid; )" + b.command() + "\"}"}},
                 {Say{"never said"}}});
    model.priced(1000); // $0.162 a reply: main, A, B, and A again cross the cap
    Repl repl{model};
    const Gate here_a{repl.root(), "a"};
    const Gate here_b{repl.root(), "b"};
    repl.start({"--max-cost", "0.6", "go"});
    REQUIRE(repl.shows("no such thing"));
    REQUIRE(repl.reaches(here_a));
    REQUIRE(repl.reaches(here_b));
    here_a.open();
    CHECK(ends(repl.root() / "b.pid"));
    CHECK(repl.quit());
}

TEST_CASE("e2e: a background agent's report wakes main between runs", "[e2e]") {
    ScriptedModel model{kModel};
    model.main({{background("t0", "AGENT-A")}, {Say{"HEARD-IT"}}});
    model.refuses_once(1, "no such thing"); // a judged run would have waited for its agent
    const Gate gate{"", "agent"};
    model.agent("AGENT-A", {{Call{"a0", "bash", gate.bash()}}, {Say{"A-REPORT"}}});
    Repl repl{model};
    const Gate here{repl.root(), "agent"};
    repl.start({"go"});
    REQUIRE(repl.shows("no such thing")); // that run is over, its agent is not
    REQUIRE(repl.reaches(here));
    repl.mark();
    here.open();
    CHECK(repl.shows("HEARD-IT"));
    CHECK(repl.asked_with("A-REPORT") > 0);
    CHECK(repl.quit());
}

TEST_CASE("e2e: news about a failed run leaves the PRs it had opened on its record", "[e2e]") {
    ScriptedModel model{kModel};
    model.main(
        {{background("t0", "AGENT-A")},
         {Call{
             "t1", "bash", R"({"command":"gh pr create --title 'add it' --body 'it is there'"})"}},
         {Say{"HEARD-IT"}}});
    model.refuses_once(2, "no such thing");
    const Gate gate{"", "agent"};
    model.agent("AGENT-A", {{Call{"a0", "bash", gate.bash()}}, {Say{"A-REPORT"}}});
    Repl repl{model};
    REQUIRE(repl.repo().git({"remote", "add", "origin", "https://github.com/acme/widget.git"}));
    const auto bin = repl.world().home() / "bin";
    std::filesystem::create_directories(bin);
    std::ofstream(bin / "gh") << "#!/bin/sh\ncase \"$*\" in\n"
                                 "*'pr create'*) echo https://github.com/acme/widget/pull/12 ;;\n"
                                 "*) exit 1 ;;\nesac\n";
    std::filesystem::permissions(bin / "gh", std::filesystem::perms::owner_all);
    repl.world().path_first(bin);
    const Gate here{repl.root(), "agent"};
    repl.start({"/goal go"});
    REQUIRE(repl.shows("no such thing"));
    REQUIRE(repl.reaches(here));
    auto db = open_db(repl);
    const auto has_pr = [&db] {
        const auto stored = lol::store::sessions::get(db, 1);
        const auto run = stored ? lol::app::work_state_from(stored->run_json).run : std::nullopt;
        return run && std::ranges::contains(run->prs, 12, &lol::agent::PrEntry::number);
    };
    REQUIRE(has_pr());
    repl.mark();
    here.open();
    REQUIRE(repl.shows("HEARD-IT"));
    CHECK(repl.quit());
    CHECK(has_pr());
}

TEST_CASE("e2e: Esc on a run the background work started leaves nothing that starts another",
          "[e2e]") {
    ScriptedModel model{kModel};
    const Gate wake{"", "wake"};
    model.main({{background("t0", "AGENT-A"), background("t1", "AGENT-B")},
                {Call{"t2", "bash", wake.bash()}},
                {Say{report("went on")}}});
    model.refuses_once(1, "no such thing"); // an unfinished run that is not paused
    const Gate a{"", "a"};
    const Gate b{"", "b"};
    model.agent("AGENT-A", {{Call{"a0", "bash", a.bash()}}, {Say{"A-REPORT"}}});
    model.agent("AGENT-B", {{Call{"b0", "bash", b.bash()}}, {Say{"never said"}}});
    model.judge({ScriptedModel::met()});
    Repl repl{model};
    const Gate here_a{repl.root(), "a"};
    const Gate here_b{repl.root(), "b"};
    const Gate here_wake{repl.root(), "wake"};
    repl.start({"/goal go"});
    REQUIRE(repl.shows("no such thing"));
    REQUIRE(repl.reaches(here_a));
    REQUIRE(repl.reaches(here_b));
    here_a.open();
    REQUIRE(repl.reaches(here_wake)); // A's report started this run
    repl.mark();
    const auto asked = repl.asked().size();
    repl.esc();
    REQUIRE(repl.shows("⏸ paused"));
    CHECK(repl.stays_quiet(asked)); // B's end came too
    CHECK(repl.quit());
    auto db = lol::store::Db::open(repl.world().home() / ".lol" / "lol.db");
    REQUIRE(db.has_value());
    const auto stored = lol::store::sessions::get(*db, 1);
    REQUIRE(stored.has_value());
    CHECK(stored->status == "paused"); // what /resume and lol -r show
    repl.start({"-c"});
    CHECK(repl.shows("⏸ paused"));
    CHECK(repl.stays_quiet(asked));
    CHECK(repl.quit());
}

TEST_CASE("e2e: /compact asks nothing once --max-cost is spent", "[e2e]") {
    ScriptedModel model{kModel};
    model.main({{Say{report("first")}}});
    model.judge({ScriptedModel::met()});
    model.priced(1000); // the reply and the judge: $0.324
    Repl repl{model};
    repl.start({"--max-cost", "0.3", "/goal go"});
    REQUIRE(repl.shows("stopped: budget"));
    REQUIRE(repl.stopped());
    const auto asked = repl.asked().size();
    repl.mark();
    repl.type("/compact");
    CHECK(repl.shows("--max-cost"));
    CHECK(repl.asked().size() == asked);
    CHECK(repl.quit());
}

TEST_CASE("e2e: Esc stops a /compact, and a line typed meanwhile runs", "[e2e]") {
    ScriptedModel model{kModel};
    model.main({{Say{report("first")}}, {Say{report("second")}}});
    model.judge({ScriptedModel::met()});
    model.compact_gap(5s); // far slower than the Esc
    Repl repl{model};
    repl.start({"go"});
    REQUIRE(repl.done());
    repl.mark();
    repl.type("/compact");
    REQUIRE(repl.shows("compacting"));
    repl.type("NEXT-LINE"); // the prompt is live
    REQUIRE(repl.shows("⧗ queued  NEXT-LINE"));
    repl.esc();
    CHECK(repl.shows("/compact: stopped", 20s));
    CHECK(repl.done());
    CHECK(repl.asked_with("NEXT-LINE") > 0);
    CHECK(repl.quit());
}

TEST_CASE("e2e: Esc while lol compacts keeps the line it had just taken", "[e2e]") {
    ScriptedModel model{kModel};
    const Gate gate{"", "step"};
    model.main(
        {{Call{"t0", "bash", gate.bash()}}, {Say{report("second")}}, {Say{report("third")}}});
    model.judge({ScriptedModel::met()});
    model.cached(900'000);  // past every threshold: main compacts before its second request
    model.compact_gap(60s); // only the Esc ends it in time
    Repl repl{model};
    const Gate here{repl.root(), "step"};
    repl.start({"go"});
    REQUIRE(repl.reaches(here));
    repl.type("KEPT-LINE");
    REQUIRE(repl.shows("⧗ queued  KEPT-LINE"));
    here.open();
    REQUIRE(repl.reads_until(60s, [&] { return repl.asked_with("Summarise this session") == 1; }));
    repl.esc();
    // In a request of main's: a summary's has the whole conversation in it.
    CHECK(repl.reads_until(30s, [&] {
        return std::ranges::any_of(repl.asked(), [](const std::string& body) {
            return body.contains("KEPT-LINE") && !body.contains("Summarise this session");
        });
    }));
    CHECK(repl.quit());
}

TEST_CASE("e2e: what a model, a provider or an argument says never drives the terminal", "[e2e]") {
    ScriptedModel model{kModel};
    const Gate gate{"", "agent"};
    const std::string osc = R"(true '\u001b]52;c;U0VDUkVU\u0007'; )";
    model.main({{Call{"t0", "task", R"({"role":"worker","prompt":"AGENT-A","why":"test"})"}}});
    model.agent("AGENT-A",
                {{Call{"a0", "bash", R"({"command":")" + osc + gate.command() + "\"}"}},
                 {Say{"agent is done"}}});
    model.refuses_once(1, "REFUSED \x1b]52;c;U0VDUkVU\x07");
    Repl repl{model};
    const Gate here{repl.root(), "agent"};
    repl.start({"THE-GOAL \x1b]52;c;U0VDUkVU\x07 ends"});
    REQUIRE(repl.reaches(here));
    CHECK(repl.shows("● worker:1"));
    CHECK(repl.shows("bash true"));
    here.open();
    CHECK(repl.shows("REFUSED"));
    repl.type("!printf '\\033]52;c;U0VDUkVU\\007out\\n'");
    CHECK(repl.shows("(exit 0, "));
    CHECK_FALSE(repl.out().contains("\x1b]52"));
    CHECK_FALSE(repl.out().contains("U0VDUkVU\x07"));
    CHECK(repl.quit());
}

TEST_CASE("e2e: a key split by colour codes is redacted all the same", "[e2e]") {
    const std::string split =
        R"(k=$ANTHROPIC_API_KEY; printf '%s\033[31m%s\n' "${k:0:9}" "${k:9}")";
    // A model's command has no key in its environment: this one read it in a file.
    const std::string told = R"(printf '%s\033[31m%s\n' e2e-not-a -real-key; false)";
    ScriptedModel model{kModel};
    model.main({{Call{"t0", "bash", R"({"command":)" + json_quote(told) + "}"}},
                {Say{report("ran it")}},
                {Say{report("saw it")}}});
    model.judge({ScriptedModel::met()});
    Repl repl{model};
    repl.start({"go"});
    REQUIRE(repl.done());
    repl.mark();
    repl.press("\x0f"); // Ctrl-O: the last tool with its output
    CHECK(repl.shows("bash printf"));
    CHECK(repl.shows("«redacted»"));
    repl.mark();
    repl.type("!" + split);
    REQUIRE(repl.shows("(exit 0, "));
    CHECK(repl.shows("«redacted»"));
    repl.mark();
    repl.type("and?");
    REQUIRE(repl.done());
    // Only the colours go: a jump of the cursor stands for what was on the row already, as the
    // blank between the two words of the model's command.
    const boost::regex colours{R"(\x1b\[[0-9;]*m)"};
    CHECK_FALSE(boost::regex_replace(repl.out(), colours, "").contains("e2e-not-a-real-key"));
    CHECK(repl.asked_with("«redacted»") > 0);
    for (auto body : repl.asked()) {
        for (auto at = body.find("\\u001b"); at != std::string::npos;
             at = body.find("\\u001b", at)) {
            body.replace(at, 6, "\x1b");
        }
        // What lol adds itself; a model's own command answers that model as it is.
        const auto note = std::min(body.find("The user ran `"), body.size());
        CHECK_FALSE(lol::ui::text::sanitize(body.substr(note)).contains("e2e-not-a-real-key"));
    }
    CHECK(repl.quit());
}

TEST_CASE("e2e: lines still queued at /exit are there for lol -c", "[e2e]") {
    ScriptedModel model{kModel};
    const Gate gate{"", "step"};
    model.main({{Call{"t0", "bash", gate.bash()}}, {Say{report("went on")}}});
    model.judge({ScriptedModel::met()});
    Repl repl{model};
    const Gate here{repl.root(), "step"};
    repl.start({"/goal go"});
    REQUIRE(repl.reaches(here));
    repl.type("LEFT-LINE");
    REQUIRE(repl.shows("⧗ queued  LEFT-LINE"));
    repl.type("/feature LEFT-COMMAND");
    REQUIRE(repl.shows("⧗ queued  /feature LEFT-COMMAND"));
    repl.mark();
    CHECK(repl.quit());
    CHECK(repl.since().contains("kept for lol -c: LEFT-LINE"));
    CHECK(repl.since().contains("not run: /feature LEFT-COMMAND"));
    CHECK(repl.asked_with("LEFT-LINE") == 0);
    CHECK(repl.out().contains("\x1b]2;\x07")); // the window's title is the shell's again

    repl.start({"-c"}); // the run was cut short: it goes on by itself
    CHECK(repl.shows("judge: met"));
    CHECK(repl.asked_with("LEFT-LINE") > 0);
    CHECK(repl.asked_with("LEFT-COMMAND") == 0);
    CHECK(repl.quit());
}

TEST_CASE("e2e: the REPL writes a pulse by itself, and rings the bell when a run ends", "[e2e]") {
    ScriptedModel model{kModel};
    const Gate gate{"", "step"};
    model.main({{Call{"t0", "bash", gate.bash()}}, {Say{report("finished")}}});
    model.judge({ScriptedModel::met()});
    model.pulse("done a\nnow PULSE-NOW\nnext c\nETA ~10 min (±5)");
    Repl repl{model};
    repl.world().set("LOL_TEST_PULSE_S=1");
    const Gate here{repl.root(), "step"};
    repl.start({"go"});
    REQUIRE(repl.reaches(here));
    CHECK(repl.shows("PULSE-NOW")); // nobody asked
    // A title update ends in \a too, so those are taken out before the bells are counted.
    const auto bells = [&repl] {
        auto out = repl.since();
        for (auto at = out.find("\x1b]2;"); at != std::string::npos; at = out.find("\x1b]2;")) {
            const auto end = out.find('\a', at);
            out.erase(at, end == std::string::npos ? end : end - at + 1);
        }
        return std::ranges::count(out, '\a');
    };
    CHECK(bells() == 0);
    repl.mark();
    here.open();
    REQUIRE(repl.shows("done · "));
    CHECK(repl.reads_until(20s, [&] { return bells() == 1; }));
    CHECK(repl.quit());
}
