// pr_write merge (contracts § 3b): checks the PR's status right before every merge and merges only
// that green head (--match-head-commit), so neither a push nor a regressed check or thread between
// the check and the merge can land. Green is CI green and every thread resolved: no review is
// waited for (decision 007). When GitHub still refuses for a branch rule that is no check and no
// thread (a required review nobody can give), the merge is retried as an admin, and only by one.
// A head the base branch has moved past is updated, not merged: its checks never ran on top of
// the new commits.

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
    auto merged = co_await run_text(*gh, argv, ctx.cwd);
    std::string admin; // the rule merged past, when it took an admin
    if (!merged) {
        // Read fresh: only a head still green (every check passed, nothing pending, no open thread,
        // no change requested) and still the same may go past a rule, never anything else.
        auto now_status = co_await fetch_status(*gh, *pr, ctx.cwd);
        if (!now_status) {
            co_return fail(std::format(
                "not merged: {}\nstatus unavailable: {}", merged.error(), now_status.error()));
        }
        const auto now = (co_await settle_status(*gh, *now_status, ctx.cwd)).text;
        const auto& d = now_status->decision;
        if (d.verdict != Verdict::green || now_status->facts.head_sha != sha ||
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
    // Named argv: GCC 14 ICEs on a braced list with temporaries inside co_await.
    std::vector<std::string> view_argv{
        "pr", "view", std::to_string(*pr), "--json", "state,mergeCommit,url"};
    auto view = co_await run_json(*gh, std::move(view_argv), ctx.cwd);
    if (!view) {
        co_return ok(std::format("gh accepted the merge{} of PR #{} at head {} via {}, but its "
                                 "state could not be read back ({}): check with pr {{pr: {}}}",
                                 waived,
                                 *pr,
                                 sha,
                                 method,
                                 view.error(),
                                 *pr));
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
                                 method,
                                 str_at(*view, {"url"})));
    }
    co_return ok(std::format("PR #{} merged{}: merge sha {} (head {} via {}); branch deleted\n{}",
                             *pr,
                             waived,
                             merge_sha.empty() ? "pending" : merge_sha,
                             sha,
                             method,
                             str_at(*view, {"url"})));
}

} // namespace lol::tools::forge
