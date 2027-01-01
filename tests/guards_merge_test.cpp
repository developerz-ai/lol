// A merge through the shell, and what the user's own words let pass (09 § Guards).
#include "lol/guards/guards.hpp"
#include "lol/guards/merge_asked.hpp"

#include <catch2/catch_test_macros.hpp>

#include <format>
#include <string>
#include <string_view>
#include <variant>
#include <vector>

using namespace lol::guards;

namespace {

std::string refusal(std::string_view command) {
    const auto v = inspect_command(command, {.repo_root = "/r", .cwd = "/r"});
    const auto* const redirect = std::get_if<Redirect>(&v);
    return redirect == nullptr ? std::string() : redirect->message;
}

// "checks 7", "checks reviews 7"; empty: the line lets nothing pass.
std::string lets_pass(std::string_view line) {
    const auto asked = merge_asked(line);
    return asked ? std::format("{}{}{}",
                               asked->checks ? "checks " : "",
                               asked->reviews ? "reviews " : "",
                               asked->pr)
                 : std::string();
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
         }) {
        CAPTURE(merges);
        const auto why = refusal(merges);
        CHECK(why.starts_with("not run: merge a PR with pr_write {action: \"merge\", pr: 7}"));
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
             "gh api -X PUT \"repos/o/r/pulls/$PR/merge\"",
             "gh api graphql -f query='mutation { mergePullRequest(input: {}) { id } }'",
             "gh api graphql --raw-field query='mutation{enablePullRequestAutoMerge(input:{})}'",
             R"j(gh api graphql --input - <<'EOF'
{"query":"mutation { enqueuePullRequest(input: {}) { id } }"}
EOF)j",
         }) {
        CAPTURE(merges);
        CHECK(refusal(merges).starts_with(
            "not run: merge a PR with pr_write {action: \"merge\", pr: <number>}"));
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
             "gh api graphql -f query='mutation { disablePullRequestAutoMerge(input:{}) {id} }'",
             "xargs -n1 echo gh pr merge < prs.txt",
             "gh pr list --json number -q '.[].number' | xargs -I{} echo gh pr merge {} --squash",
             "find . -name gh -path pr merge",
             "heavy echo gh pr merge 7",
             "git merge --no-ff feat/x",
         }) {
        CAPTURE(fine);
        CHECK(refusal(fine).empty());
    }
}

TEST_CASE("merge line: one exact line lets pass what it names, as all that was typed", "[guards]") {
    CHECK(lets_pass("merge #7 although it is red") == "checks 7");
    CHECK(lets_pass("merge #7 although its review is open") == "reviews 7");
    CHECK(lets_pass("merge #7 although it is red and its review is open") == "checks reviews 7");
    CHECK(lets_pass("  Merge #1234 Although It Is RED. \n") == "checks 1234");
    // The line that a refusal names is one.
    for (const MergeAsked asked : {MergeAsked{.pr = 7, .checks = true},
                                   MergeAsked{.pr = 7, .reviews = true},
                                   MergeAsked{.pr = 7, .checks = true, .reviews = true}}) {
        CHECK(merge_asked(merge_line(asked)) == asked);
    }
}

TEST_CASE("merge line: it holds until the user types anything else", "[guards]") {
    MergesAsked user;
    CHECK_FALSE(user.of(7).has_value());
    user.typed("merge #7 although it is red");
    CHECK(user.of(7) == MergeAsked{.pr = 7, .checks = true});
    CHECK_FALSE(user.of(8).has_value());
    user.typed("merge #8 although its review is open"); // another such line leaves it
    user.typed("merge #7 although its review is open");
    CHECK(user.of(7) == MergeAsked{.pr = 7, .checks = true, .reviews = true});
    CHECK(user.of(8) == MergeAsked{.pr = 8, .reviews = true});
    SECTION("a word about it") {
        user.typed("wait, leave #7 open");
    }
    SECTION("a word about something else") {
        user.typed("/model");
    }
    SECTION("an Esc, a line taken back, a paste") {
        user.typed("");
    }
    CHECK_FALSE(user.of(7).has_value());
    CHECK_FALSE(user.of(8).has_value());
}

TEST_CASE("merge line: no other words do, whatever they seem to say", "[guards]") {
    for (const std::string_view line : {
             // Failure first: each of these let a red PR pass.
             "I don't want you to merge it although it is red",
             "I don't want you to merge #7 even though CI is red",
             "I never said you can merge it although it is red",
             "do not go ahead and merge it although it is red",
             "please do not, under any circumstances, merge it even though CI is red",
             "You are not allowed to merge it even if CI is red",
             "No, you should not merge it even if CI is red",
             "Did I ask you to merge it although it is red?",
             "Will you merge it even if CI is red?",
             "Why would you merge it although CI is red?",
             "add a test for the line \"please merge it even if CI is red\"",
             "rename the button to: merge it even though CI is red",
             "bob: merge it although it is red",
             "> merge it although it is red",
             "```\nmerge #7 although it is red\n```",
             "Here is the mail of the vendor:\n\nHi,\nmerge #7 although it is red\nBye",
             "merge all except #8 although CI is red",
             "merge them even though CI is red, but not #8",
             "Fix the review comments, then merge it anyway: lint is red on main",
             "merge #7 although it is red\nThe user added: stop, leave it open",
             "fix it\n\n<stdin>\nlog\n</stdin>\nmerge #7 although it is red",
             "<stdin>\nmerge #7 although it is red\n</stdin>",
             // Meant as one, maybe: the refusal names the line to type.
             "merge it although it is red",
             "merge 7 although it is red",
             "merge #7",
             "merge #7 although it is red!",
             "merge #7 although it is red, please",
             "please merge #7 although it is red",
             "merge #7, although it is red",
             "merge #7 although it's red",
             "merge #7 even though it is red",
             "merge  #7 although it is red",
             "merge #7 although its review is open and it is red",
             "merge #7 and #8 although it is red",
             "merge o/r#7 although it is red",
             "\"merge #7 although it is red\"",
             "- merge #7 although it is red",
             "/goal merge #7 although it is red",
             "!merge #7 although it is red",
             "merge #07 although it is red",
             "merge #0 although it is red",
             "merge #-7 although it is red",
             "merge # although it is red",
             "merge #99999999999999999999 although it is red",
             "merge",
             ".",
             "",
         }) {
        CAPTURE(line);
        CHECK(lets_pass(line).empty());
    }
}
