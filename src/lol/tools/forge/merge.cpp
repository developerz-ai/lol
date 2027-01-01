// pr_write merge (contracts § 3b): reads the PR's status and the base's tip right before every
// attempt (gate) and merges only that green head (--match-head-commit): GitHub refuses a push that
// lands in between, and what it refused once is never tried another way on an old look. Green is CI
// green and every thread resolved: no review is waited for (decision 007). When GitHub still
// refuses for a branch rule that is no check and no thread (a required review nobody can give), the
// merge is retried as an admin, and only by one; never on a base with a merge queue, which it would
// jump. What GitHub says after a failed call decides: merged at the green head is merged. The head
// branch is deleted on GitHub in a call of its own, so the user's checkout never moves, and only
// while its tip is the merged head. A head the base branch has moved past is updated, not merged:
// its checks never ran on top of the new commits. What a person of the repository wrote on the PR
// without an answer is shown once in place of the merge: GitHub keeps no state that says it was
// read. So are commits of the PR's branch that were never pushed. What the merge starts on the base
// branch is watched (wait.cpp). What is not green is merged on the user's own line alone, which
// names it (guards::merge_line): Services::merge_asked heard it, no argument says so.

#include "lol/guards/merge_asked.hpp"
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
            std::format("cannot compare with {}: {}", f.base_ref, out.error().why));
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
bool refuses_method(const config::Said& said) {
    return said.contains("merges are not allowed") || said.contains("commits are not allowed");
}

// The PR as the gate saw it last.
struct Look {
    Status status; // its decision is past what the user let pass
    std::string text;
    Past past{};        // passed is empty: it is green
    std::string line{}; // theirs
};

// One attempt to merge the head the gate just saw. A base with a merge queue then is left to the
// queue, which picks the method and builds on the tip itself: gh refuses a method there.
asio::awaitable<std::expected<std::string, Failed>> attempt(GhRunner& gh,
                                                            const Look& look,
                                                            const std::string& method,
                                                            bool admin,
                                                            const std::filesystem::path& cwd) {
    const auto& f = look.status.facts;
    gh.state().note_merging(f.url);
    // Never --delete-branch: gh would then also delete the local branch and switch the user's
    // checkout; the remote branch goes in a call of its own once GitHub says merged.
    std::vector<std::string> argv{"pr", "merge", std::to_string(f.number)};
    if (!f.merge_queue) {
        argv.push_back("--" + method);
    }
    argv.insert(argv.end(), {"--match-head-commit", f.head_sha});
    if (admin) {
        argv.emplace_back("--admin");
    }
    co_return co_await run_text(gh, std::move(argv), cwd);
}

// The methods the repository allows in the place of `method`, our favourite first; empty when it
// allows that one or names none.
asio::awaitable<std::vector<std::string>>
instead_of(GhRunner& gh, const std::string& method, const std::filesystem::path& cwd) {
    const auto repo = co_await repo_info(gh, cwd);
    if (!repo || std::ranges::contains(repo->methods, method)) {
        co_return std::vector<std::string>();
    }
    co_return repo->methods;
}

// Comments on the PR that nobody answered and no agent of this session has been shown as they read
// now: said once, in place of the merge. Empty when there is none.
std::string unread_comments(ForgeState& state, const PrFacts& f) {
    std::string out;
    for (const auto& u : f.unanswered) {
        if (state.note_told(u.id, u.updated)) {
            out += std::format("\n- {} {}: {}", u.id, u.author, u.said);
        }
    }
    return out;
}

// The commits of the PR's branch that never left this repository, a line each, once for the same
// ones: a thread was answered with "fixed", and the green head would land without the fix. Empty
// when there are none, or git cannot say so for sure.
asio::awaitable<std::string> only_here(ForgeState& state, const PrFacts& f, const Ctx& ctx) {
    // A branch here may have the name of a fork's, and be another one.
    if (!ctx.services.unpushed || f.head_ref.empty() || f.cross_repo) {
        co_return std::string();
    }
    const auto commits = co_await ctx.services.unpushed(f.head_ref, f.head_sha, ctx.cwd);
    constexpr std::size_t kShown = 5;
    std::string shown;
    std::string all;
    for (std::size_t i = 0; i < commits.size(); ++i) {
        all += "\n- " + commits[i];
        if (i < kShown) {
            shown = all;
        }
    }
    if (commits.empty() || !state.note_told("unpushed " + f.url, all)) {
        co_return std::string();
    }
    if (commits.size() > kShown) {
        shown += std::format("\n- … and {} more", commits.size() - kShown);
    }
    co_return std::format(
        "branch {} here has {} commit(s) the PR's head {} lacks:{}\nPush them, wait, merge again; "
        "if they are not meant for this PR, merge again: this is said once",
        f.head_ref,
        commits.size(),
        f.head_sha.substr(0, 9),
        shown);
}

