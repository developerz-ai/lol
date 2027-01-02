// A goal over two repositories: `dir` names the checkout of the other one, and the whole call works
// there. Both have a PR #12, so what goes to the wrong one is seen.

#include "lol/tools/builtin.hpp"
#include "lol/tools/forge/common.hpp"

#include "support/tools_fakes.hpp"
#include "support/tools_forge_fakes.hpp"

#include <boost/asio/awaitable.hpp>
#include <boost/json/parse.hpp>
#include <boost/json/serialize.hpp>
#include <catch2/catch_test_macros.hpp>

#include <chrono>
#include <expected>
#include <filesystem>
#include <format>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

using lol::test::FakeGhRunner;
using lol::test::gh_fixture;
using lol::test::run_until;
using lol::test::ToolHarness;
namespace fs = std::filesystem;
namespace forge = lol::tools::forge;
namespace json = boost::json;

namespace {

// gh, which takes the repository from the directory it runs in.
class GhByCheckout final : public forge::GhRunner {
public:
    explicit GhByCheckout(fs::path other) : other_(std::move(other)) {
        state().now = there.state().now;
        state().wait_first = std::chrono::milliseconds(1);
        state().wait_max = std::chrono::milliseconds(1);
    }

    GhByCheckout(const GhByCheckout&) = delete;
    GhByCheckout& operator=(const GhByCheckout&) = delete;
    GhByCheckout(GhByCheckout&&) = delete;
    GhByCheckout& operator=(GhByCheckout&&) = delete;

    ~GhByCheckout() override { state().stop_waits(); }

    boost::asio::awaitable<std::expected<forge::GhOutput, std::string>>
    run(std::vector<std::string> args, std::string_view stdin_data, const fs::path& cwd) override {
        // From `/` the call names the repository itself: the watch of a merge, which
        // only happens there.
        auto& repo = cwd == other_ || cwd == "/" ? there : here;
        co_return co_await repo.run(std::move(args), stdin_data, cwd);
    }

    FakeGhRunner here;
    FakeGhRunner there;

private:
    fs::path other_;
};

struct TwoRepos {
    lol::test::TempDir beside;
    fs::path other = fs::canonical(beside.path()) / "other";
    GhByCheckout gh{other}; // outlives the harness and its io_context
    ToolHarness h;
    std::vector<fs::path> unpushed_in;

    TwoRepos() {
        fs::create_directories(other / ".git");
        fs::create_directories(h.cwd / ".git");
        h.services.gh = &gh;
        h.services.in_project = [this](const fs::path& cwd) { return cwd != other; };
        h.services.unpushed = [this](const std::string&, const std::string&, const fs::path& cwd) {
            unpushed_in.push_back(cwd);
            return none();
        };
        h.services.checks = [] { return one_check(); };
        for (auto* const at : {&gh.here, &gh.there}) {
            at->on({"compare/main..."}, {.exit_code = 0, .out = "0\n", .err = {}});
            at->on({"pr merge 12"}, {.exit_code = 0, .out = "", .err = {}});
            at->on_json({"pr view 12"}, gh_fixture("pr_view_merged.json"));
        }
    }

    static boost::asio::awaitable<std::vector<std::string>> none() {
        co_return std::vector<std::string>{};
    }

    static boost::asio::awaitable<std::vector<lol::tools::CheckRecord>> one_check() {
        co_return std::vector<lol::tools::CheckRecord>{
            {.command = "make check", .exit = 0, .took = std::chrono::seconds(3)}};
    }

    static void is(FakeGhRunner& repo, std::string_view status) {
        auto v = json::parse(gh_fixture(status));
        v.at_pointer("/data/repository/pullRequest").as_object()["headRefName"] = "feat/x";
        repo.on_json({"api", "graphql", "number=12"}, json::serialize(v));
    }

    lol::tools::ToolResult write(json::object args) {
        return h.call(forge::pr_write_tool(), std::move(args));
    }

    lol::tools::ToolResult merge_there() {
        return write({{"action", "merge"}, {"pr", 12}, {"dir", other.string()}});
    }
};

} // namespace

TEST_CASE("pr_write merge with a dir merges there, by what is true there", "[tools][forge]") {
    // Failure first: `gh` in the shell merges nothing any more, and pr_write saw the project alone.
    TwoRepos t;
    SECTION("green there, red here") {
        TwoRepos::is(t.gh.here, "status_failing.json");
        TwoRepos::is(t.gh.there, "status_green.json");
        const auto merged = t.merge_there();
        INFO(merged.content);
        CHECK_FALSE(merged.is_error);
        CHECK(merged.content.starts_with("PR #12 merged: merge sha "));
        CHECK(t.gh.there.count("pr merge 12 --squash --match-head-commit ") == 1);
        CHECK(t.gh.there.count("compare/main...") == 1);
        CHECK(t.unpushed_in == std::vector{t.other});
        CHECK(t.gh.here.calls.empty());
        // The next call is about that PR, and #12 is one here too.
        CHECK(merged.content.contains(std::format("dir: \"{}\"", t.other.string())));
        // What this project's checks said is nothing about it.
        CHECK(t.gh.there.count("pr edit") == 0);

        CHECK(t.write({{"action", "merge"}, {"pr", 12}}).is_error);
        CHECK(t.gh.here.count("pr merge") == 0);
    }
    SECTION("red there, green here") {
        TwoRepos::is(t.gh.here, "status_green.json");
        TwoRepos::is(t.gh.there, "status_failing.json");
        const auto refused = t.merge_there();
        INFO(refused.content);
        CHECK(refused.is_error);
        CHECK(refused.content.contains("not merged: PR #12 is not green"));
        CHECK(refused.content.contains("`!gh pr merge 12 --squash -R acme/widget` at the prompt"));
        CHECK(t.gh.there.count("pr merge") == 0);
        CHECK(t.gh.here.calls.empty());
    }
    SECTION("behind its base there") {
        TwoRepos::is(t.gh.there, "status_green.json");
        t.gh.there.reset({"compare/main..."}, {.exit_code = 0, .out = "2\n", .err = {}});
        t.gh.there.on({"pr update-branch 12"}, {.exit_code = 0, .out = "", .err = {}});
        const auto refused = t.merge_there();
        INFO(refused.content);
        CHECK(refused.content.contains("Updated the branch to include them"));
        CHECK(t.gh.there.count("pr update-branch 12") == 1);
        CHECK(t.gh.here.calls.empty());
    }
}

