#include "lol/app/pr_acts.hpp"

#include <boost/json/parse.hpp>
#include <catch2/catch_message.hpp>
#include <catch2/catch_test_macros.hpp>

#include <format>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

using namespace lol;
using namespace lol::app;
using Did = PrAct::Did;

namespace {

provider::ToolCall call(std::string name, std::string_view args) {
    provider::ToolCall c;
    c.id = "c1";
    c.name = std::move(name);
    c.args = boost::json::parse(args).as_object();
    return c;
}

std::vector<PrAct> shell(std::string_view command, std::string_view said) {
    auto c = call("bash", "{}");
    c.args["command"] = command;
    return pr_acts(c, {.call_id = "c1", .content = std::string{said}, .is_error = false});
}

std::vector<PrAct> forge(std::string_view args, std::string_view said, bool error = false) {
    return pr_acts(call("pr_write", args),
                   {.call_id = "c1", .content = std::string{said}, .is_error = error});
}

// The one thing a line did, in a word or two: `opened 7`, `asked o/r 7?` (nobody knows whether).
std::string did(const std::vector<PrAct>& acts) {
    std::string out;
    for (const auto& act : acts) {
        out += out.empty() ? "" : ", ";
        out += act.did == Did::opened ? "opened" : act.did == Did::merged ? "merged" : "asked";
        out += act.named ? " " + (act.repo.empty() ? "?" : act.repo) : "";
        out += act.number > 0 ? " " + std::to_string(act.number) : "";
        out += act.sure ? "" : "?";
    }
    return out;
}

constexpr std::string_view kDone = "exit=0 (9 ms)";
const std::string kSeven = "\nhttps://github.com/o/r/pull/7";

} // namespace

TEST_CASE("app prs: what only looks like a PR's opening or merge is none", "[app]") {
    for (const auto& [line, said] : std::vector<std::pair<std::string_view, std::string>>{
             {"gh pr create", "exit=1 (3 ms)\nno remote"},
             {"gh pr create", "exit=0 (3 ms)\nno url here"},
             {"echo see gh-pr createx", "exit=0 (3 ms)\n/pull/3"},
             {"echo gh pr create", "exit=0 (3 ms)\nhttps://h/o/r/pull/3"},
             {"echo 'to land: gh pr merge 7'", "exit=0 (3 ms)"},
             {"echo 'then; gh pr merge 7'", "exit=0 (3 ms)"},
             {"NOTE=\"gh pr merge 7\" true", "exit=0 (3 ms)"},
             {"gh pr merge 7 --disable-auto", "exit=0 (3 ms)"},
             {"gh pr merge --help", "exit=0 (3 ms)"},
             {"gh pr merge 7", "exit=1 (9 ms)\nnot mergeable"},
             {"git push && gh pr merge 7", "exit=1 (9 ms)\nrejected"},
             {"gh pr view 7 --json state -q .state", "exit=0 (3 ms)\nMERGED"},
             {"gh api repos/o/r/pulls/7/merge", "exit=0 (3 ms)"}, // asks whether it is
             {"make test", "task t1 started (pgid 9)"},
             {"gh pr merge 7", "task t1 started (pgid 9)"},
             // It was there before: gh names it, and nothing was opened.
             {"gh pr create --fill && gh pr checks --watch",
              "exit=1 (9 ms)\na pull request for branch \"x\" into branch \"main\" already "
              "exists:" +
                  kSeven},
             // The URL is another command's: the create failed, or never ran.
             {"gh pr view 7 --json url -q .url && gh pr create --fill", "exit=1 (9 ms)" + kSeven},
             {"cat pr-url.txt; gh pr create --fill", "exit=1 (9 ms)" + kSeven},
             {"git commit -m 'as in PR 7' && gh pr create --fill",
              "exit=1 (9 ms)\n[x 1a2b3c4] as in https://github.com/o/r/pull/7\nno commits"},
             {"url=$(gh pr create --fill)", "exit=1 (9 ms)\nno commits"}}) {
        CAPTURE(line);
        CHECK(did(shell(line, said)).empty());
    }
    CHECK(forge(R"({"action":"create"})", "gh failed", true).empty());
    CHECK(
        forge(R"({"action":"merge"})", "PR #12 queued to merge (state OPEN) at head abc").empty());
}

TEST_CASE("app prs: pr_write says what it did", "[app]") {
    const auto made = forge(R"({"action":"create","title":"t","base":"dev"})",
                            "created PR #12 https://github.com/o/r/pull/12 (draft)\nnext: …");
    REQUIRE(made.size() == 1);
    CHECK(made[0] == PrAct{.did = Did::opened,
                           .number = 12,
                           .repo = "o/r",
                           .url = "https://github.com/o/r/pull/12",
                           .base = "dev"});
    for (const std::string_view how : {"", " (admin: a required review (REVIEW_REQUIRED))"}) {
        CAPTURE(how);
        const auto merged =
            forge(R"({"action":"merge"})",
                  std::format("PR #12 merged{}: merge sha abc (head d1e2 via squash)\nurl", how));
        REQUIRE(merged.size() == 1);
        CHECK(merged[0] == PrAct{.did = Did::merged, .number = 12, .head_sha = "d1e2"});
    }
    CHECK(forge(R"({"action":"merge"})",
                "PR #12 queued to merge (state OPEN) at head d1e2 via squash; not merged yet")
              .empty());
}

