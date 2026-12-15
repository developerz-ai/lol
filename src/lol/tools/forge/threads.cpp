// pr_threads (contracts § 3b): review threads via GraphQL, 100 per page, cursor-checked, deduped.

#include "lol/tools/forge/threads.hpp"

#include "lol/tools/builtin.hpp"
#include "lol/tools/forge/common.hpp"
#include "lol/tools/services.hpp"

#include <algorithm>
#include <format>
#include <set>
#include <utility>

namespace lol::tools::forge {

namespace asio = boost::asio;
namespace json = boost::json;

namespace {

constexpr std::size_t kHunkLines = 15;
constexpr int kMaxPages = 50; // 5000 threads: past this a server is minting cursors forever

constexpr std::string_view kQuery =
    "query($owner: String!, $name: String!, $number: Int!, $cursor: String) { repository(owner: "
    "$owner, name: $name) { pullRequest(number: $number) { reviewThreads(first: 100, after: "
    "$cursor) { pageInfo { hasNextPage endCursor } nodes { id isResolved isOutdated path line "
    "originalLine comments(first: 50) { totalCount nodes { author { login } body diffHunk } } } } "
    "} } "
    "}";

std::string last_lines(std::string_view text, std::size_t n) {
    std::size_t count = 0;
    auto pos = text.size();
    while (pos > 0) {
        const auto nl = text.rfind('\n', pos - 1);
        if (nl == std::string_view::npos) {
            return std::string(text);
        }
        if (nl + 1 < text.size() && ++count == n) {
            return std::string(text.substr(nl + 1));
        }
        pos = nl;
    }
    return std::string(text);
}

asio::awaitable<ToolResult> run_pr_threads(const Args& args, Ctx& ctx) {
    auto* gh = ctx.services.gh;
    if (gh == nullptr) {
        co_return no_gh();
    }
    auto pr = co_await resolve_pr(*gh, opt_int(args, "pr"), ctx.cwd);
    if (!pr) {
        co_return fail(pr.error());
    }
    auto threads = co_await fetch_threads(*gh, *pr, ctx.cwd);
    if (!threads) {
        co_return fail(threads.error());
    }
    co_return ok(std::format("PR #{}\n{}", *pr, render_threads(*threads, opt_bool(args, "all"))));
}

} // namespace

asio::awaitable<std::expected<std::vector<ReviewThread>, std::string>>
fetch_threads(GhRunner& gh, std::int64_t pr, const std::filesystem::path& cwd) {
    std::vector<ReviewThread> threads;
    std::set<std::string> ids;
    std::set<std::string> cursors;
    std::string cursor;
    for (int page = 0;; ++page) {
        if (page == kMaxPages) {
            co_return std::unexpected(std::format(
                "PR #{}: more than {} pages of review threads; stopped", pr, kMaxPages));
        }
        std::vector<std::string> argv{"api",
                                      "graphql",
                                      "-F",
                                      "owner={owner}",
                                      "-F",
                                      "name={repo}",
                                      "-F",
                                      std::format("number={}", pr),
                                      "-f",
                                      "query=" + std::string(kQuery)};
        if (!cursor.empty()) {
            argv.insert(argv.end(), {"-f", "cursor=" + cursor});
        }
        auto v = co_await run_json(gh, std::move(argv), cwd);
        if (!v) {
            co_return std::unexpected(v.error());
        }
        auto parsed = parse_thread_page(*v);
        if (!parsed) {
            co_return std::unexpected(std::format("PR #{}: {}", pr, parsed.error()));
        }
        for (auto& t : parsed->threads) {
            if (ids.insert(t.id).second) {
                threads.push_back(std::move(t));
            }
        }
        if (!parsed->has_next) {
            break;
        }
        if (parsed->end_cursor.empty() || !cursors.insert(parsed->end_cursor).second) {
            co_return std::unexpected(
                std::format("PR #{}: review thread pagination did not advance (cursor "
                            "repeated); stopped instead of looping",
                            pr));
        }
        cursor = parsed->end_cursor;
    }
    co_return threads;
}

int unresolved_count(const std::vector<ReviewThread>& threads) {
    return static_cast<int>(
        std::ranges::count_if(threads, [](const ReviewThread& t) { return !t.resolved; }));
}

std::expected<ThreadPage, std::string> parse_thread_page(const json::value& response) {
    // Fails closed: an incomplete page must never read as "no open threads" (pr_merge relies on
    // it).
    if (const auto* errors = at(response, {"errors"});
        errors != nullptr && errors->is_array() && !errors->as_array().empty()) {
        return std::unexpected(std::format("GitHub returned partial data ({})",
                                           str_at(errors->as_array().front(), {"message"})));
    }
    const auto* rt = at(response, {"data", "repository", "pullRequest", "reviewThreads"});
    if (rt == nullptr || !rt->is_object()) {
        return std::unexpected(std::string("no reviewThreads in the response"));
    }
    ThreadPage page;
    const auto* has_next = at(*rt, {"pageInfo", "hasNextPage"});
    if (has_next == nullptr || !has_next->is_bool()) {
        return std::unexpected(std::string("reviewThreads has no pageInfo.hasNextPage"));
    }
    page.has_next = has_next->as_bool();
    page.end_cursor = str_at(*rt, {"pageInfo", "endCursor"});
    const auto* nodes = at(*rt, {"nodes"});
    if (nodes == nullptr || !nodes->is_array()) {
        return std::unexpected(std::string("reviewThreads has no nodes list"));
    }
    for (const auto& n : nodes->as_array()) {
        ReviewThread t;
        t.id = str_at(n, {"id"});
        if (t.id.empty()) {
            return std::unexpected(std::string("a review thread without an id"));
        }
        t.path = str_at(n, {"path"});
        for (const auto* key : {"line", "originalLine"}) {
            if (const auto* l = at(n, {key}); t.line == 0 && l != nullptr && l->is_int64()) {
                t.line = l->as_int64();
            }
        }
        if (const auto* r = at(n, {"isResolved"}); r != nullptr && r->is_bool()) {
            t.resolved = r->as_bool();
        }
        if (const auto* o = at(n, {"isOutdated"}); o != nullptr && o->is_bool()) {
            t.outdated = o->as_bool();
        }
        if (const auto* cs = at(n, {"comments", "nodes"}); cs != nullptr && cs->is_array()) {
            for (const auto& c : cs->as_array()) {
                if (t.diff_hunk.empty()) {
                    t.diff_hunk = str_at(c, {"diffHunk"});
                }
                auto author = str_at(c, {"author", "login"});
                t.comments.push_back(
                    ThreadComment{.author = author.empty() ? "ghost" : std::move(author),
                                  .body = str_at(c, {"body"})});
            }
        }
        t.comments_total = t.comments.size();
        if (const auto* total = at(n, {"comments", "totalCount"});
            total != nullptr && total->is_int64() && total->as_int64() > 0) {
            t.comments_total =
                std::max(t.comments_total, static_cast<std::size_t>(total->as_int64()));
        }
        page.threads.push_back(std::move(t));
    }
    return page;
}

std::string render_threads(const std::vector<ReviewThread>& threads, bool all) {
    std::string out;
    std::size_t shown = 0;
    std::size_t unresolved = 0;
    for (const auto& t : threads) {
        unresolved += t.resolved ? 0 : 1;
        if (!all && t.resolved) {
            continue;
        }
        ++shown;
        out += std::format("\nthread {} · {}:{}{}{}\n",
                           t.id,
                           t.path,
                           t.line,
                           t.outdated ? " [outdated]" : "",
                           t.resolved ? " [resolved]" : "");
        if (!t.diff_hunk.empty()) {
            out += "  hunk:\n";
            const auto hunk = last_lines(t.diff_hunk, kHunkLines);
            std::string_view rest(hunk);
            while (!rest.empty()) {
                const auto nl = rest.find('\n');
                out += "    ";
                out += rest.substr(0, nl);
                out += '\n';
                rest = nl == std::string_view::npos ? std::string_view{} : rest.substr(nl + 1);
            }
        }
        for (const auto& c : t.comments) {
            out += std::format("  - {}: {}\n", c.author, c.body);
        }
        if (t.comments_total > t.comments.size()) {
            out += std::format("  ({} later comment(s) not shown: only the first {} are read)\n",
                               t.comments_total - t.comments.size(),
                               t.comments.size());
        }
    }
    auto head =
        std::format("{} unresolved of {} threads; showing {}", unresolved, threads.size(), shown);
    if (shown > 0 && !all) {
        head += "; answer them with pr_reply, at most 50 replies per call";
    }
    if (!out.empty() && out.back() == '\n') {
        out.pop_back();
    }
    return head + out;
}

constexpr std::string_view kSchema = R"json({
    "type": "object",
    "properties": {
        "pr": {
            "type": "integer",
            "description": "PR number (default: the current branch's PR)"
        },
        "all": {
            "type": "boolean",
            "description": "include resolved threads"
        }
    }
})json";

Tool pr_threads_tool() {
    return Tool{
        .name = "pr_threads",
        .description =
            "Unresolved review threads of a PR (default: the current branch's; all:true includes "
            "resolved): thread_id, path:line, the diff hunk (≤ 15 lines), every comment, outdated "
            "flag. Answer them with pr_reply (at most 50 replies per call).",
        .schema = schema(kSchema),
        .run = run_pr_threads,
    };
}

} // namespace lol::tools::forge
