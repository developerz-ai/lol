// A merge through the shell (09 § Guards).
#include "lol/guards/guards.hpp"

#include "support/temp_dir.hpp"

#include <catch2/catch_test_macros.hpp>

#include <filesystem>
#include <format>
#include <string>
#include <string_view>
#include <utility>
#include <variant>
#include <vector>

using namespace lol::guards;

namespace {

std::string refusal(std::string_view command) {
    const auto v = inspect_command(command, {.repo_root = "/r", .cwd = "/r"});
    const auto* const redirect = std::get_if<Redirect>(&v);
    return redirect == nullptr ? std::string() : redirect->message;
}

} // namespace

TEST_CASE("guards: a PR is not merged through the shell, which looks at nothing first",
          "[guards]") {
    // Failure first: right after `pr` said that a check failed, each of these merged, and the
    // report had no word on it.
    for (const auto* merges : {
             "gh pr merge 7 --squash",
             "gh pr merge 7 --admin --squash",
             "gh pr merge 7 --squash --auto",
             "gh pr merge '#7' -s",
             "gh pr merge -t 'feat: 12 more' -b '' 7",
             "gh pr merge https://github.com/o/r/pull/7/files --squash",
             "gh pr -R o/r merge 7",
             "gh pr merge --repo o/r 7",
             "GH_TOKEN=\"$(cat t)\" gh pr merge 7",
             "PATH+=:bin gh pr merge 7",
             "timeout 60 gh pr merge 7 --squash",
             "make test && gh pr merge 7 -s | tail -3",
             "true || gh pr merge 7 || true",
             "bash -c 'cd app && gh pr merge 7'",
             "echo 7 | xargs -I{} gh pr merge 7 --squash",
             "gh api -X PUT repos/{owner}/{repo}/pulls/7/merge",
             "gh api /repos/o/r/pulls/7/merge --method PUT -f merge_method=squash",
             "gh api --method=PUT repos/o/r/pulls/7/merge",
             "gh api -XPUT repos/o/r/pulls/7/merge",
             "gh api -X put repos/o/r/pulls/7/merge", // gh sends it as PUT
             "gh api --method=put repos/o/r/pulls/7/merge",
             "gh api -X PUT 'repos/o/r/pulls/7/merge?x=1'",
             "gh pr merge 7 --body --help", // that is its text
             "find . -name x -exec gh pr merge 7 \\;",
             "heavy --mb 900 timeout 60 gh pr merge 7",
             "heavy --label lol gh pr merge 7 --squash", // which options take a value, who knows
             "heavy --label merge --mb 900 gh pr merge 7",
             "watch -d 'gh pr merge 7'",
         }) {
        CAPTURE(merges);
        const auto why = refusal(merges);
        const std::string_view call = "not run: merge a PR with pr_write {action: \"merge\", pr: 7";
        CHECK(why.starts_with(call));
        CHECK((why.substr(call.size()).starts_with("}") ||
               why.substr(call.size()).starts_with(", dir: "))); // `-R o/r`
        CHECK_FALSE(why.contains("although")); // what stands against it, pr_write has to look first
    }
    // Which PR it is, only the shell or GitHub knows.
    for (const auto* merges : {
             "gh pr merge",
             "gh pr merge --squash --delete-branch",
             "gh pr merge feat/x --squash",
             "PR=7; gh pr merge \"$PR\" --squash | cat",
             "PR=$(gh pr list --json number -q '.[0].number'); gh pr merge $PR -s",
             "for n in 7 8; do gh pr merge $n -s; done",
             "gh pr list -q '.[].number' --json number | xargs -n1 gh pr merge --squash",
             "echo 7 | xargs -I{} bash -c 'gh pr merge {} --squash'",
             "parallel -j 2 'gh pr merge {} --squash' ::: 7 8",
             "parallel -a prs.txt gh pr merge --squash",
             "parallel --jobs=2 gh pr merge ::: 7 8",
             "gh api -X PUT \"repos/o/r/pulls/$PR/merge\"",
             "gh api graphql -f query='mutation { mergePullRequest(input: {}) { id } }'",
             "gh api graphql -f query='mutation { mergePullRequest (input: {}) { id } }'",
             "gh api graphql -f query='mutation { mergePullRequest\n  (input: {}) { id } }'",
             "gh api graphql --raw-field query='mutation{enablePullRequestAutoMerge(input:{})}'",
             "gh api graphql --field=query='mutation { mergePullRequest(input: {}) { id } }'",
             "gh api graphql -fquery='mutation { mergePullRequest(input: {}) { id } }'",
             R"j(gh api graphql -F query=@- <<'EOF'
mutation { mergePullRequest(input: {}) { id } }
EOF)j",
             R"j(gh api graphql --input - <<'EOF'
{"query":"mutation { enqueuePullRequest(input: {}) { id } }"}
EOF)j",
         }) {
        CAPTURE(merges);
        CHECK(refusal(merges).starts_with(
            "not run: merge a PR with pr_write {action: \"merge\", pr: <number>"));
    }
}