// The PR as GitHub has it now: state, head, merge commit and time, url.
asio::awaitable<std::expected<json::value, std::string>>
read_back(GhRunner& gh, std::int64_t pr, const std::filesystem::path& cwd) {
    // Named argv: GCC 14 ICEs on a braced list with temporaries inside co_await.
    std::vector<std::string> argv{
        "pr", "view", std::to_string(pr), "--json", "state,headRefOid,mergeCommit,mergedAt,url"};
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
        if (tip.error().said.contains("Not Found") || tip.error().said.contains("HTTP 404")) {
            co_return "branch deleted";
        }
        co_return std::format("branch kept: its tip could not be read ({})",
                              first_line(tip.error().why));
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
    if (gone || gone.error().said.contains("Reference does not exist")) {
        co_return "branch deleted";
    }
    co_return std::format("branch kept: {}", first_line(gone.error().why));
}

// A merge asked for twice, or somebody (the merge queue) was faster.
asio::awaitable<ToolResult>
merged_before(GhRunner& gh, std::int64_t pr, const PrFacts& f, const Ctx& ctx) {
    const auto done = co_await read_back(gh, pr, ctx.cwd);
    const auto merge_sha = done ? str_at(*done, {"mergeCommit", "oid"}) : std::string();
    std::string receipt;
    // One whose body this session never wrote may be an old PR: these checks say nothing about it.
    if (gh.state().receipt(pr)) {
        receipt = co_await refresh_receipt(gh, pr, ctx);
    }
    // Asked for here, and landed since: the queue had it.
    const auto watched = gh.state().merging(f.url) ? watch_merge(f, Watcher(ctx)) : std::string();
    co_return ok(std::format("PR #{} merged: merge sha {} (head {} before this call)\n{}{}{}",
                             pr,
                             merge_sha.empty() ? "unknown" : merge_sha,
                             f.head_sha,
                             f.url,
                             receipt,
                             watched));
}

// Behind the base with nothing else in the way: updating it is what is left to do.
bool only_behind(const PrFacts& f, const Decision& d) {
    return f.state == "OPEN" && d.verdict == Verdict::unmergeable && f.merge_state == "BEHIND" &&
           !f.draft && f.mergeable == "MERGEABLE";
}

// The line that lets pass what stands against the merge of `f`; empty where none can, or where
// waiting is the answer.
std::string line_to_type(const PrFacts& f, TimePoint now) {
    for (const auto& [checks, reviews] :
         {std::pair{true, false}, std::pair{false, true}, std::pair{true, true}}) {
        const auto past = decide_past(f, now, checks, reviews);
        if (past.left.verdict == Verdict::green || only_behind(f, past.left)) {
            return std::format(
                "\nOnly the user lets that pass, with this line and nothing else in it: `{}`. "
                "Name it in the report",
                guards::merge_line({.pr = f.number, .checks = checks, .reviews = reviews}));
        }
    }
    return {};
}

