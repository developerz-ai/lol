// pr threads (contracts § 3b): review threads via GraphQL, 100 per page, cursor-checked, deduped.

#include "lol/tools/forge/threads.hpp"

#include "lol/tools/builtin.hpp"
#include "lol/tools/forge/common.hpp"
#include "lol/tools/forge/review_text.hpp"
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
    "reviews(last: 50) { nodes { author { __typename login } viewerDidAuthor state body "
    "commit { oid } } } comments(last: 30) { nodes { author { __typename login } viewerDidAuthor "
    "body } } } } }";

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

} // namespace

asio::awaitable<std::expected<std::vector<ReviewThread>, std::string>> fetch_threads(
    GhRunner& gh, std::int64_t pr, const std::filesystem::path& cwd, std::vector<Said>* said) {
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
        if (said != nullptr && page == 0) {
            *said = parse_said(*v);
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
    // Fails closed: an incomplete page must never read as "no open threads" (pr_write merge relies
    // on it).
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

std::vector<Said> parse_said(const json::value& response) {
    std::vector<Said> out;
    const auto read = [&](std::string_view list) {
        const auto* nodes = at(response, {"data", "repository", "pullRequest", list, "nodes"});
        if (nodes == nullptr || !nodes->is_array()) {
            return;
        }
        for (const auto& n : nodes->as_array()) {
            const auto* own = at(n, {"viewerDidAuthor"});
            const bool bot = str_at(n, {"author", "__typename"}) == "Bot";
            auto body = visible_text(str_at(n, {"body"}));
            if (body.empty() || (!bot && own != nullptr && own->is_bool() && own->as_bool())) {
                continue;
            }
            auto author = str_at(n, {"author", "login"});
            if (bot && list == "reviews") { // its latest review replaces the ones before
                std::erase_if(out, [&author](const Said& s) { return s.author == author; });
            }
            out.push_back({.author = author.empty() ? "ghost" : std::move(author),
                           .what = list == "comments"
                                       ? "comment"
                                       : std::format("review, {}, of {}",
                                                     str_at(n, {"state"}),
                                                     str_at(n, {"commit", "oid"}).substr(0, 7)),
                           .body = std::move(body)});
        }
    };
    read("reviews");
    read("comments");
    return out;
}

std::string render_said(const std::vector<Said>& said, bool all) {
    std::string out;
    for (const auto& s : said) {
        std::size_t end = all ? s.body.size() : std::min(s.body.size(), kSaidMax);
        while (end < s.body.size() && end > 0 &&
               (static_cast<unsigned char>(s.body[end]) & 0xC0U) == 0x80U) {
            --end; // not inside a UTF-8 character
        }
        out += std::format("\n\n- {} ({}): {}{}",
                           s.author,
                           s.what,
                           std::string_view{s.body}.substr(0, end),
                           end < s.body.size()
                               ? std::format(" [… {} more bytes: all: true]", s.body.size() - end)
                               : "");
    }
    return out.empty() ? out
                       : "\n\nsaid outside threads (nothing to resolve: check each claim, fix what "
                         "is right, list the rest in the report):" +
                             out;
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
        head += "; answer them with pr_write {action: \"reply\"}, at most 50 replies per call";
    }
    if (!out.empty() && out.back() == '\n') {
        out.pop_back();
    }
    return head + out;
}

asio::awaitable<ToolResult> pr_threads_action(const Args& args, Ctx& ctx) {
    auto* gh = ctx.services.gh;
    auto pr = co_await resolve_pr(*gh, opt_int(args, "pr"), ctx.cwd);
    if (!pr) {
        co_return fail(pr.error());
    }
    std::vector<Said> said;
    auto threads = co_await fetch_threads(*gh, *pr, ctx.cwd, &said);
    if (!threads) {
        co_return fail(threads.error());
    }
    co_return ok(std::format("PR #{}\n{}{}",
                             *pr,
                             render_threads(*threads, opt_bool(args, "all")),
                             render_said(said, opt_bool(args, "all"))));
}

} // namespace lol::tools::forge
