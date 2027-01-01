// What a run is told about where its work can go: the remote, and whether PRs work there. Four of
// fourteen runs beside a bare `origin` looked for a GitHub login, and three told the user to fix
// one; another reported "no remote configured".
#include "support/fake_provider.hpp"
#include "support/fixture_repo.hpp"
#include "support/lol.hpp"
#include "support/scripted_model.hpp"

#include <catch2/catch_test_macros.hpp>

#include <array>
#include <cstddef>
#include <filesystem>
#include <format>
#include <fstream>
#include <iterator>
#include <memory>
#include <string>
#include <string_view>

using namespace lol::e2e;

namespace {

constexpr const char* kModel = "claude-e2e-1";

struct Rig {
    ScriptedModel model{kModel};
    std::unique_ptr<FakeProvider> provider;
    FixtureRepo repo;
    LolWorld world;
};

Rig rig(ScriptedModel model, bool with_origin) {
    auto provider = FakeProvider::start(model.responder());
    REQUIRE(provider.has_value());
    auto repo = FixtureRepo::create("calc", {.with_origin = with_origin});
    REQUIRE(repo.has_value());
    const auto url = (*provider)->base_url();
    return Rig{.model = std::move(model),
               .provider = std::move(*provider),
               .repo = std::move(*repo),
               .world = LolWorld{url}};
}

// A `gh` first on PATH that writes down each call and does as `body` says.
std::filesystem::path fake_gh(const std::filesystem::path& home, std::string_view body) {
    const auto bin = home / "fake-bin";
    std::filesystem::create_directories(bin);
    const auto gh = bin / "gh";
    std::ofstream(gh) << std::format(
        "#!/bin/sh\necho \"$*\" >> '{}'\n{}\n", (home / "gh-calls").string(), body);
    std::filesystem::permissions(gh, std::filesystem::perms::owner_all);
    return bin;
}

constexpr std::string_view kNoLogin =
    "echo 'gh: To use GitHub CLI in automation, set the GH_TOKEN environment variable.' >&2; "
    "exit 4";
constexpr const char* kReport = "Nothing to do.\nChanged: nothing.\nVerified: nothing to "
                                "run.\nDeferred: nothing.\nNext: nothing.";

// The `- remote:` line of the first request from number `first` on that has one.
std::string remote_line(const FakeProvider& provider, std::size_t first) {
    constexpr std::string_view kStart = "\\n- remote: ";
    const auto requests = provider.requests();
    for (std::size_t i = first; i < requests.size(); ++i) {
        const auto& body = requests[i].body;
        if (const auto at = body.find(kStart); at != std::string::npos) {
            const auto from = at + kStart.size();
            return body.substr(from, body.find("\\n", from) - from);
        }
    }
    return "(no such line)";
}

} // namespace

TEST_CASE("e2e: the first request says where work can go from here", "[e2e]") {
    struct Row {
        std::string_view name;
        bool with_origin;
        std::string_view url; // another origin than the fixture's; empty: as made
        std::string_view gh;
        std::string_view line;
    };

    static constexpr auto kRows = std::to_array<Row>({
        {"no remote", false, "", kNoLogin, "none"},
        {"a path",
         true,
         "",
         kNoLogin,
         "origin, a repository by path: no GitHub, so no PRs, and no login changes that"},
        {"another forge",
         true,
         "https://bot:s3cr3t-word@git.example.org/team/calc.git",
         kNoLogin,
         "origin on git.example.org: no GitHub that gh knows, so no PRs from here"},
        {"GitHub, no login",
         true,
         "git@github.com:example/calc.git",
         kNoLogin,
         "origin on github.com, but no PRs from here: gh is missing or not logged in (`gh auth "
         "login` is the user's to run)"},
        {"GitHub Enterprise, no login",
         true,
         "https://github.example.org/team/calc.git",
         kNoLogin,
         "origin on github.example.org, but no PRs from here: gh is missing or not logged in (`gh "
         "auth login --hostname github.example.org` is the user's to run)"},
        {"GitHub Enterprise under any name, logged in",
         true,
         "https://git.example.org/team/calc.git",
         "[ \"$1 $2\" = 'repo view' ] && echo team/calc",
         "origin on git.example.org: PRs work"},
        {"GitHub",
         true,
         "https://github.com/example/calc.git",
         "[ \"$1 $2\" = 'auth token' ] && echo not-a-token",
         "origin on github.com: PRs work"},
    });
    for (const auto& row : kRows) {
        ScriptedModel model{kModel};
        model.main({{Say{kReport}}});
        model.judge({ScriptedModel::met()});
        auto r = rig(std::move(model), row.with_origin);
        if (!row.url.empty()) {
            REQUIRE(r.repo.git({"remote", "set-url", "origin", std::string(row.url)}));
        }
        r.world.path_first(fake_gh(r.world.home(), row.gh));
        // The second start goes by what lol.db kept of the first: the line is the same one.
        for (const auto* start : {"first", "second"}) {
            INFO(row.name << ", " << start << " start");
            const auto seen = r.provider->requests().size();
            const auto result = r.world.run(r.repo.root(), {"-p", "look around"});
            REQUIRE(result.has_value());
            INFO(show(*result));
            CHECK(result->exit.code == 0);
            CHECK(remote_line(*r.provider, seen) == row.line);
            // Who leaves it alone for the night hears that too, where a login would change it.
            const bool login_helps = row.line.contains("gh auth login");
            CHECK(result->err.contains("no pull requests from here") == login_helps);
        }
        for (const auto& request : r.provider->requests()) {
            CHECK_FALSE(request.body.contains("s3cr3t-word"));
        }
    }
}

TEST_CASE("e2e: a tool that was not offered does not run", "[e2e]") {
    // `pr_write` was not in the list, and three calls of it got as far as `gh pr create`.
    ScriptedModel model{kModel};
    model.main(
        {{Call{"t0",
               "pr_write",
               R"({"action":"create","title":"feat: x","body":"What: x\n\nWhy: y"})"}},
         {Call{
             "t1", "batch", R"({"calls":[{"tool":"PR_Write","args":{"action":"merge","pr":1}}]})"}},
         {Say{kReport}}});
    model.judge({ScriptedModel::met()});
    auto r = rig(std::move(model), true);
    r.world.path_first(fake_gh(r.world.home(), kNoLogin));
    const auto result = r.world.run(r.repo.root(), {"-p", "ship it"});
    REQUIRE(result.has_value());
    INFO(show(*result));
    CHECK(result->exit.code == 0);
    std::string all;
    for (const auto& request : r.provider->requests()) {
        all += request.body;
    }
    CHECK(all.contains("pr_write is not one of your tools: PRs do not work from this checkout"));
    std::ifstream in(r.world.home() / "gh-calls");
    const std::string calls(std::istreambuf_iterator<char>(in), {});
    INFO(calls);
    CHECK_FALSE(calls.contains("pr create"));
    CHECK_FALSE(calls.contains("pr merge"));
    CHECK_FALSE(calls.contains("graphql"));
}
