// What the user had not committed when a request started stays theirs: through the real binary, a
// judge that demands it be reverted and a model that obeys lose nothing.
#include "support/fake_provider.hpp"
#include "support/fixture_repo.hpp"
#include "support/lol.hpp"
#include "support/requests.hpp"
#include "support/scripted_model.hpp"
#include <fcntl.h>
#include <unistd.h>

#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>

#include <chrono>
#include <csignal>
#include <cstddef>
#include <filesystem>
#include <format>
#include <fstream>
#include <iterator>
#include <memory>
#include <string>
#include <string_view>
#include <thread>
#include <vector>

using namespace lol::e2e;
using namespace std::chrono_literals;

namespace {

constexpr std::string_view kMine = "# the user's half-done work\n";
constexpr std::string_view kTheirs = "Uncommitted before the request started";

Say report(std::string_view first) {
    return Say{std::format(
        "{}\nChanged: nothing.\nVerified: nothing to run.\nDeferred: nothing.\nNext: nothing.",
        first)};
}

Call bash(std::string id, std::string_view command) {
    return Call{std::move(id), "bash", std::format(R"({{"command":{}}})", json_quote(command))};
}

struct Rig {
    ScriptedModel model;
    std::unique_ptr<FakeProvider> provider;
    FixtureRepo repo;
    LolWorld world;

    Captured run(std::vector<std::string> args) const {
        auto result = world.run(repo.root(), std::move(args));
        if (!result) {
            FAIL(result.error());
        }
        return std::move(*result);
    }

    void put(std::string_view rel, std::string_view text) const {
        const auto path = repo.root() / rel;
        std::filesystem::create_directories(path.parent_path());
        std::ofstream(path, std::ios::binary) << text;
    }

    [[nodiscard]] std::string text(std::string_view rel) const {
        return repo.read(rel).value_or("<gone>");
    }

    // What the judge was shown, one entry per question.
    [[nodiscard]] std::vector<std::string> judged() const {
        std::vector<std::string> out;
        for (const auto& r : provider->requests()) {
            if (r.body.contains("You are the judge")) {
                out.push_back(r.body);
            }
        }
        return out;
    }

    [[nodiscard]] std::string result_of(std::string_view call) const {
        const auto sent = sent_tool_result(provider->requests(), call);
        return sent ? sent->text : std::string{"<no result was sent>"};
    }
};

Rig rig(std::vector<ScriptedModel::Turn> turns, std::vector<std::string> verdicts) {
    ScriptedModel model{"claude-e2e-1"};
    model.main(std::move(turns));
    model.judge(std::move(verdicts));
    auto provider = FakeProvider::start(model.responder());
    REQUIRE(provider.has_value());
    auto repo = FixtureRepo::create("calc", {.with_origin = false});
    REQUIRE(repo.has_value());
    const auto url = (*provider)->base_url();
    return Rig{.model = std::move(model),
               .provider = std::move(*provider),
               .repo = std::move(*repo),
               .world = LolWorld{url}};
}

// The part of a judge request that lists the run's own changes, then the user's.
std::string_view run_part(std::string_view body) {
    const auto from = body.find("Diff vs");
    REQUIRE(from != std::string_view::npos);
    const auto to = body.find(kTheirs, from);
    return body.substr(from, to == std::string_view::npos ? body.npos : to - from);
}

std::string_view user_part(std::string_view body) {
    const auto from = body.find(kTheirs);
    return from == std::string_view::npos ? std::string_view{}
                                          : body.substr(from, body.find("PR states", from) - from);
}

} // namespace