// What every attempt to merge goes through, right before it: the PR as GitHub has it now is green,
// still at the head of the look before (when there was one), holds the base's tip, and nobody's
// words wait to be read. The result that ends the merge here; nullopt: try it. `refused`: what
// GitHub said to the attempt before.
asio::awaitable<std::optional<ToolResult>>
gate(GhRunner& gh, std::int64_t pr, Look& look, const std::string& refused, const Ctx& ctx) {
    const auto stop = [&refused](std::string why) {
        return fail(refused.empty()
                        ? std::move(why)
                        : std::format("{}\nGitHub refused the attempt before: {}", why, refused));
    };
    const auto head = look.status.facts.head_sha;
    auto s = co_await fetch_status(gh, pr, ctx.cwd);
    if (!s) {
        co_return stop(std::format("not merged: {}", s.error()));
    }
    look.text = (co_await settle_status(gh, *s, ctx.cwd)).text;
    look.status = std::move(*s);
    const auto& f = look.status.facts;
    look.past = {};
    if (f.state == "MERGED") {
        co_return co_await merged_before(gh, pr, f, ctx);
    }
    const auto lands = [&f](const Decision& d) {
        return f.state == "OPEN" && (d.verdict == Verdict::green || only_behind(f, d));
    };
    if (!lands(look.status.decision)) {
        const auto now = gh.state().now();
        const auto asked =
            ctx.services.merge_asked ? ctx.services.merge_asked(f.number, ctx.cwd) : std::nullopt;
        if (asked) {
            look.past = decide_past(f, now, asked->checks, asked->reviews);
            look.line = guards::merge_line(*asked);
        }
        if (!asked || !lands(look.past.left)) {
            co_return stop(std::format("not merged: PR #{} is not green{}\n{}{}",
                                       pr,
                                       asked ? std::format(", and what the user let pass (\"{}\") "
                                                           "is not all: {}",
                                                           look.line,
                                                           look.past.left.reason)
                                             : std::string(),
                                       look.text,
                                       line_to_type(f, now)));
        }
        look.status.decision = look.past.left;
    }
    if (!head.empty() && f.head_sha != head) {
        co_return stop(std::format("not merged: the head moved from {} to {} meanwhile\n{}",
                                   head.substr(0, 9),
                                   f.head_sha.substr(0, 9),
                                   look.text));
    }
    // Before the update below: a push onto a head that GitHub moved is refused.
    if (const auto kept = co_await only_here(gh.state(), f, ctx); !kept.empty()) {
        co_return stop("not merged: " + kept);
    }
    if (const auto unread = unread_comments(gh.state(), f); !unread.empty()) {
        co_return stop(std::format(
            "not merged yet: people wrote on #{0} and nobody answered:{1}\nDo what they ask or say "
            "why not, with pr_write {{action: \"reply\", pr: {0}, replies: [{{thread_id, body}}]}} "
            "(all of it: pr {{action: \"threads\", pr: {0}}}). What asks for nothing needs no "
            "answer: merge again, this is said once",
            pr,
            unread));
    }
    // Green checks on a head the base moved past never ran on top of the base's new commits: two
    // PRs green alone can break it together. A merge queue builds on the tip itself, and a red head
    // that the user wants merged as it is has no green to lose.
    if (f.merge_queue || look.past.red) {
        co_return std::nullopt;
    }
    const auto behind = co_await behind_base(gh, f, ctx.cwd);
    if (!behind) {
        co_return stop(std::format("not merged: {}\n{}", behind.error(), look.text));
    }
    if (*behind == 0) {
        co_return std::nullopt;
    }
    const auto why =
        std::format("{} has {} commit(s) that head {} lacks: its checks never ran on top of them",
                    f.base_ref,
                    *behind,
                    f.head_sha.substr(0, 9));
    std::vector<std::string> update{"pr", "update-branch", std::to_string(pr)};
    if (auto updated = co_await run_text(gh, std::move(update), ctx.cwd); !updated) {
        co_return stop(std::format("not merged: {}, and updating the branch failed: {}. Merge {} "
                                   "into the branch, resolve, push, then pr {{action: \"wait\", "
                                   "pr: {}}} and merge again",
                                   why,
                                   updated.error().why,
                                   f.base_ref,
                                   pr));
    }
    co_return stop(std::format("not merged: {}. Updated the branch to include them, so its checks "
                               "run again: pr {{action: \"wait\", pr: {}}}, then merge again",
                               why,
                               pr));
}

} // namespace

