// pr_write merge (contracts § 3b): checks the PR's status right before every merge and merges only
// that green head (--match-head-commit), so neither a push nor a regressed check or thread between
// the check and the merge can land. Green is CI green and every thread resolved: no review is
// waited for (decision 007). When GitHub still refuses for a branch rule that is no check and no
// thread (a required review nobody can give), the merge is retried as an admin, and only by one;
// never on a base with a merge queue, which it would jump. What GitHub says after a failed call
// decides: merged at the green head is merged. The head branch is deleted on GitHub in a call of
// its own, so the user's checkout never moves, and only while its tip is the merged head.
// A head the base branch has moved past is updated, not merged: its checks never ran on top of
// the new commits.

#include "lol/tools/builtin.hpp"
#include "lol/tools/forge/common.hpp"
#include "lol/tools/services.hpp"

#include <charconv>
#include <expected>
#include <filesystem>
#include <format>
#include <optional>
#include <string>
#include <string_view>
#include <system_error>
#include <utility>
#include <vector>

namespace lol::tools::forge {

namespace asio = boost::asio;
namespace json = boost::json;

namespace {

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

std::string first_line(std::string_view text) {
    return std::string(trim(text.substr(0, text.find('\n'))));
}

// Does the gh login hold the ADMIN role on the repository? Else why it may not merge past a rule.
// The role is read once per session (repo_info).
asio::awaitable<std::expected<void, std::string>> is_admin(GhRunner& gh,
                                                           const std::filesystem::path& cwd) {
    auto repo = co_await repo_info(gh, cwd);
    if (!repo) {
        co_return std::unexpected(
            std::format("the permission could not be read: {}", repo.error()));
    }
    const auto& role = repo->viewer_permission;
    if (role != "ADMIN") {
        co_return std::unexpected(std::format(
            "the gh login is {}, not ADMIN", role.empty() ? std::string("of unknown role") : role));
    }
    co_return std::expected<void, std::string>{};
}

// The PR as GitHub has it now: state, head, merge commit, url.
asio::awaitable<std::expected<json::value, std::string>>
read_back(GhRunner& gh, std::int64_t pr, const std::filesystem::path& cwd) {
    // Named argv: GCC 14 ICEs on a braced list with temporaries inside co_await.
    std::vector<std::string> argv{
        "pr", "view", std::to_string(pr), "--json", "state,headRefOid,mergeCommit,url"};
    co_return co_await run_json(gh, std::move(argv), cwd);
}

// The merged PR's head branch, deleted on GitHub alone: the user's checkout and local branches
// are not touched. Only while its tip is still the merged head: a commit pushed since would go
// with it. GitHub's REST has no compare-and-delete, so the tip is read right before the delete.
// Says what became of it.
asio::awaitable<std::string>
delete_head(GhRunner& gh, const PrFacts& f, const std::filesystem::path& cwd) {
    if (f.head_ref.empty() || f.head_ref == f.base_ref) {
        co_return "branch kept: GitHub named no head branch to delete";
    }
    if (f.cross_repo) {
        co_return std::format("branch kept: {} lives in a fork", f.head_ref);
    }
    std::vector<std::string> tip_argv{
        "api",
        std::format("repos/{{owner}}/{{repo}}/git/ref/heads/{}", url_segment(f.head_ref)),
        "--jq",
        ".object.sha"};
    auto tip = co_await run_text(gh, std::move(tip_argv), cwd);
    if (!tip) {
        // GitHub's own auto-delete may have been first.
        if (tip.error().contains("Not Found") || tip.error().contains("HTTP 404")) {
            co_return "branch deleted";
        }
        co_return std::format("branch kept: its tip could not be read ({})",
                              first_line(tip.error()));
    }
    if (const auto now = trim(*tip); now != f.head_sha) {
        co_return std::format("branch kept: {} moved to {} after the merge; those commits are "
                              "not in the PR",
                              f.head_ref,
                              now.substr(0, 12));
    }
    std::vector<std::string> argv{
        "api",
        "-X",
        "DELETE",
        std::format("repos/{{owner}}/{{repo}}/git/refs/heads/{}", url_segment(f.head_ref))};
    auto gone = co_await run_text(gh, std::move(argv), cwd);
    // GitHub's own auto-delete may have been first.
    if (gone || gone.error().contains("Reference does not exist")) {
        co_return "branch deleted";
    }
    co_return std::format("branch kept: {}", first_line(gone.error()));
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
    const auto sha = s->facts.head_sha;
    if (s->facts.state != "OPEN" || s->decision.verdict != Verdict::green) {
        co_return fail(std::format("not merged: PR #{} is not green\n{}", *pr, block));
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
    // A merge queue picks the method and builds on the tip itself: gh refuses a method there, and
    // an admin merge would jump the queue.
    const bool queue = s->facts.merge_queue;
    std::string method = opt_str(args, "method");
    if (method.empty()) {
        method = "squash";
    }
    const auto via = queue ? std::string("the merge queue") : method;
    // Never --delete-branch: gh would then also delete the local branch and switch the user's
    // checkout; the remote branch goes in a call of its own once GitHub says merged.
    std::vector<std::string> argv{"pr", "merge", std::to_string(*pr)};
    if (!queue) {
        argv.push_back("--" + method);
    }
    argv.insert(argv.end(), {"--match-head-commit", sha});
    auto merged = co_await run_text(*gh, argv, ctx.cwd);
    std::string admin; // the rule merged past, when it took an admin
    std::optional<json::value> view;
    std::string after; // what gh said about a merge GitHub did make
    if (!merged) {
        // Ask what is true now: a merge that went through, then failed a step of gh's own, is a
        // merge.
        if (auto now = co_await read_back(*gh, *pr, ctx.cwd);
            now && str_at(*now, {"state"}) == "MERGED" && str_at(*now, {"headRefOid"}) == sha) {
            view = std::move(*now);
            after = first_line(merged.error());
        }
    }
    if (!merged && !view) {
        // Read fresh: only a head still green (every check passed, nothing pending, no open thread,
        // no change requested) and still the same may go past a rule, never anything else.
        auto now_status = co_await fetch_status(*gh, *pr, ctx.cwd);
        if (!now_status) {
            co_return fail(std::format(
                "not merged: {}\nstatus unavailable: {}", merged.error(), now_status.error()));
        }
        const auto now = (co_await settle_status(*gh, *now_status, ctx.cwd)).text;
        const auto& d = now_status->decision;
        if (queue || d.verdict != Verdict::green || now_status->facts.head_sha != sha ||
            now_status->facts.state != "OPEN") {
            co_return fail(std::format("not merged: {}\n{}", merged.error(), now));
        }
        const auto rule =
            d.rule.empty() ? std::format("a branch rule ({})", first_line(merged.error())) : d.rule;
        auto may = co_await is_admin(*gh, ctx.cwd);
        if (!may) {
            co_return fail(
                std::format("blocked: needs admin: GitHub still holds {} against a green "
                            "head ({}). Report the block; nothing else to try\n{}",
                            rule,
                            may.error(),
                            now));
        }
        argv.emplace_back("--admin");
        if (auto forced = co_await run_text(*gh, std::move(argv), ctx.cwd); !forced) {
            co_return fail(
                std::format("not merged: {}; as an admin too: {}\n{}", rule, forced.error(), now));
        }
        admin = rule;
    }
    const auto waived = admin.empty() ? std::string() : std::format(" (admin: {})", admin);
    if (!view) {
        auto read = co_await read_back(*gh, *pr, ctx.cwd);
        if (!read) {
            co_return ok(std::format("gh accepted the merge{} of PR #{} at head {} via {}, but "
                                     "its state could not be read back ({}): check with pr {{pr: "
                                     "{}}}",
                                     waived,
                                     *pr,
                                     sha,
                                     via,
                                     read.error(),
                                     *pr));
        }
        view = std::move(*read);
    }
    const auto merge_sha = str_at(*view, {"mergeCommit", "oid"});
    const auto state = str_at(*view, {"state"});
    if (state != "MERGED") {
        // A merge queue (or auto-merge) took it: nothing is merged and the branch still exists.
        co_return ok(std::format("PR #{} queued to merge{} (state {}) at head {} via {}; not "
                                 "merged yet, branch kept until it lands\n{}",
                                 *pr,
                                 waived,
                                 state.empty() ? "unknown" : state,
                                 sha,
                                 via,
                                 str_at(*view, {"url"})));
    }
    const auto branch = co_await delete_head(*gh, s->facts, ctx.cwd);
    co_return ok(std::format(
        "PR #{} merged{}: merge sha {} (head {} via {}); {}\n{}{}",
        *pr,
        waived,
        merge_sha.empty() ? "pending" : merge_sha,
        sha,
        via,
        branch,
        str_at(*view, {"url"}),
        after.empty() ? std::string() : std::format("\ngh failed after the merge: {}", after)));
}

} // namespace lol::tools::forge
