// pr_write merge (contracts § 3b): checks the PR's status right before every merge and merges only
// that green head (--match-head-commit), so neither a push nor a regressed check, review or thread
// between the check and the merge can land. When all that is missing is the review of a bot that
// will not come, `reviewed` merges the head lol reviewed itself (decision 007). A head the base
// branch has moved past is updated, not merged: its checks never ran on top of the new commits.

#include "lol/tools/builtin.hpp"
#include "lol/tools/forge/common.hpp"
#include "lol/tools/services.hpp"

#include <cctype>
#include <charconv>
#include <expected>
#include <filesystem>
#include <format>
#include <string>
#include <string_view>
#include <system_error>
#include <utility>
#include <vector>

namespace lol::tools::forge {

namespace asio = boost::asio;

namespace {

// A branch name as one path segment of a REST URL: '/' stays, as GitHub's compare reads it.
std::string url_segment(std::string_view name) {
    std::string out;
    for (const char ch : name) {
        const auto c = static_cast<unsigned char>(ch);
        if ((std::isalnum(c) != 0) || ch == '-' || ch == '_' || ch == '.' || ch == '/') {
            out += ch;
        } else {
            out += std::format("%{:02X}", c);
        }
    }
    return out;
}

std::string_view trim(std::string_view s) {
    const auto first = s.find_first_not_of(" \t\r\n");
    if (first == std::string_view::npos) {
        return {};
    }
    return s.substr(first, s.find_last_not_of(" \t\r\n") - first + 1);
}

// Commits on the base branch, read now, that `head` lacks.
asio::awaitable<std::expected<long long, std::string>>
behind_base(GhRunner& gh, const PrFacts& f, const std::filesystem::path& cwd) {
    if (f.base_ref.empty()) {
        co_return std::unexpected(std::string("the status names no base branch"));
    }
    std::vector<std::string> argv{"api",
                                  std::format("repos/{{owner}}/{{repo}}/compare/{}...{}",
                                              url_segment(f.base_ref),
                                              f.head_sha),
                                  "--jq",
                                  ".behind_by"};
    auto out = co_await run_text(gh, std::move(argv), cwd);
    if (!out) {
        co_return std::unexpected(
            std::format("cannot compare with {}: {}", f.base_ref, out.error()));
    }
    long long n = -1;
    const auto text = trim(*out);
    const auto [end, ec] = std::from_chars(text.data(), text.data() + text.size(), n);
    if (ec != std::errc{} || end != text.data() + text.size() || n < 0) {
        co_return std::unexpected(
            std::format("cannot compare with {}: no commit count in \"{}\"", f.base_ref, text));
    }
    co_return n;
}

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
    // Green checks on a head the base moved past never ran on top of the base's new commits: two
    // PRs green alone can break it together. A merge queue builds on the tip itself.
    if (!s->facts.merge_queue) {
        const auto behind = co_await behind_base(*gh, s->facts, ctx.cwd);
        if (!behind) {
            co_return fail(std::format("not merged: {}\n{}", behind.error(), block));
        }
        if (*behind > 0) {
            const auto why = std::format(
                "{} has {} commit(s) that head {} lacks: its checks never ran on top of them",
                s->facts.base_ref,
                *behind,
                sha.substr(0, 9));
            std::vector<std::string> update{"pr", "update-branch", std::to_string(*pr)};
            if (auto updated = co_await run_text(*gh, std::move(update), ctx.cwd); !updated) {
                co_return fail(std::format("not merged: {}, and updating the branch failed: {}. "
                                           "Merge {} into the branch, resolve, push, then "
                                           "pr {{action: \"wait\"}} and merge again",
                                           why,
                                           updated.error(),
                                           s->facts.base_ref));
            }
            co_return fail(std::format("not merged: {}. Updated the branch to include them, so "
                                       "its checks run again: pr {{action: \"wait\"}}, then merge "
                                       "again",
                                       why));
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