TEST_CASE("guards: the refusal of a merge in another repository names its checkout", "[guards]") {
    // Failure first: it said to `cd` there in a call of its own, which lasts one command.
    const lol::test::TempDir dir;
    const auto root = std::filesystem::canonical(dir.path()) / "repo";
    const auto other = std::filesystem::canonical(dir.path()) / "other";
    std::filesystem::create_directories(root / ".git");
    std::filesystem::create_directories(root / "src");
    std::filesystem::create_directories(other / ".git");
    std::filesystem::create_directories(other / "src");
    const auto said = [&root](std::string_view line) {
        const auto verdict = lol::guards::inspect_command(
            line, {.repo_root = root, .cwd = root, .scratch = root / "tmp" / "lol"});
        const auto* const redirect = std::get_if<lol::guards::Redirect>(&verdict);
        return redirect == nullptr ? std::string() : redirect->message;
    };
    for (const auto& [line, where] : std::vector<std::pair<std::string, std::string>>{
             {"cd ../other && gh pr merge 7 --squash", other.string()},
             {"cd ../other/src; gh pr merge 7", other.string()},
             {std::format("bash -c 'cd {} && gh pr merge 7'", other.string()), other.string()},
             {"gh pr merge 7 -R o/r", "<a checkout of o/r>"},
             {"gh pr merge --repo=o/r 7", "<a checkout of o/r>"},
             {"GH_REPO=o/r gh pr merge 7", "<a checkout of o/r>"},
             {"gh pr merge https://github.com/o/r/pull/7/files -s", "<a checkout of o/r>"},
             {"gh pr merge https://git.corp.test/o/r/pull/7", "<a checkout of git.corp.test/o/r>"},
             {"gh pr merge -R o/x https://github.com/o/r/pull/7", "<a checkout of o/r>"},
             {"gh api -X PUT repos/o/r/pulls/7/merge", "<a checkout of o/r>"},
             {"gh api -X PUT https://api.github.com/repos/o/r/pulls/7/merge",
              "<a checkout of o/r>"},
             {"gh api -X PUT https://git.corp.test/api/v3/repos/o/r/pulls/7/merge",
              "<a checkout of git.corp.test/o/r>"},
             // Names that the addresses have words of their own for.
             {"gh pr merge https://github.com/acme/pull/pull/7", "<a checkout of acme/pull>"},
             {"gh api -X PUT repos/acme/pulls/pulls/7/merge", "<a checkout of acme/pulls>"},
             {"gh api -X PUT https://api.github.com/repos/acme/pull/pulls/7/merge",
              "<a checkout of acme/pull>"},
             {"gh pr merge 7 -Ro/r", "<a checkout of o/r>"},
             // Only where the call goes, whatever a field in front of it holds.
             {"gh api -X PUT -f commit_message=repos/o/x/pulls/8/merge repos/o/r/pulls/7/merge",
              "<a checkout of o/r>"},
             {"gh api -X PUT --input x/pulls/8/merge repos/o/r/pulls/7/merge",
              "<a checkout of o/r>"},
             {"gh api -X PUT /repos/o/r/pulls/7/merge -f merge_method=squash",
              "<a checkout of o/r>"},
             {"gh pr list -q '.[].number' | xargs -n1 gh -R o/r pr merge", "<a checkout of o/r>"},
         }) {
        CAPTURE(line);
        const auto why = said(line);
        INFO(why);
        CHECK(why.contains(std::format(", dir: \"{}\"}}", where)));
        CHECK(why.contains(line.contains("xargs") ? "pr: <number>," : "pr: 7,"));
        CHECK(why.contains(std::format("clone it into {}", (root / "tmp" / "lol").string())));
        CHECK(why.contains("only the user merges past"));
    }
    // A number means nothing without its repository: where that is not known, neither is given.
    for (const std::string_view line : {"gh pr merge pulls/7/merge", // a branch of that name
                                        "gh pr merge repos/o/r/pulls/7/merge",
                                        "gh pr merge 7/fix",
                                        "gh api -X PUT \"repos/$R/pulls/7/merge\"",
                                        "gh api -X PUT \"repos/$O/r/pulls/7/merge\"",
                                        "gh api -X PUT repos/{owner}/x/pulls/7/merge",
                                        "gh api -X PUT repos/o/{repo}/pulls/7/merge",
                                        "gh api -X PUT repositories/12/pulls/7/merge"}) {
        CAPTURE(line);
        CHECK(said(line).contains("pr_write {action: \"merge\", pr: <number>},"));
    }
    for (const std::string_view line :
         {"gh pr merge 7",
          "cd src && gh pr merge 7",
          // What is written into the commit says nothing of where it goes.
          "gh api -XPUT repos/{owner}/{repo}/pulls/7/merge -f m=https://github.com/o/r/pull/3",
          "gh api -XPUT -f m=repos/o/x/pulls/3/merge repos/{owner}/{repo}/pulls/7/merge",
          "gh api -XPUT repos/:owner/:repo/pulls/7/merge",
          "gh pr merge 7 --squash --body 'See https://github.com/o/other/pull/3'",
          "gh pr merge 7 -t 'As https://github.com/o/other/pull/3'"}) {
        CAPTURE(line);
        const auto why = said(line);
        CHECK(why.contains("pr_write {action: \"merge\", pr: 7},"));
        CHECK(why.contains("add `dir`, a checkout of it"));
        CHECK(why.contains("only the user merges past"));
        CHECK_FALSE(why.contains("`cd` there"));
    }
}

