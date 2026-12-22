// pr_write merge (contracts § 3b): checks the PR's status right before every merge and merges only
// that green head (--match-head-commit), so neither a push nor a regressed check or thread between
// the check and the merge can land. Green is CI green and every thread resolved: no review is
// waited for (decision 007). When GitHub still refuses for a branch rule that is no check and no
// thread (a required review nobody can give), the merge is retried as an admin, and only by one;
// never on a base with a merge queue, which it would jump. What GitHub says after a failed call
// decides: merged at the green head is merged. The head branch is deleted on GitHub in a call of
// its own, so the user's checkout never moves, and only while its tip is the merged head.
// A head the base branch has moved past is updated, not merged: its checks never ran on top of
// the new commits. What a person of the repository wrote on the PR without an answer is shown
// once in place of the merge: GitHub keeps no state that says it was read.

#include "lol/tools/builtin.hpp"
#include "lol/tools/forge/common.hpp"
#include "lol/tools/forge/receipt.hpp"
#include "lol/tools/services.hpp"

#include <algorithm>
#include <charconv>
#include <cstdint>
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

// GitHub refused the method itself ("Squash merges are not allowed on this repository."), not the
// PR.
bool refuses_method(std::string_view error) {
    return error.contains("merges are not allowed") || error.contains("commits are not allowed");
}

// Merges `head` with `method`; when the repository does not allow that one and nobody asked for
// it by name, with one it does allow (then named in `method`).
asio::awaitable<std::expected<std::string, std::string>>
merge_head(GhRunner& gh,
           std::int64_t pr,
           std::string_view head,
           std::string& method,
           bool asked,
           const std::filesystem::path& cwd) {
    // Never --delete-branch: gh would then also delete the local branch and switch the user's
    // checkout; the remote branch goes in a call of its own once GitHub says merged.
    std::vector<std::string> argv{"pr", "merge", std::to_string(pr)};
    if (!method.empty()) {
        argv.push_back("--" + method);
    }
    argv.insert(argv.end(), {"--match-head-commit", std::string(head)});
    auto merged = co_await run_text(gh, argv, cwd);
    if (merged || method.empty() || !refuses_method(merged.error())) {
        co_return merged;
    }
    const auto repo = co_await repo_info(gh, cwd);
    if (!repo || repo->methods.empty() || std::ranges::contains(repo->methods, method)) {
        co_return merged;
    }
    if (asked) {
        std::string allowed;
        for (const auto& m : repo->methods) {
            allowed += (allowed.empty() ? "" : " or ") + m;
        }
        co_return std::unexpected(
            std::format("{}. This repository allows {}: merge again with that `method`",
                        merged.error(),
                        allowed));
    }
    method = repo->methods.front();
    argv.at(3) = "--" + method;
    co_return co_await run_text(gh, std::move(argv), cwd);
}

