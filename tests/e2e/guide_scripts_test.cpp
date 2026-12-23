// The scripts of docs/guide/recipes.md, taken from the page and run: what a user copies works.
#include "support/fake_provider.hpp"
#include "support/fixture_repo.hpp"
#include "support/lol.hpp"
#include "support/repl.hpp"
#include "support/scripted_model.hpp"

#include <catch2/catch_test_macros.hpp>

#include <filesystem>
#include <format>
#include <fstream>
#include <iterator>
#include <memory>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#ifndef LOL_E2E_FIXTURES
#error "LOL_E2E_FIXTURES must name tests/e2e/fixtures (set by CMake)"
#endif

using namespace lol::e2e;
namespace fs = std::filesystem;

namespace {

constexpr const char* kModel = "claude-e2e-1";

std::string text_of(const fs::path& path) {
    std::ifstream in(path);
    return {std::istreambuf_iterator<char>{in}, {}};
}

void program(const fs::path& path, std::string_view text) {
    std::ofstream(path) << text;
    fs::permissions(path, fs::perms::owner_all);
}

// The code block of the page that is the script `name`: the line under its #! names it.
std::string script(std::string_view name) {
    constexpr std::string_view kHead = "#!/usr/bin/env ";
    const auto page = text_of(LOL_E2E_FIXTURES "/../../../docs/guide/recipes.md");
    for (auto at = page.find(kHead); at != std::string::npos; at = page.find(kHead, at + 1)) {
        const auto line = page.find('\n', at) + 1;
        if (page.substr(line, page.find('\n', line) - line).contains(name)) {
            return page.substr(at, page.find("```", at) - at);
        }
    }
    FAIL("no script " << name << " in docs/guide/recipes.md");
    return {};
}

// A project with two issues labelled "lol", 7 and 9, and a model that does what it is asked but
// for issue 9, which only a person can settle. The page's scripts are on PATH, beside a gh that
// writes down what it is told.
struct Desk {
    std::unique_ptr<FakeProvider> provider;
    FixtureRepo repo;
    LolWorld world;

    // `argv[0]`: a script of the page, by its path, as this test's own PATH has none of them.
    [[nodiscard]] Captured run(std::vector<std::string> argv) const {
        argv.front() = (world.home() / "bin" / argv.front()).string();
        auto ran = run_capture(std::move(argv), repo.root(), world.env());
        REQUIRE(ran.has_value());
        return *ran;
    }

    [[nodiscard]] std::string home(std::string_view file) const {
        return text_of(world.home() / file);
    }
};

Desk desk() {
    ScriptedModel works{kModel};
    works.main({{Say{report("BUILT")}}});
    works.judge({ScriptedModel::met()}).priced(10);
    ScriptedModel asks{kModel};
    asks.main(
        {{Call{"t0", "ask", R"({"questions":[{"q":"Which host?","options":["Pages","S3"]}]})"}}});
    asks.priced(10);
    auto provider = FakeProvider::start(
        [works = works.responder(), asks = asks.responder()](const HttpRequest& request) {
            return request.body.contains("issue #9") ? asks(request) : works(request);
        });
    REQUIRE(provider.has_value());
    auto repo = FixtureRepo::create("calc", {.with_origin = false});
    REQUIRE(repo.has_value());
    const auto url = (*provider)->base_url();
    Desk d{.provider = std::move(*provider), .repo = std::move(*repo), .world = LolWorld{url}};
    const auto bin = d.world.home() / "bin";
    fs::create_directories(bin);
    fs::create_symlink(lol_binary(), bin / "lol");
    for (const auto* name : {"nightly.sh", "issues.sh", "cost.py"}) {
        program(bin / name, script(name));
    }
    program(bin / "gh", R"(#!/bin/sh
case "$*" in
"issue list"*) printf '7\n9\n' ;;
"issue comment"*) { echo "$*"; cat; } >>"$HOME/told" ;;
"issue edit"*) echo "$*" >>"$HOME/told" ;;
*) exit 4 ;;
esac
)");
    d.world.path_first(bin);
    return d;
}

} // namespace

TEST_CASE("e2e: the guide's script for issues runs one lol each and asks on the issue", "[e2e]") {
    const auto d = desk();
    const auto ran = d.run({"issues.sh"});
    INFO(show(ran));
    CHECK(ran.exit.code == 0);
    CHECK(ran.out.contains("#7: exit 0\n"));
    CHECK(ran.out.contains("#9: exit 4\n")); // the first lol did not eat the rest of the list
    const auto told = d.home("told");
    CHECK(told.starts_with("issue comment 9 --body-file -\n"));
    CHECK(told.contains("1. Which host?"));
    CHECK(told.contains("lol -p --resume=id:"));
    CHECK(told.ends_with("issue edit 9 --remove-label lol\n"));

    const auto bill = d.run({"cost.py",
                             (d.world.home() / "lol-runs/issue-7.jsonl").string(),
                             (d.world.home() / "lol-runs/issue-9.jsonl").string()});
    INFO(show(bill));
    CHECK(bill.exit.code == 0);
    // 120 tokens in and 42 out at $10 a million, each call (support/anthropic_sse.cpp).
    CHECK(bill.out == "$0.0032  main     env.anthropic/claude-e2e-1\n"
                      "$0.0016  judge    env.anthropic/claude-e2e-1\n"
                      "$0.0049  total\n");
}

TEST_CASE("e2e: the guide's nightly script is silent when the run is done, and says why not",
          "[e2e]") {
    auto d = desk();
    const auto root = d.repo.root().string();
    const auto done = d.run({"nightly.sh", root, "fix a flaky test"});
    INFO(show(done));
    CHECK(done.exit.code == 0);
    CHECK(done.out + done.err == ""); // cron mails whatever it prints

    const auto asks = d.run({"nightly.sh", root, "fix issue #9"});
    INFO(show(asks));
    CHECK(asks.exit.code == 4);
    CHECK(asks.out.contains("1. Which host?"));
    CHECK(asks.out.contains("\nnext: lol -p --resume=id:"));

    d.world.set("ANTHROPIC_API_KEY=");
    const auto broken = d.run({"nightly.sh", root, "fix a flaky test"});
    INFO(show(broken));
    CHECK(broken.exit.code == 2);
    CHECK(broken.out.contains("no provider configured\nfix: "));
}