TEST_CASE("pr and pr_write take a dir from where the agent is, for every action",
          "[tools][forge]") {
    TwoRepos t;
    TwoRepos::is(t.gh.there, "status_failing.json");
    t.gh.there.on({"pr create"},
                  {.exit_code = 0, .out = "https://github.com/acme/other/pull/12\n", .err = {}});
    const auto dir = fs::relative(t.other, fs::canonical(t.h.cwd)).string();
    for (const auto& args : {json::object{},
                             json::object{{"action", "threads"}},
                             json::object{{"action", "logs"}, {"run", 1}},
                             json::object{{"action", "wait"}}}) {
        auto call = args;
        call["pr"] = 12;
        call["dir"] = dir;
        CAPTURE(call);
        (void)t.h.call(forge::pr_tool(), call);
        REQUIRE(run_until(t.h.io, [&] { return t.gh.state().live_waits() == 0; }));
        CHECK_FALSE(std::exchange(t.gh.there.calls, {}).empty());
    }
    (void)t.write({{"action", "reply"},
                   {"pr", 12},
                   {"dir", dir},
                   {"replies", json::array{{{"thread_id", "PRRT_1"}, {"body", "fixed"}}}}});
    CHECK_FALSE(std::exchange(t.gh.there.calls, {}).empty());

    const json::object opens{
        {"action", "create"}, {"title", "t"}, {"body", "What and why."}, {"dir", dir}};
    auto leaks = opens;
    leaks["body"] = std::format("see /{}/somebody/notes.md", "home"); // in one piece in no file
    CHECK(t.write(leaks).content.starts_with("not posted"));
    CHECK(t.gh.there.calls.empty());
    const auto opened = t.write(opens);
    INFO(opened.content);
    CHECK(opened.content.starts_with("created PR #12 https://github.com/acme/other/pull/12"));
    CHECK(opened.content.contains(std::format("dir: \"{}\"", t.other.string())));
    CHECK(t.gh.there.count("pr create") == 1);
    CHECK(t.gh.here.calls.empty());
    // #12 here is none that this session opened.
    CHECK_FALSE(t.gh.state().receipt(12).has_value());
}

TEST_CASE("a dir that is no checkout is refused, and says what to do", "[tools][forge]") {
    // In an empty directory within the project, gh would take the project's own #12.
    TwoRepos t;
    TwoRepos::is(t.gh.here, "status_green.json");
    fs::create_directories(t.h.cwd / "tmp" / "lol" / "other");
    for (const std::string dir : {"tmp/lol/other", "../no-such-dir", "/", "tmp/lol/other/.git"}) {
        CAPTURE(dir);
        for (const auto& refused : {t.write({{"action", "merge"}, {"pr", 12}, {"dir", dir}}),
                                    t.h.call(forge::pr_tool(), {{"pr", 12}, {"dir", dir}})}) {
            INFO(refused.content);
            CHECK(refused.is_error);
            CHECK(refused.content.contains("is no git checkout"));
            CHECK(refused.content.contains("git clone <url> "));
        }
    }
    CHECK(t.gh.here.calls.empty());
    CHECK(t.gh.there.calls.empty());
}

TEST_CASE("a wait and the watch of a merge stay in the checkout they began in",
          "[tools][forge][concurrency]") {
    TwoRepos t;
    TwoRepos::is(t.gh.there, "status_green.json");
    const auto news = [&t] {
        REQUIRE(run_until(t.h.io, [&] { return t.gh.state().live_waits() == 0; }));
        return t.h.agent.reminders->drain();
    };
    (void)t.h.call(forge::pr_tool(), {{"action", "wait"}, {"pr", 12}, {"dir", t.other.string()}});
    auto got = news();
    REQUIRE(got.size() == 1);
    CHECK(got[0].contains("PR #12 is no longer pending"));
    CHECK(got[0].contains(std::format("dir: \"{}\"", t.other.string())));

    t.gh.there.on({"sha="}, {.exit_code = 1, .out = "", .err = "HTTP 502: Bad Gateway"});
    (void)t.merge_there();
    got = news();
    REQUIRE(got.size() == 1);
    CHECK(got[0].contains("could not be read"));
    CHECK(got[0].contains(std::format("dir: \"{}\"", t.other.string())));
    CHECK(t.gh.here.calls.empty());
}
