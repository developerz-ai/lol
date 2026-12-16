// pr_write merge (contracts § 3b): checks the PR's status right before every merge and merges only
// that green head (--match-head-commit), so neither a push nor a regressed check, review or thread
// between the check and the merge can land. When all that is missing is the review of a bot that
// will not come, `reviewed` merges the head lol reviewed itself (decision 007).

#include "lol/tools/builtin.hpp"
#include "lol/tools/forge/common.hpp"
#include "lol/tools/services.hpp"

#include <format>
#include <string>
#include <utility>
#include <vector>

namespace lol::tools::forge {

namespace asio = boost::asio;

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
    const auto block = (co_await settle_status(*gh, *s, ctx.cwd)).text;
    const auto& unreviewed = s->decision.missing_reviews;
    const auto sha = s->facts.head_sha;
    const bool by_lol = s->decision.verdict == Verdict::unreviewed;
    if (s->facts.state != "OPEN" || (s->decision.verdict != Verdict::green && !by_lol)) {
        co_return fail(std::format("not merged: PR #{} is not green\n{}", *pr, block));
    }
    // The head that was looked at, not one pushed since.
    if (by_lol && opt_str(args, "reviewed") != sha) {
        co_return fail(std::format(
            "not merged: nobody reviewed this head. Review it, then pass its full sha as "
            "`reviewed`\n{}",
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
            now = (co_await settle_status(*gh, *now_status, ctx.cwd)).text;
        } else {
            now += now_status.error();
        }
        co_return fail(std::format("not merged: {}\n{}", merged.error(), now));
    }
    const auto waived = unreviewed.empty()
                            ? std::string()
                            : std::format("\nwithout the review of {}: say in the report that "
                                          "lol reviewed it itself, and why",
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