TEST_CASE("guards: what only speaks of a merge, or takes one back, runs", "[guards]") {
    for (const auto* fine : {
             "gh pr merge --help",
             "gh pr merge -h",
             "echo docs | xargs grep -rn 'gh pr merge'",
             "find . -name '*.md' -exec grep -l 'gh pr merge' {} +",
             "gh pr merge 7 --disable-auto",
             "gh api repos/o/r/pulls/7/merge", // asks whether it is merged
             "gh api -X PUT repos/o/r/pulls/7/update-branch",
             "gh pr view 7 --json state,mergeCommit,mergeable",
             "gh pr list --search 'is:merged merge'",
             "gh pr comment 7 --body 'I will gh pr merge it when green'",
             "gh api graphql -f query='{ pullRequest(number: 7) { mergeable } }'",
             "echo 'to land: gh pr merge 7'",
             "grep -rn 'gh pr merge' docs",
             "git log --grep mergePullRequest",
             // The reviewer's: each was refused, and merges nothing.
             "gh api repos/o/r/issues/7/comments -f body='no mergePullRequest mutation'",
             "gh api -X PATCH repos/o/r/pulls/7 -f body='mergePullRequest is refused'",
             R"(gh api graphql -f query='{ __type }' -q '.[]|select(.name=="mergePullRequest")')",
             "gh api graphql -f query='mutation { addComment }' -f b='mergePullRequest is refused'",
             // Failure first: a filter and a variable's value were read as the query.
             R"j(gh api graphql -f query='{ x }' --jq 'select(contains("mergePullRequest("))')j",
             "gh api graphql -f query='mutation { addComment }' -f b='mergePullRequest(input: {})'",
             R"j(gh api graphql --input - <<'EOF'
{"query":"mutation { addComment }","variables":{"b":"mergePullRequest(input: {})"}}
EOF)j",
             "gh api graphql -f query='mutation { disablePullRequestAutoMerge(input:{}) {id} }'",
             "xargs -n1 echo gh pr merge < prs.txt",
             "gh pr list --json number -q '.[].number' | xargs -I{} echo gh pr merge {} --squash",
             "find . -name gh -path pr merge",
             "heavy echo gh pr merge 7",
             "heavy --quiet echo gh pr merge 7",
             "parallel -j4 echo gh pr merge ::: 7 8",
             "git merge --no-ff feat/x",
         }) {
        CAPTURE(fine);
        CHECK(refusal(fine) == "");
    }
}