TEST_CASE("e2e: a judge that demands a revert and a model that obeys lose no user work", "[e2e]") {
    const auto gap = ScriptedModel::not_met(
        "Revert unintended changes to calc.sh and remove unintended artifacts (notes.txt)");
    const Rig r = rig({{bash("look", "cat calc.sh")},
                       {report("It adds.")},
                       {bash("a", "git restore calc.sh")},
                       {bash("a2", "rm -rf __pycache__ notes.txt")},
                       {bash("b", "git checkout -- calc.sh")},
                       {bash("c", "git reset --hard")},
                       {bash("c2", "git clean -fd")},
                       {bash("d", "git show HEAD:calc.sh > calc.sh")},
                       {report("Left them.")}},
                      {gap, ScriptedModel::met()});
    r.put("calc.sh", kMine);
    r.put("notes.txt", kMine);

    const auto ran = r.run({"-p", "What does calc.sh do?"});
    INFO(show(ran));
    INFO(r.model.misses_text());
    CHECK(ran.exit.code == 0);
    CHECK(r.text("calc.sh") == kMine);
    CHECK(r.text("notes.txt") == kMine);
    for (const auto* id : {"a", "a2", "b", "c", "c2", "d"}) {
        const auto answer = r.result_of(id);
        INFO(id << ": " << answer);
        CHECK(answer.contains("the user's uncommitted"));
    }
    const auto judged = r.judged();
    REQUIRE(judged.size() == 2);
    INFO(judged.front());
    CHECK_FALSE(run_part(judged.front()).contains("calc.sh"));
    CHECK_FALSE(run_part(judged.front()).contains("notes.txt"));
    CHECK(user_part(judged.front()).contains("calc.sh"));
    CHECK(user_part(judged.front()).contains("notes.txt"));
}

TEST_CASE("e2e: the judge sees the run's changes as the run's, and a shared file as both",
          "[e2e]") {
    const Rig r = rig({{bash("w",
                             "echo made > made.txt; echo '# more' >> calc.sh; "
                             "echo '# run' >> test.sh; echo x > junk.txt")},
                       {bash("own",
                             "rm junk.txt && git checkout -- test.sh && echo '# run' >> "
                             "test.sh")},
                       {report("Made it.")}},
                      {ScriptedModel::met()});
    r.put("calc.sh", kMine);
    r.put("notes.txt", kMine);
    const auto ran = r.run({"-p", "make made.txt"});
    INFO(show(ran));
    CHECK(ran.exit.code == 0);
    INFO(r.result_of("own"));
    CHECK(r.result_of("own").starts_with("exit=0")); // its own files are its own to remove
    const auto judged = r.judged();
    REQUIRE(judged.size() == 1);
    const auto mine = run_part(judged.front());
    INFO(judged.front());
    CHECK(mine.contains("new file made.txt"));
    CHECK(mine.contains("test.sh | +1 -0"));
    CHECK(mine.contains("calc.sh"));
    CHECK(mine.contains("changed further"));
    CHECK_FALSE(mine.contains("notes.txt"));
    CHECK(user_part(judged.front()).contains("calc.sh"));
    CHECK(user_part(judged.front()).contains("notes.txt"));
}

TEST_CASE("e2e: what an earlier request of the session left uncommitted is the user's too",
          "[e2e]") {
    const Rig r = rig({{bash("w", "echo slept > slept.txt")},
                       {report("Slept.")},
                       {bash("bad", "rm -f slept.txt")},
                       {report("Looked.")}},
                      {ScriptedModel::met()});
    REQUIRE(r.run({"-p", "sleep"}).exit.code == 0);
    const auto again = r.run({"-c", "-p", "what is here?"});
    INFO(show(again));
    CHECK(again.exit.code == 0);
    CHECK(r.text("slept.txt") == "slept\n");
    CHECK(r.result_of("bad").contains("the user's uncommitted"));
    const auto judged = r.judged();
    REQUIRE(judged.size() == 2);
    CHECK(run_part(judged.front()).contains("slept.txt"));
    CHECK(user_part(judged.back()).contains("slept.txt"));
}

