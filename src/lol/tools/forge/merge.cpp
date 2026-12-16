// pr_write merge (contracts § 3b): checks the PR's status right before every merge and merges only
// that green head (--match-head-commit), so neither a push nor a regressed check, review or thread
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

constexpr std::size_t kMinShaPrefix = 7; // git's own short form

} // namespace

asio::awaitable<ToolResult> pr_merge_action(const Args& args, Ctx& ctx) {
    auto* gh = ctx.services.gh;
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
    // The user waived the review of the head they were shown, not of one pushed since.
    if (const auto shown = opt_str(args, "head");
        waivable && (shown.size() < kMinShaPrefix || !sha.starts_with(shown))) {
        co_return fail(
            shown.empty()
                ? std::format("not merged: admin needs `head`, the sha the user agreed to merge "
                              "without the review of {}",
                              unreviewed)
                : std::format("not merged: the user's go-ahead was for head {}, and the head is "
                              "now {}: report it and ask again\n{}",
                              shown,
                              sha,
                              block));
    }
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
                            : std::format("\nwithout the review of {} (admin): say so, and "
                                          "why, in the report",
                                          unreviewed);
    // Named argv: GCC 14 ICEs on a braced list with temporaries inside co_await.
    std::vector<std::string> view_argv{
        "pr", "view", std::to_string(*pr), "--json", "state,mergeCommit,url"};
    auto view = co_await run_json(*gh, std::move(view_argv), ctx.cwd);
    if (!view) {
        co_return ok(std::format("gh accepted the merge of PR #{} at head {} via {}, but its state "
                                 "could not be read back ({}): check with pr {{pr: {}}}{}",
                                 *pr,
                                 sha,
                                 method,
                                 view.error(),
                                 *pr,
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

} // namespace lol::tools::forge
