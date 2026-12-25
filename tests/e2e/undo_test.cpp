// "No, not like that": in a conversation, what lol did is lol's to undo, some lines later too. What
// the user had not committed, or saved between two lines, is not.
#include "lol/app/session.hpp"

#include "support/fake_provider.hpp"
#include "support/fixture_repo.hpp"
#include "support/live_session.hpp"
#include "support/lol.hpp"
#include "support/repl.hpp"
#include "support/requests.hpp"
#include "support/scripted_model.hpp"

#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>

#include <filesystem>
#include <format>
#include <fstream>
#include <memory>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

using namespace lol;
using namespace lol::e2e;

namespace {

constexpr std::string_view kMine = "# the user's half-done work\n";

Call bash(std::string id, std::string_view command) {
    return Call{std::move(id), "bash", std::format(R"({{"command":{}}})", json_quote(command))};
}

Call change() {
    return bash("change", "echo lol >> calc.sh; echo lol > new.txt");
}

Call undo() {
    return bash("undo", "git checkout -- calc.sh && rm new.txt");
}

void put(const std::filesystem::path& file, std::string_view text) {
    std::ofstream(file, std::ios::binary) << text;
}

// Esc once main calls the tool with the id "wait".
class EscOnWait final : public agent::Observer {
public:
    void on_tool(std::string_view /*agent*/, const provider::ToolCall& call) override {
        if (call.id == "wait" && session != nullptr) {
            session->cancel();
        }
    }

    app::Session* session = nullptr;
};

struct Rig {
    ScriptedModel model;
    std::unique_ptr<FakeProvider> provider;
    FixtureRepo repo;
    LolWorld world;
    SealedEnv env{world};
    std::string original;
    EscOnWait esc{}; // outlives the sessions

    explicit Rig(std::vector<ScriptedModel::Turn> turns)
        : model("claude-e2e-1")
        , provider(start(model.main(std::move(turns)).judge({ScriptedModel::met()})))
        , repo(make_repo())
        , world(provider->base_url())
        , original(text("calc.sh")) {}

    static std::unique_ptr<FakeProvider> start(const ScriptedModel& model) {
        auto provider = FakeProvider::start(model.responder());
        REQUIRE(provider.has_value());
        return std::move(*provider);
    }

    static FixtureRepo make_repo() {
        auto repo = FixtureRepo::create("calc", {.with_origin = false});
        REQUIRE(repo.has_value());
        return std::move(*repo);
    }

    [[nodiscard]] std::unique_ptr<app::Session> open(bool resume = false) {
        cli::Run run;
        if (resume) {
            run.resume = "last";
        }
        auto session = open_session(repo.root(), &esc, run);
        esc.session = session.get();
        return session;
    }

    [[nodiscard]] std::string text(std::string_view file) const {
        return repo.read(file).value_or("<gone>");
    }

    [[nodiscard]] std::string result_of(std::string_view call) const {
        const auto sent = sent_tool_result(provider->requests(), call);
        return sent ? sent->text : std::string{"<no result was sent>"};
    }
};

// lol changes calc.sh and adds new.txt, and that line, or run, ends in this `way`. The session the
// next line is typed into.
std::unique_ptr<app::Session> after_a_change(Rig& r, std::string_view way) {
    auto session = r.open();
    const auto out =
        session->run_line(way == "a /goal" ? "/goal log what it adds" : "log what it adds");
    INFO(out.report);
    CHECK((way == "an Esc" ? out.interrupted : out.exit == app::Exit::done));
    REQUIRE(r.text("new.txt") == "lol\n");
    if (way == "a resume") {
        r.esc.session = nullptr;
        session.reset();
        session = r.open(/*resume=*/true);
    }
    return session;
}

std::vector<ScriptedModel::Turn> script(std::string_view way) {
    ScriptedModel::Turn second{Say{report("CHANGED")}};
    if (way == "an Esc") {
        second = {bash("wait", "exec sleep 60")};
    }
    return {{change()}, std::move(second), {undo(), bash("mine", "rm notes.txt")}, {Say{"UNDONE"}}};
}

} // namespace