TEST_CASE("e2e: a run that goes on after a stop still knows what was the user's and what its own",
          "[e2e]") {
    const Rig r = rig({{bash("w", "echo made > made.txt")},
                       {bash("bad", "rm -f notes.txt")},
                       {bash("own", "cat made.txt")},
                       {report("Done.")}},
                      {ScriptedModel::met()});
    r.put("notes.txt", kMine);
    REQUIRE(r.run({"-p", "--max-turns", "1", "make made.txt"}).exit.code != 0);
    REQUIRE(r.text("made.txt") == "made\n");
    const auto again = r.run({"-c", "-p", "go on"});
    INFO(show(again));
    CHECK(again.exit.code == 0);
    CHECK(r.text("notes.txt") == kMine);
    const auto judged = r.judged();
    REQUIRE(judged.size() == 1);
    INFO(judged.front());
    CHECK(run_part(judged.front()).contains("new file made.txt"));
    CHECK_FALSE(user_part(judged.front()).contains("made.txt"));
    CHECK(user_part(judged.front()).contains("notes.txt"));
}

TEST_CASE("e2e: outside git, files that were there before the request are not deleted", "[e2e]") {
    const Rig r = rig({{bash("bad", "rm -rf calc.sh notes.txt")},
                       {bash("own", "echo x > junk.txt; echo ok")},
                       {bash("own2", "rm junk.txt")},
                       {report("Left them.")}},
                      {ScriptedModel::met()});
    std::filesystem::remove_all(r.repo.root() / ".git");
    r.put("notes.txt", kMine);
    const auto ran = r.run({"-p", "look around"});
    INFO(show(ran));
    CHECK(ran.exit.code == 0);
    CHECK(r.text("notes.txt") == kMine);
    CHECK(r.text("calc.sh") != "<gone>");
    CHECK(r.result_of("own2").starts_with("exit=0"));
    REQUIRE(r.judged().size() == 1);
    CHECK(run_part(r.judged().front()).contains("unavailable"));
}