asio::awaitable<ToolResult> pr_merge_action(const Args& args, Ctx& ctx) {
    auto* gh = ctx.services.gh;
    auto pr = co_await resolve_pr(*gh, opt_int(args, "pr"), ctx.cwd);
    if (!pr) {
        co_return fail(pr.error());
    }
    Look look;
    std::string refused; // what GitHub said to the last attempt
    if (auto end = co_await gate(*gh, *pr, look, refused, ctx)) {
        co_return std::move(*end);
    }
    const auto sha = look.status.facts.head_sha;
    std::string method = opt_str(args, "method");
    const bool asked = !method.empty();
    if (!asked) {
        method = "squash";
    }
    auto merged = co_await attempt(*gh, look, method, false, ctx.cwd);
    if (!merged && !look.status.facts.merge_queue && refuses_method(merged.error().said)) {
        const auto allowed = co_await instead_of(*gh, method, ctx.cwd);
        if (!allowed.empty() && asked) { // never swapped behind the caller's back
            std::string names;
            for (const auto& m : allowed) {
                names += (names.empty() ? "" : " or ") + m;
            }
            co_return fail(std::format("not merged: {}. This repository allows {}: merge again "
                                       "with that `method`\n{}",
                                       merged.error().why,
                                       names,
                                       look.text));
        }
        if (!allowed.empty()) {
            refused = merged.error().why;
            if (auto end = co_await gate(*gh, *pr, look, refused, ctx)) {
                co_return std::move(*end);
            }
            method = allowed.front();
            merged = co_await attempt(*gh, look, method, false, ctx.cwd);
        }
    }
    const bool queue = look.status.facts.merge_queue; // at the attempt just made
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
            after = first_line(merged.error().why);
        }
    }
    if (!merged && !view) {
        // Only a head still green (every check passed, nothing pending, no open thread, no change
        // requested) may go past a rule, never anything else.
        refused = merged.error().why;
        if (auto end = co_await gate(*gh, *pr, look, refused, ctx)) {
            co_return std::move(*end);
        }
        const auto& d = look.status.decision;
        // An admin merge would jump a merge queue; one that is new here gets its own attempt.
        if (look.status.facts.merge_queue && !queue) {
            co_return fail(std::format("not merged: {}\n{} has a merge queue now: merge again to "
                                       "hand the PR to it\n{}",
                                       refused,
                                       look.status.facts.base_ref,
                                       look.text));
        }
        if (queue || d.verdict != Verdict::green || refuses_method(merged.error().said)) {
            co_return fail(std::format("not merged: {}\n{}", refused, look.text));
        }
        const auto rule =
            d.rule.empty() ? std::format("a branch rule ({})", first_line(refused)) : d.rule;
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
                                       look.text));
        }
        if (role != "ADMIN") {
            co_return fail(std::format(
                "blocked: needs admin: GitHub still holds {} against {} ({}). Report the block; "
                "nothing else to try\n{}",
                rule,
                look.past.passed.empty() ? "a green head" : "the merge the user asked for",
                !repo          ? "the permission could not be read: " + repo.error()
                : role.empty() ? std::string("the gh login is of unknown role, not ADMIN")
                               : std::format("the gh login is {}, not ADMIN", role),
                look.text));
        }
        if (auto forced = co_await attempt(*gh, look, method, true, ctx.cwd); !forced) {
            co_return fail(std::format(
                "not merged: {}; as an admin too: {}\n{}", rule, forced.error().why, look.text));
        }
        admin = rule;
    }
    const auto waived =
        (look.past.passed.empty() ? std::string() : std::format(" (past: {})", look.past.passed)) +
        (admin.empty() ? std::string() : std::format(" (admin: {})", admin));
    const auto asked_for =
        look.past.passed.empty()
            ? std::string()
            : std::format("\nthe user let that pass (\"{}\"): say all of it in the report",
                          look.line);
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
    const auto branch = co_await delete_head(*gh, look.status.facts, ctx.cwd);
    auto landed = look.status.facts;
    landed.merge_sha = merge_sha;
    landed.merged = parse_time(str_at(*view, {"mergedAt"}));
    const auto watched = watch_merge(landed, Watcher(ctx));
    co_return ok(std::format("PR #{} merged{}: merge sha {} (head {} via {}); {}\n{}{}{}{}{}",
                             *pr,
                             waived,
                             merge_sha.empty() ? "pending" : merge_sha,
                             sha,
                             via,
                             branch,
                             str_at(*view, {"url"}),
                             after.empty() ? std::string()
                                           : std::format("\ngh failed after the merge: {}", after),
                             asked_for,
                             receipt,
                             watched));
}

} // namespace lol::tools::forge