TEST_CASE("app prs: a PR is opened by the URL that gh prints for it", "[app]") {
    for (const auto& [line, said] : std::vector<std::pair<std::string_view, std::string>>{
             {"gh pr create --fill", "exit=0 (9 ms)" + kSeven},
             {"gh pr create --fill | tee url.txt", "exit=0 (9 ms)" + kSeven},
             {"gh pr create --fill 2>&1 | tail -1", "exit=0 (9 ms)" + kSeven},
             {"cat notes.md && gh pr create --fill", "exit=0 (9 ms)\nsee #6" + kSeven},
             // GitHub answers a push with a /pull/ link of its own.
             {"git push -u origin feat/x && gh pr create --fill",
              "exit=0 (9 ms)\nremote: Create a pull request for 'feat/x' on GitHub by visiting:\n"
              "remote:   https://github.com/o/r/pull/new/feat/x" +
                  kSeven},
             // What came after it on the line failed, or what gh did to it once it was there.
             {"git push -u origin x && gh pr create --fill && gh pr checks --watch",
              "exit=1 (9 s)" + kSeven + "\nbuild\tfail"},
             {"gh pr create --fill -a nobody", "exit=1 (9 s)" + kSeven + "\nnot found"}}) {
        CAPTURE(line);
        const auto acts = shell(line, said);
        CHECK(did(acts) == "opened 7");
        CHECK(acts.at(0).url == "https://github.com/o/r/pull/7");
        CHECK(acts.at(0).repo == "o/r");
    }
    // Which one is it, and was there one?
    CHECK(did(shell("gh pr view 6 --json url -q .url && gh pr create --fill",
                    "exit=0 (9 ms)\nhttps://github.com/o/r/pull/6" + kSeven)) == "opened");
    CHECK(did(shell("gh pr view 7 --json url -q .url || gh pr create --fill",
                    "exit=0 (9 ms)" + kSeven)) == "opened?");
    CHECK(did(shell("cat pr.txt; gh pr create --fill | cat", "exit=0 (9 ms)" + kSeven)) ==
          "opened?"); // the URL may be the file's
    CHECK(did(shell("gh -R o/other pr create --fill",
                    "exit=0 (9 ms)\nhttps://github.com/o/other/pull/9")) == "opened o/other 9");
}

TEST_CASE("app prs: one whose URL goes into a variable or a file is told without a number",
          "[app]") {
    const auto acts = shell("PR=$(gh pr create --fill); gh pr merge \"$PR\" --squash", kDone);
    CHECK(did(acts) == "opened?, asked");
    CHECK(acts.at(0).command == "PR=$(gh pr create --fill); gh pr merge \"$PR\" --squash");
    CHECK(acts.at(1).command == "gh pr merge \"$PR\" --squash");
    CHECK(did(shell("url=\"$(gh pr create --fill)\" && echo ok", kDone)) == "opened");
    CHECK(did(shell("gh pr create --fill > url.txt", kDone)) == "opened");
}

TEST_CASE("app prs: a merge in the shell is asked for, which proves none", "[app]") {
    for (const auto* const line : {"gh pr merge --squash --delete-branch 7",
                                   "gh pr merge '#7' -s",
                                   "gh pr merge 7 --auto --squash",
                                   "gh pr merge -t 'feat: 12 more' -b '' 7 --squash",
                                   "GH_TOKEN=\"$(cat t)\" gh pr merge 7",
                                   "timeout 60 gh pr merge 7 --squash",
                                   "cd a\ngh pr merge 7 --squash",
                                   "gh api -X PUT repos/{owner}/{repo}/pulls/7/merge"}) {
        CAPTURE(line);
        CHECK(did(shell(line, kDone)) == "asked 7");
    }
    // The line hides whether it worked, or whether it ran.
    for (const auto& [line, said] : std::vector<std::pair<std::string_view, std::string_view>>{
             {"gh pr merge 7 --squash | tail -3", kDone},
             {"gh pr merge 7 || gh pr view 7", kDone},
             {"gh pr merge 7; gh pr view 7", kDone},
             {"true || gh pr merge 7 || true", kDone},
             {"exit 0; gh pr merge 7", kDone},
             {"gh pr merge 7 && git pull", "exit=1 (9 ms)\nconflict"}}) { // the pull's, maybe
        CAPTURE(line);
        CHECK(did(shell(line, said)) == "asked 7?");
    }
    // Which one, the line does not say.
    for (const auto* const line :
         {"gh pr merge --squash", "gh pr merge feat/x --squash", "gh pr merge \"$PR\" --squash"}) {
        CAPTURE(line);
        CHECK(did(shell(line, kDone)) == "asked");
    }
    CHECK(did(shell("for n in 7 8; do gh pr merge $n -s; done", kDone)) == "asked?");
}

TEST_CASE("app prs: a line that names a repo says so", "[app]") {
    for (const auto* const line : {"gh -R o/r pr merge 7",
                                   "gh pr merge -R o/r 7 -d",
                                   "gh pr merge 7 --repo=https://github.com/o/r.git",
                                   "GH_REPO=github.com/o/r gh pr merge 7",
                                   "gh pr merge https://github.com/o/r/pull/7 --squash",
                                   "gh pr merge https://github.com/o/r/pull/7/files",
                                   "gh api -X PUT /repos/o/r/pulls/7/merge"}) {
        CAPTURE(line);
        CHECK(did(shell(line, kDone)) == "asked o/r 7");
    }
    CHECK(did(shell("gh pr merge 7 -R \"$REPO\"", kDone)) == "asked ? 7");
    CHECK(did(shell("gh pr merge https://ghe.example/o/r/pull/7", kDone)) ==
          "asked ghe.example/o/r 7");
    // Each on a line of its own checkout.
    const auto acts = shell("gh pr merge 7 -s && cd ../lib && gh pr merge 3 -s", kDone);
    REQUIRE(acts.size() == 2);
    CHECK(acts[0].dir.empty());
    CHECK(acts[1].dir == "../lib");
}
