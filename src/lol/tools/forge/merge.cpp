// pr_merge (contracts § 3b): checks the PR's status right before every merge and merges only that
// green head (--match-head-commit), so neither a push nor a regressed check, review or thread
// between the check and the merge can land. admin waives one thing of that gate, the review of a
// bot that had its 15 minutes and never reviewed the head (decision 007: a review rule, never a red
// check or an open finding). Before that the review may still come, so admin waits too.

#include "lol/tools/builtin.hpp"
#include "lol/tools/forge/common.hpp"
#include "lol/tools/services.hpp"

#include <format>
#include <string>
#include <utility>
#include <vector>

namespace lol::tools::forge {

namespace asio = boost::asio;

namespace {

asio::awaitable<ToolResult> run_pr_merge(const Args& args, Ctx& ctx) {
    auto* gh = ctx.services.gh;
    if (gh == nullptr) {
        co_return no_gh();
    }
    auto pr = co_await resolve_pr(*gh, opt_int(args, "pr"), ctx.cwd);
    if (!pr) {
        co_return fail(pr.error());
    }
    auto s = co_await fetch_status(*gh, *pr, ctx.cwd);
    if (!s) {
        co_return fail(std::format("not merged: {}", s.error()));
    }
    const auto block = co_await settle_status(*gh, *s, ctx.cwd);
    const bool admin = opt_bool(args, "admin");
    const auto& unreviewed = s->decision.missing_reviews;
    const bool waivable = s->decision.verdict == Verdict::stalled && !unreviewed.empty();
    const bool mergeable = s->decision.verdict == Verdict::green || (admin && waivable);
    if (!mergeable || s->facts.state != "OPEN") {
        co_return fail(std::format("not merged: PR #{} is not green\n{}", *pr, block));
    }
    const auto sha = s->facts.head_sha;
    std::string method = opt_str(args, "method");
    if (method.empty()) {
        method = "squash";
    }
    std::vector<std::string> argv{"pr",
                                  "merge",
                                  std::to_string(*pr),
                                  "--" + method,
                                  "--delete-branch",
                                  "--match-head-commit",
                                  sha};
    // Never gh's --admin: the verdict already refuses what GitHub blocks, so it could only merge
    // past a required check that turned red after the status was read.
    auto merged = co_await run_text(*gh, std::move(argv), ctx.cwd);
    if (!merged) {
        auto now_status = co_await fetch_status(*gh, *pr, ctx.cwd);
        std::string now = "status unavailable: ";
        if (now_status) {
            now = co_await settle_status(*gh, *now_status, ctx.cwd);
        } else {
            now += now_status.error();
        }
        co_return fail(std::format("not merged: {}\n{}", merged.error(), now));
    }
    const auto waived = unreviewed.empty()
                            ? std::string()
                            : std::format("\nmerged without the review of {} (admin): say so, and "
                                          "why, in the report",
                                          unreviewed);
    // Named argv: GCC 14 ICEs on a braced list with temporaries inside co_await.
    std::vector<std::string> view_argv{
        "pr", "view", std::to_string(*pr), "--json", "state,mergeCommit,url"};
    auto view = co_await run_json(*gh, std::move(view_argv), ctx.cwd);
    if (!view) {
        co_return ok(std::format("gh accepted the merge of PR #{} at head {} via {}, but its state "
                                 "could not be read back ({}): check with pr_status{}",
                                 *pr,
                                 sha,
                                 method,
                                 view.error(),
                                 waived));
    }
    const auto merge_sha = str_at(*view, {"mergeCommit", "oid"});
    const auto state = str_at(*view, {"state"});
    if (state != "MERGED") {
        // A merge queue (or auto-merge) took it: nothing is merged and the branch still exists.
        co_return ok(std::format("PR #{} queued to merge (state {}) at head {} via {}; not merged "
                                 "yet, branch kept until it lands\n{}{}",
                                 *pr,
                                 state.empty() ? "unknown" : state,
                                 sha,
                                 method,
                                 str_at(*view, {"url"}),
                                 waived));
    }
    co_return ok(std::format("PR #{} merged: merge sha {} (head {} via {}); branch deleted\n{}{}",
                             *pr,
                             merge_sha.empty() ? "pending" : merge_sha,
                             sha,
                             method,
                             str_at(*view, {"url"}),
                             waived));
}

} // namespace

constexpr std::string_view kSchema = R"json({
    "type": "object",
    "properties": {
        "pr": {
            "type": "integer",
            "description": "PR number (default: the current branch's PR)"
        },
        "method": {
            "type": "string",
            "enum": [
                "squash",
                "merge",
                "rebase"
            ],
            "description": "default squash"
        },
        "admin": {
            "type": "boolean",
            "description": "merge without a missing bot review (only when the user asked)"
        }
    }
})json";

Tool pr_merge_tool() {
    return Tool{
        .name = "pr_merge",
        .description =
            "Merge a PR (default: the current branch's): checks its status now and merges only "
            "that green head, then deletes the branch. Returns the merge sha, or "
            "the refusal with the current verdict so you know what to fix. admin:true waives "
            "a missing bot review (verdict stalled), only when the user explicitly asked to merge "
            "this PR without it; never a red check, an open finding or a rule of the forge.",
        .schema = schema(kSchema),
        .run = run_pr_merge,
    };
}

} // namespace lol::tools::forge
