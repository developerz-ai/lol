// A merge through the shell (09 § Guards).
#include "lol/guards/guards.hpp"

#include "support/temp_dir.hpp"

#include <catch2/catch_test_macros.hpp>

#include <filesystem>
#include <format>
#include <string>
#include <string_view>
#include <variant>

using namespace lol::guards;

namespace {

constexpr std::string_view kRefused =
    "not run: merge a PR with pr_write {action: \"merge\", pr: <number>}";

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
        CHECK(refusal(merges).starts_with(kRefused));
    }
    // Also where only the shell or GitHub knows which PR it is.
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
        CHECK(refusal(merges).starts_with(kRefused));
    }
}

TEST_CASE("guards: the refusal of a merge guesses neither the PR nor its repository", "[guards]") {
    // Failure first: it named both, and a `cd "$W"`, an exported GH_REPO or a commit's text made
    // them another one's, which `pr_write` would then have merged.
    const lol::test::TempDir dir;
    const auto root = std::filesystem::canonical(dir.path()) / "repo";
    std::filesystem::create_directories(root / ".git");
    std::filesystem::create_directories(root / "src");
    std::filesystem::create_directories(root.parent_path() / "other" / ".git");
    const auto said = [&root](std::string_view line) {
        const auto verdict = lol::guards::inspect_command(
            line, {.repo_root = root, .cwd = root, .scratch = root / "tmp" / "lol"});
        const auto* const redirect = std::get_if<lol::guards::Redirect>(&verdict);
        return redirect == nullptr ? std::string() : redirect->message;
    };
    const auto plain = said("gh pr merge 7 --squash");
    INFO(plain);
    CHECK(plain.starts_with(kRefused));
    CHECK(plain.contains("For a PR of another repository add `dir`, a checkout of it"));
    CHECK(plain.contains(std::format("clone it into {}", (root / "tmp" / "lol").string())));
    CHECK(plain.contains("only the user merges past"));
    for (
        const std::string_view line : {
            "cd ../other && gh pr merge 7",
            "cd src; cd - && gh pr merge 7",
            "W=../other; cd \"$W\" && gh pr merge 7",
            "env -C ../other gh pr merge 7",
            "bash -c 'cd ../other && gh pr merge 7'",
            "export GH_REPO=o/r; gh pr merge 7",
            "gh pr merge 7 -R $(cat r)",
            "gh pr merge 7 -sdRo/r",
            "gh pr merge -sR o/r -- 7",
            "gh pr merge 7 --subject '-Ro/x'",
            "gh pr merge 7 --squash --body 'See https://github.com/o/other/pull/3'",
            "gh pr merge 7 --disable-auto=false --squash",
            "gh pr merge 7 --disable-auto --squash --disable-auto=false",
            "gh pr merge 7 --squash --help=false",
            "gh pr merge 7 --body --help",
            "gh pr merge https://github.com/acme/pull/pull/7",
            "gh pr merge pulls/7/merge", // a branch of that name
            "gh api -XPUT -f m=repos/o/x/pulls/3/merge repos/{owner}/{repo}/pulls/7/merge",
            "gh api --method=put https://git.corp.test/api/v3/repos/o/r/pulls/7/merge",
            "gh api -X PUT repos/acme/pulls/pulls/7/merge",
            "gh api -X PUT repos/contents/contents/pulls/7/merge",
            "gh api -X PUT \"repos/$(cat r)/pulls/7/merge\"",
            R"j(gh api graphql -f query='mutation { a(t: "# \" \\") mergePullRequest(x: 1) }')j",
            "gh api graphql -f query='mutation { # lands it\n mergePullRequest(input: {}) }'",
            "gh api -X PUT repos/o/r/pulls/7/merge#x",
            "EP=repos/o/r/pulls/7/merge; gh api -X PUT $EP",
            "API=repos/o/r/pulls; for n in 7 8; do gh api -X PUT $API/$n/merge; done",
            "API=repos/o/r/pulls; while read -r n; do gh api -X PUT \"$API/$n/merge\"; done < prs",
            "gh api -X PUT \"repos/$R/pulls/$N/merge\"",
            "M=PUT; gh api -X \"$M\" repos/o/r/pulls/7/merge",
            "Q='mutation { mergePullRequest(input: {}) { id } }'; gh api graphql -f query=\"$Q\"",
            R"j(Q="mutation{mergePullRequest(input:{id:\"$ID\"}){id}}"; gh api graphql -f query="$Q")j",
            "gh api /graphql -f query='mutation { mergePullRequest(input: {}) { id } }'",
            "gh api graphql -f query='mutation mergePullRequest { mergePullRequest(x: 1) }'",
            R"j(gh api graphql --input - <<< '{"query":"mutation { mergePullRequest(input: {}) }"}')j",
            "gh api graphql -F query=@- <<< 'mutation { mergePullRequest(input: {}) }'",
            R"j(gh api graphql -f query='mutation { a(t: """x \"""" """) mergePullRequest(x: 1) }')j",
        }) {
        CAPTURE(line);
        CHECK(said(line) == plain);
    }
}

TEST_CASE("guards: what only speaks of a merge, or takes one back, runs", "[guards]") {
    for (const auto* fine : {
             "gh pr merge --help",
             "gh pr merge -h",
             "gh pr merge 7 -h=false", // gh knows no such option, and says how it is used
             "gh api graphql -f query='query mergePullRequest($n: Int!) { x(number: $n) }'",
             "echo docs | xargs grep -rn 'gh pr merge'",
             "find . -name '*.md' -exec grep -l 'gh pr merge' {} +",
             "gh pr merge 7 --disable-auto",
             "gh api repos/o/r/pulls/7/merge", // asks whether it is merged
             "gh api repos/o/r/pulls/7/merge -H 'X-Note: -XPUT'",
             "gh api -X PUT repos/o/r/contents/a -f message=repos/o/r/pulls/7/merge",
             "gh api -X PUT repos/o/r/contents/pulls/7/merge -f content=YQ==", // a file there
             "gh pr merge 7 --disable-auto=false --disable-auto",
             "gh api graphql -f query='{ x } # mergePullRequest(input: {})'",
             R"j(gh api graphql -f query='mutation { addComment(body: "mergePullRequest(x)") }')j",
             R"j(gh api graphql -f query='mutation { a(b: """say "mergePullRequest(x)" """) }')j",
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
