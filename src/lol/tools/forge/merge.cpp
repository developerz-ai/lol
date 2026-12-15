// pr_merge (contracts § 3b): merges only a head sha pr_status saw green (--match-head-commit), so a
// push between the check and the merge can never land unchecked code.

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
    auto sha = gh->state().green(*pr);
    if (!sha) {
        auto s = co_await fetch_status(*gh, *pr, ctx.cwd);
        if (!s) {
            co_return fail(s.error());
        }
        const auto block = co_await settle_status(*gh, *s, ctx.cwd);
        if (s->decision.verdict != Verdict::green || s->facts.state != "OPEN") {
            co_return fail(std::format("not merged: PR #{} is not green\n{}", *pr, block));
        }
        sha = s->facts.head_sha;
    } else {
        // Green was seen earlier; a review thread opened since then must still stop the merge.
        auto threads = co_await fetch_threads(*gh, *pr, ctx.cwd);
        if (!threads) {
            co_return fail(std::format("not merged: listing review threads: {}", threads.error()));
        }
        if (const int open = unresolved_count(*threads); open > 0) {
            gh->state().clear_green(*pr);
            co_return fail(std::format(
                "not merged: PR #{} has {} unresolved review thread(s): answer each with pr_reply "
                "(it resolves the thread), then pr_status again",
                *pr,
                open));
        }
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
                                  *sha};
    if (opt_bool(args, "admin")) {
        argv.emplace_back("--admin");
    }
    auto merged = co_await run_text(*gh, std::move(argv), ctx.cwd);
    if (!merged) {
        gh->state().clear_green(*pr);
        auto s = co_await fetch_status(*gh, *pr, ctx.cwd);
        std::string now = "status unavailable: ";
        if (s) {
            now = co_await settle_status(*gh, *s, ctx.cwd);
        } else {
            now += s.error();
        }
        co_return fail(std::format("not merged: {}\n{}", merged.error(), now));
    }
    gh->state().clear_green(*pr);
    // Named argv: GCC 14 ICEs on a braced list with temporaries inside co_await.
    std::vector<std::string> view_argv{
        "pr", "view", std::to_string(*pr), "--json", "state,mergeCommit,url"};
    auto view = co_await run_json(*gh, std::move(view_argv), ctx.cwd);
    if (!view) {
        co_return ok(std::format(
            "merged PR #{} at head {} (merge sha unavailable: {})", *pr, *sha, view.error()));
    }
    const auto merge_sha = str_at(*view, {"mergeCommit", "oid"});
    const auto state = str_at(*view, {"state"});
    co_return ok(std::format("PR #{} {}: merge sha {} (head {} via {}); branch deleted\n{}",
                             *pr,
                             state == "MERGED" ? "merged" : "queued to merge (" + state + ")",
                             merge_sha.empty() ? "pending" : merge_sha,
                             *sha,
                             method,
                             str_at(*view, {"url"})));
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
            "description": "bypass branch rules (only when allowed)"
        }
    }
})json";

Tool pr_merge_tool() {
    return Tool{
        .name = "pr_merge",
        .description =
            "Merge a PR (default: the current branch's) — only the head sha pr_status saw green "
            "(it checks now when there is none), then deletes the branch. Returns the merge sha, "
            "or "
            "the forge's refusal with the current verdict so you know what to fix. admin:true only "
            "when the repo's instructions or the user allow it.",
        .schema = schema(kSchema),
        .run = run_pr_merge,
    };
}

} // namespace lol::tools::forge