TEST_CASE("undo: what lol changed a line ago is lol's, and goes when the user says no",
          "[app][e2e]") {
    const std::string way = GENERATE("a finished line", "an Esc", "a /goal", "a resume");
    INFO(way);
    Rig r(script(way));
    put(r.repo.root() / "notes.txt", kMine);
    const auto session = after_a_change(r, way);

    CHECK(session->run_line("no, not like that").exit == app::Exit::done);
    INFO(r.result_of("undo"));
    CHECK(r.text("calc.sh") == r.original);
    CHECK(r.text("new.txt") == "<gone>");
    CHECK(r.text("notes.txt") == kMine); // it was there before the first line
    INFO(r.result_of("mine"));
    CHECK(r.result_of("mine").contains("notes.txt"));
}

TEST_CASE("undo: what the user saves between two lines is theirs, in a file lol had changed too",
          "[app][e2e]") {
    const std::string way = GENERATE("a finished line", "an Esc", "a /goal", "a resume");
    INFO(way);
    Rig r(script(way));
    const auto session = after_a_change(r, way);
    put(r.repo.root() / "calc.sh", kMine);
    put(r.repo.root() / "new.txt", kMine);

    CHECK(session->run_line("no, not like that").exit == app::Exit::done);
    INFO(r.result_of("undo"));
    CHECK(r.result_of("undo").contains("calc.sh"));
    CHECK(r.text("calc.sh") == kMine);
    CHECK(r.text("new.txt") == kMine);
}

TEST_CASE("undo: after /clear nothing says what lol did, so all of it is the user's",
          "[app][e2e]") {
    Rig r({{undo()}, {Say{"UNDONE"}}});
    put(r.repo.root() / "calc.sh", kMine); // as the conversation before left it
    put(r.repo.root() / "new.txt", kMine);
    const auto session = r.open(); // /clear opens a session of its own
    CHECK(session->run_line("no, not like that").exit == app::Exit::done);
    CHECK(r.text("calc.sh") == kMine);
    CHECK(r.text("new.txt") == kMine);
}

TEST_CASE("undo: what the user committed since is no longer theirs to lose", "[app][e2e]") {
    Rig r({{bash("look", "true")},
           {Say{"LOOKED"}},
           {change()},
           {Say{"CHANGED"}},
           {undo()},
           {Say{"UNDONE"}}});
    put(r.repo.root() / "calc.sh", kMine);
    const auto session = r.open();
    REQUIRE(session->run_line("look at it").exit == app::Exit::done);
    REQUIRE(r.repo.git({"commit", "-qam", "mine"}));
    REQUIRE(session->run_line("log what it adds").exit == app::Exit::done);
    CHECK(session->run_line("no, not like that").exit == app::Exit::done);
    INFO(r.result_of("undo"));
    CHECK(r.text("calc.sh") == kMine);
    CHECK(r.text("new.txt") == "<gone>");
}

TEST_CASE("undo: after a kill -9 what lol did before it is still lol's", "[app][e2e]") {
    ScriptedModel model{"claude-e2e-1"};
    const Gate gate{"", "step"};
    model.main({{change()}, {Call{"held", "bash", gate.bash()}}, {undo()}, {Say{"UNDONE"}}});
    Repl repl{model};
    const auto original = repl.repo().read("calc.sh");
    const Gate here{repl.root(), "step"};
    repl.start({"log what it adds"});
    REQUIRE(repl.reaches(here));
    repl.kill();
    std::filesystem::remove(here.reached());
    repl.start({"-c"});
    repl.type("no, not like that");
    REQUIRE(repl.reaches(here)); // the call that was cut off is made again
    here.open();
    REQUIRE(repl.done());
    CHECK(repl.repo().read("calc.sh") == original);
    CHECK_FALSE(std::filesystem::exists(repl.root() / "new.txt"));
    CHECK(repl.quit());
}