// Comments on the PR that nobody answered and no agent of this session has been shown: said once,
// in place of the merge. Empty when there is none.
std::string unread_comments(ForgeState& state, const PrFacts& f) {
    std::string out;
    for (const auto& u : f.unanswered) {
        if (state.note_told(u.id)) {
            out += std::format("\n- {} {}: {}", u.id, u.author, u.said);
        }
    }
    return out;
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
    if (s->facts.state == "MERGED") { // a merge asked for twice, or somebody was faster
        const auto done = co_await read_back(*gh, *pr, ctx.cwd);
        const auto merge_sha = done ? str_at(*done, {"mergeCommit", "oid"}) : std::string();
        std::string receipt;
        // Without one of this session it may be an old PR: these checks say nothing about it.
        if (!gh->state().receipt(*pr).empty()) {
            receipt = co_await refresh_receipt(*gh, *pr, ctx);
        }
        co_return ok(std::format("PR #{} merged: merge sha {} (head {} before this call)\n{}{}",
                                 *pr,
                                 merge_sha.empty() ? "unknown" : merge_sha,
                                 sha,
                                 s->facts.url,
                                 receipt));
    }
    // Behind the base with nothing else in the way: updating it is what is left to do.
    const bool behind_only = s->decision.verdict == Verdict::unmergeable &&
                             s->facts.merge_state == "BEHIND" && !s->facts.draft &&
                             s->facts.mergeable == "MERGEABLE";
    if (s->facts.state != "OPEN" || (s->decision.verdict != Verdict::green && !behind_only)) {
        co_return fail(std::format("not merged: PR #{} is not green\n{}", *pr, block));
    }
    if (const auto unread = unread_comments(gh->state(), s->facts); !unread.empty()) {
        co_return fail(std::format(
            "not merged yet: people wrote on #{0} and nobody answered:{1}\nDo what they ask or say "
            "why not, with pr_write {{action: \"reply\", pr: {0}, replies: [{{thread_id, body}}]}} "
            "(all of it: pr {{action: \"threads\", pr: {0}}}). What asks for nothing needs no "
            "answer: merge again, this is said once",
            *pr,
            unread));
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
                                           "pr {{action: \"wait\", pr: {}}} and merge again",
                                           why,
                                           updated.error(),
                                           s->facts.base_ref,
                                           *pr));
            }
            co_return fail(std::format("not merged: {}. Updated the branch to include them, so "
                                       "its checks run again: pr {{action: \"wait\", pr: {}}}, "
                                       "then merge again",
                                       why,
                                       *pr));
        }
    }
    // A merge queue picks the method and builds on the tip itself: gh refuses a method there, and
    // an admin merge would jump the queue.
    const bool queue = s->facts.merge_queue;
    std::string method = opt_str(args, "method");
    const bool asked = !method.empty();
    if (queue) {
        method.clear();
    } else if (!asked) {
        method = "squash";
    }
    auto merged = co_await merge_head(*gh, *pr, sha, method, asked, ctx.cwd);
    const auto via = queue ? std::string("the merge queue") : method;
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
            now_status->facts.state != "OPEN" || refuses_method(merged.error())) {
            co_return fail(std::format("not merged: {}\n{}", merged.error(), now));
        }
        const auto rule =
            d.rule.empty() ? std::format("a branch rule ({})", first_line(merged.error())) : d.rule;
        // The role is read once per session.
        const auto repo = co_await repo_info(*gh, ctx.cwd);
        const auto role = repo ? repo->viewer_permission : std::string();
        if (role != "ADMIN") { // a person takes it from here: with the checks as they are now
            (void)co_await refresh_receipt(*gh, *pr, ctx);
        }
        if (role == "READ" || role == "TRIAGE") {
            co_return fail(std::format("blocked: the gh login may not merge here ({} on {}). #{} "
                                       "is ready: report that a maintainer has to merge it; "
                                       "nothing else to try\n{}",
                                       role,
                                       repo->name_with_owner,
                                       *pr,
                                       now));
        }
        if (role != "ADMIN") {
            co_return fail(std::format(
                "blocked: needs admin: GitHub still holds {} against a green head ({}). Report the "
                "block; nothing else to try\n{}",
                rule,
                !repo          ? "the permission could not be read: " + repo.error()
                : role.empty() ? std::string("the gh login is of unknown role, not ADMIN")
                               : std::format("the gh login is {}, not ADMIN", role),
                now));
        }
        std::vector<std::string> argv{"pr",
                                      "merge",
                                      std::to_string(*pr),
                                      "--" + method,
                                      "--match-head-commit",
                                      sha,
                                      "--admin"};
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
                                 "merged yet, branch kept until it lands. next: pr {{action: "
                                 "\"wait\", pr: {}}} wakes you when it merged or was dropped\n{}",
                                 *pr,
                                 waived,
                                 state.empty() ? "unknown" : state,
                                 sha,
                                 via,
                                 *pr,
                                 str_at(*view, {"url"})));
    }
    // Only now: an edit before the merge starts the checks again that run on an edited PR.
    const auto receipt = co_await refresh_receipt(*gh, *pr, ctx);
    const auto branch = co_await delete_head(*gh, s->facts, ctx.cwd);
    co_return ok(std::format("PR #{} merged{}: merge sha {} (head {} via {}); {}\n{}{}{}",
                             *pr,
                             waived,
                             merge_sha.empty() ? "pending" : merge_sha,
                             sha,
                             via,
                             branch,
                             str_at(*view, {"url"}),
                             after.empty() ? std::string()
                                           : std::format("\ngh failed after the merge: {}", after),
                             receipt));
}

} // namespace lol::tools::forge