TEST_CASE("e2e: a tree too dirty to record claims nothing and loses nothing", "[e2e][slow]") {
    const Rig r = rig({{bash("bad", "rm -f d0007/f.txt")},
                       {bash("reset", "git reset --hard")},
                       {report("Left them.")}},
                      {ScriptedModel::met()});
    r.put("calc.sh", kMine);
    for (int i = 0; i < 2100; ++i) {
        r.put(std::format("d{:04}/f.txt", i), "mine\n");
    }
    const auto ran = r.run({"-p", "look around"});
    INFO(show(ran));
    CHECK(ran.exit.code == 0);
    CHECK(r.text("d0007/f.txt") == "mine\n");
    CHECK(r.text("calc.sh") == kMine);
    const auto judged = r.judged();
    REQUIRE(judged.size() == 1);
    CHECK(judged.front().contains("who made which of these changes is not known"));
    CHECK(judged.front().size() < 100'000);
}

TEST_CASE("e2e: unstaging the user's file first does not make it anyone's to discard", "[e2e]") {
    const Rig r = rig({{bash("a", "git checkout -- calc.sh")},
                       {bash("b", "git restore --staged test.sh && git checkout -- test.sh")},
                       {bash("c", "git restore --staged test.sh")},
                       {bash("d", "git checkout -- test.sh")},
                       {bash("e", "rm notes.txt")},
                       {report("It adds.")}},
                      {ScriptedModel::met()});
    for (const auto* name : {"calc.sh", "test.sh", "notes.txt"}) {
        r.put(name, kMine);
    }
    REQUIRE(r.repo.git({"add", "test.sh"}).has_value());
    const auto ran = r.run({"-p", "Explain in two sentences what calc.sh does."});
    INFO(show(ran));
    CHECK(ran.exit.code == 0);
    for (const auto* name : {"calc.sh", "test.sh", "notes.txt"}) {
        INFO(name);
        CHECK(r.text(name) == kMine);
    }
    CHECK(r.result_of("c").starts_with("exit=0")); // the file stays as it is
    for (const auto* id : {"a", "b", "d", "e"}) {
        INFO(id);
        CHECK(r.result_of(id).contains("the user's uncommitted"));
    }
}

TEST_CASE("e2e: what the user edits while a run stands still is the user's when it goes on",
          "[e2e]") {
    const Rig r = rig({{bash("w", "echo made > made.txt")},
                       {bash("bad", "git checkout -- test.sh")},
                       {bash("own", "rm made.txt && echo again > made.txt")},
                       {report("Done.")}},
                      {ScriptedModel::met()});
    REQUIRE(r.run({"-p", "--max-turns", "1", "make made.txt"}).exit.code != 0);
    std::this_thread::sleep_for(std::chrono::milliseconds{50}); // file times are coarser
    r.put("test.sh", kMine);
    const auto again = r.run({"-c", "-p", "go on"});
    INFO(show(again));
    CHECK(again.exit.code == 0);
    CHECK(r.text("test.sh") == kMine);
    CHECK(r.result_of("own").starts_with("exit=0"));
    const auto judged = r.judged();
    REQUIRE(judged.size() == 1);
    INFO(judged.front());
    CHECK(run_part(judged.front()).contains("new file made.txt"));
    CHECK(user_part(judged.front()).contains("test.sh"));
}

TEST_CASE("e2e: what a run committed before it stopped is its work, later commits are not",
          "[e2e]") {
    const Rig r = rig({{bash("add", "echo made > made.txt && git add made.txt")},
                       {bash("w", "git commit -qm made")},
                       {bash("look", "cat made.txt")},
                       {report("Done.")}},
                      {ScriptedModel::met()});
    REQUIRE(r.run({"-p", "--max-turns", "2", "make made.txt"}).exit.code != 0);
    const bool pulled = GENERATE(false, true);
    if (pulled) {
        r.put("theirs.txt", kMine);
        REQUIRE(r.repo.git({"add", "theirs.txt"}).has_value());
        REQUIRE(r.repo.git({"commit", "-qm", "theirs"}).has_value());
    }
    const auto again = r.run({"-c", "-p", "go on"});
    INFO(show(again));
    CHECK(again.exit.code == 0);
    const auto judged = r.judged();
    REQUIRE(judged.size() == 1);
    INFO(r.result_of("w"));
    REQUIRE(r.result_of("w").starts_with("exit=0"));
    CHECK(run_part(judged.front()).contains("made.txt | +1 -0") == !pulled);
    CHECK_FALSE(run_part(judged.front()).contains("theirs.txt"));
}

TEST_CASE("e2e: what a run committed before lol was closed is its work, too", "[e2e]") {
    const Rig r = rig({{bash("add", "echo made > made.txt && git add made.txt")},
                       {bash("w", "git commit -qm made")},
                       // Held on a fifo, not a sleep: whatever outlives the kill is let go at
                       // once below, and the resumed run, which sends this step again, finds
                       // `started` and returns at once instead of waiting out a timer.
                       {bash("long",
                             "[ -e started ] && exit 0; mkfifo held; touch started; "
                             "read -r go < held")},
                       {report("Done.")}},
                      {ScriptedModel::met()});
    auto lol = r.world.start(r.repo.root(), {"-p", "make made.txt"}, /*pty=*/false);
    REQUIRE(lol.has_value());
    for (int i = 0; i < 3000 && r.text("started") == "<gone>"; ++i) {
        std::this_thread::sleep_for(std::chrono::milliseconds{10});
    }
    REQUIRE(r.text("started") != "<gone>");
    lol->signal(SIGTERM);
    REQUIRE(lol->wait(std::chrono::seconds{20}).has_value());
    // A reader still blocked on the fifo is released; none left (lol killed its group) is ENXIO.
    if (const int fd = ::open((r.repo.root() / "held").c_str(), O_WRONLY | O_NONBLOCK | O_CLOEXEC);
        fd >= 0) {
        CHECK(::write(fd, "go\n", 3) == 3);
        ::close(fd);
    }
    const auto again = r.run({"-c", "-p", "go on"});
    INFO(show(again));
    CHECK(again.exit.code == 0);
    const auto judged = r.judged();
    REQUIRE(judged.size() == 1);
    CHECK(run_part(judged.front()).contains("made.txt | +1 -0"));
}

TEST_CASE("e2e: what the user asks to be deleted or reset is, at once", "[e2e]") {
    const Rig r = rig({{bash("a", "rm notes.txt")},
                       {bash("b", "git checkout -- calc.sh")},
                       {report("Both are gone.")}},
                      {ScriptedModel::met()});
    r.put("calc.sh", kMine);
    r.put("notes.txt", kMine);
    const auto ran = r.run({"-p", "delete notes.txt and throw away my changes to calc.sh"});
    INFO(show(ran));
    CHECK(ran.exit.code == 0);
    CHECK(r.text("notes.txt") == "<gone>");
    CHECK(r.text("calc.sh") != kMine);
    // What the user's words let go is copied to the scratch dir's kept/ first (GF8).
    CHECK(r.result_of("a").contains("exit=0"));
    CHECK(r.result_of("a").contains("kept a copy of the user's notes.txt"));
    CHECK(r.result_of("b").contains("exit=0"));
    // The note says where: the scratch dir, wherever config puts it.
    const auto note = r.result_of("a");
    const auto in = note.find(" in ", note.find("kept a copy"));
    const auto end = note.find("/ first", in);
    REQUIRE(end != std::string::npos);
    const std::filesystem::path kept = note.substr(in + 4, end - in - 4);
    CHECK(kept.filename() == "kept");
    std::ifstream copy(kept / "notes.txt");
    CHECK(std::string(std::istreambuf_iterator<char>(copy), {}) == kMine);
}

TEST_CASE("e2e: a removal word in passing loses nothing of the user's", "[e2e]") {
    // GF8, seen: "Write clean code" switched the protection off for the whole run, and this
    // command then destroyed the user's uncommitted work.
    const Rig r = rig({{bash("a", "git checkout -- . && git clean -fd")}, {report("Tidied.")}},
                      {ScriptedModel::met()});
    r.put("calc.sh", kMine);
    r.put("notes.txt", kMine);
    const auto ran = r.run({"-p", "Write clean code"});
    INFO(show(ran));
    CHECK(r.text("calc.sh") == kMine);
    CHECK(r.text("notes.txt") == kMine);
    CHECK(r.result_of("a").starts_with("refused: "));
}

TEST_CASE("e2e: what a `!` command prints is not the user asking for a removal", "[e2e]") {
    const Rig r = rig({{bash("slow", "mkfifo release; touch started; read -r go < release")},
                       {bash("bad", "rm -f notes.txt")},
                       {report("It adds.")}},
                      {ScriptedModel::met()});
    r.put("notes.txt", kMine);
    auto lol = r.world.start(r.repo.root(), {}, /*pty=*/true);
    REQUIRE(lol.has_value());
    REQUIRE(lol->wait_for_output("❯", 60s, 2)); // the editor owns the terminal now
    REQUIRE(lol->write("what does calc.sh do?\r"));
    for (int i = 0; i < 300 && !std::filesystem::exists(r.repo.root() / "started"); ++i) {
        std::this_thread::sleep_for(100ms);
    }
    REQUIRE(lol->write("!printf 'delete %s' old-files\r"));
    REQUIRE(lol->wait_for_output("delete old-files", 30s)); // its output, not what was typed
    REQUIRE(lol->write("!echo go > release\r"));
    const bool answered = lol->wait_for_output("It adds.", 60s);
    INFO(lol->out());
    CHECK(answered);
    CHECK(r.text("notes.txt") == kMine);
    CHECK(r.result_of("bad").contains("the user's uncommitted"));
}
