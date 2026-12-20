// pr_write reply (contracts § 3b): answer many review threads at once and resolve them. Replies go
// out kMutationBatch per aliased mutation, then the answered threads are resolved the same way: a
// few calls for fifty threads, never two per thread. A thread is resolved without a reply only when
// its last word is already ours; a thread someone wrote in after us stays open until answered.

#include "lol/tools/forge/reply.hpp"

#include "lol/guards/guards.hpp"
#include "lol/tools/builtin.hpp"
#include "lol/tools/forge/common.hpp"
#include "lol/tools/services.hpp"

#include <algorithm>
#include <cstdint>
#include <format>
#include <optional>
#include <unordered_map>
#include <utility>

namespace lol::tools::forge {

namespace asio = boost::asio;
namespace json = boost::json;

namespace {

constexpr std::size_t kMaxReplies = 50;

// alias → first error message, from errors[].path[0]
std::string alias_error(const json::value& response, std::string_view alias) {
    const auto* errs = at(response, {"errors"});
    if (errs == nullptr || !errs->is_array()) {
        return {};
    }
    for (const auto& e : errs->as_array()) {
        const auto* path = at(e, {"path"});
        if (path != nullptr && path->is_array() && !path->as_array().empty() &&
            path->as_array().front().is_string() && path->as_array().front().as_string() == alias) {
            return str_at(e, {"message"});
        }
    }
    return {};
}

std::string trim(std::string_view s) {
    const auto b = s.find_first_not_of(" \t\r\n");
    if (b == std::string_view::npos) {
        return {};
    }
    return std::string(s.substr(b, s.find_last_not_of(" \t\r\n") - b + 1));
}

// What happened to one entry; rendered one line each.
struct Outcome {
    const Reply* reply = nullptr;
    const ReviewThread* thread = nullptr;
    enum class Said : std::uint8_t { none, replied, already } said = Said::none;
    bool want_resolve = false;
    bool resolved = false;
    std::string failed; // non-empty: what went wrong, and the fix
};

std::vector<std::string> graphql_argv(const ReplyDocument& doc) {
    std::vector<std::string> argv{"api", "graphql", "-f", "query=" + doc.query};
    argv.reserve(4 + (2 * doc.variables.size()));
    for (const auto& [k, v] : doc.variables) {
        argv.emplace_back("-f");
        argv.push_back(std::format("{}={}", k, v));
    }
    return argv;
}

// Posts the replies of `todo`, kMutationBatch per mutation. A reply counts as posted only when
// GitHub returns the new comment's URL.
asio::awaitable<void>
post(GhRunner& gh, std::vector<Outcome*> todo, const std::filesystem::path& cwd) {
    for (std::size_t from = 0; from < todo.size(); from += kMutationBatch) {
        const auto to = std::min(todo.size(), from + kMutationBatch);
        std::vector<Reply> batch;
        batch.reserve(to - from);
        for (auto i = from; i < to; ++i) {
            batch.push_back(*todo[i]->reply);
        }
        auto resp = co_await run_json(gh, graphql_argv(reply_document(batch)), cwd);
        for (auto i = from; i < to; ++i) {
            auto& o = *todo[i];
            const auto alias = std::format("r{}", i - from);
            if (resp && !str_at(*resp, {"data", alias, "comment", "url"}).empty()) {
                o.said = Outcome::Said::replied;
                continue;
            }
            auto why = resp ? alias_error(*resp, alias) : resp.error();
            o.failed = std::format("reply not posted: {}; a re-run posts it (never twice)",
                                   why.empty() ? std::string("no comment returned") : why);
        }
    }
}

// Resolves the threads of `todo`, kMutationBatch per mutation. Resolved only when GitHub answers
// isResolved: true.
asio::awaitable<void>
resolve(GhRunner& gh, std::vector<Outcome*> todo, const std::filesystem::path& cwd) {
    for (std::size_t from = 0; from < todo.size(); from += kMutationBatch) {
        const auto to = std::min(todo.size(), from + kMutationBatch);
        std::vector<std::pair<std::size_t, std::string>> batch;
        batch.reserve(to - from);
        for (auto i = from; i < to; ++i) {
            batch.emplace_back(i - from, todo[i]->thread->id);
        }
        auto resp = co_await run_json(gh, graphql_argv(resolve_document(batch)), cwd);
        for (auto i = from; i < to; ++i) {
            auto& o = *todo[i];
            const auto alias = std::format("s{}", i - from);
            const auto* is = resp ? at(*resp, {"data", alias, "thread", "isResolved"}) : nullptr;
            if (is != nullptr && is->is_bool() && is->as_bool()) {
                o.resolved = true;
                continue;
            }
            auto why = resp ? alias_error(*resp, alias) : resp.error();
            o.failed = std::format("not resolved: {}",
                                   why.empty() ? std::string("GitHub did not confirm it") : why);
        }
    }
}

std::string line_of(const Outcome& o) {
    std::string state;
    switch (o.said) {
    case Outcome::Said::replied:
        state = "replied";
        break;
    case Outcome::Said::already:
        state = "already replied";
        break;
    case Outcome::Said::none:
        break;
    }
    if (o.resolved) {
        state += state.empty() ? "resolved" : ", resolved";
    } else if (o.thread->resolved && o.want_resolve && o.failed.empty()) {
        state += state.empty() ? "already resolved" : ", already resolved";
    }
    if (!o.failed.empty()) {
        state += std::format("{}failed: {}", state.empty() ? "" : ", ", o.failed);
    }
    return std::format("\n{} ({}:{}): {}", o.thread->id, o.thread->path, o.thread->line, state);
}

} // namespace

ReplyDocument reply_document(std::span<const Reply> replies) {
    ReplyDocument doc;
    std::string params;
    std::string body;
    for (std::size_t i = 0; i < replies.size(); ++i) {
        const auto& r = replies[i];
        params += std::format("{}$t{}: ID!, $b{}: String!", i == 0 ? "" : ", ", i, i);
        body += std::format(
            " r{0}: addPullRequestReviewThreadReply(input: {{pullRequestReviewThreadId: "
            "$t{0}, body: $b{0}}}) {{ comment {{ url }} }}",
            i);
        doc.variables.emplace_back(std::format("t{}", i), r.thread_id);
        doc.variables.emplace_back(std::format("b{}", i), r.body);
    }
    doc.query = std::format("mutation({}) {{{} }}", params, body);
    return doc;
}

ReplyDocument resolve_document(std::span<const std::pair<std::size_t, std::string>> threads) {
    ReplyDocument doc;
    std::string params;
    std::string body;
    for (const auto& [i, id] : threads) {
        params += std::format("{}$t{}: ID!", params.empty() ? "" : ", ", i);
        body += std::format(
            " s{0}: resolveReviewThread(input: {{threadId: $t{0}}}) {{ thread {{ isResolved }} }}",
            i);
        doc.variables.emplace_back(std::format("t{}", i), id);
    }
    doc.query = std::format("mutation({}) {{{} }}", params, body);
    return doc;
}

asio::awaitable<ToolResult> pr_reply_action(const Args& args, Ctx& ctx) {
    auto* gh = ctx.services.gh;
    const auto& list = args.at("replies").as_array();
    if (list.empty()) {
        co_return fail("replies is empty: give [{thread_id, body}] per thread (no body: resolve "
                       "only, for a thread whose last word is yours)");
    }
    if (list.size() > kMaxReplies) {
        co_return fail(std::format(
            "{} replies: at most {} per call; send the first {} now, the rest in a second call",
            list.size(),
            kMaxReplies,
            kMaxReplies));
    }
    std::vector<Reply> replies;
    replies.reserve(list.size());
    for (const auto& r : list) {
        const auto& o = r.as_object();
        replies.push_back(
            Reply{.thread_id = std::string(o.at("thread_id").as_string()),
                  .body = o.contains("body") ? trim(o.at("body").as_string()) : std::string(),
                  .resolve = !o.contains("resolve") || o.at("resolve").as_bool()});
    }
    // Nothing is posted until every body passes the public-text scan: replies are public forever.
    const auto* known = ctx.services.scrubber ? ctx.services.scrubber() : nullptr;
    for (const auto& r : replies) {
        if (auto bad = guards::scan_public_text(r.body, known)) {
            co_return fail(
                std::format("not posted (reply to {}): nothing was sent: {}", r.thread_id, *bad));
        }
    }
    auto pr = co_await resolve_pr(*gh, opt_int(args, "pr"), ctx.cwd);
    if (!pr) {
        co_return fail(pr.error());
    }
    auto threads = co_await fetch_threads(*gh, *pr, ctx.cwd);
    if (!threads) {
        co_return fail(threads.error());
    }
    std::unordered_map<std::string_view, const ReviewThread*> by_id;
    by_id.reserve(threads->size());
    for (const auto& t : *threads) {
        by_id.emplace(t.id, &t);
    }
    std::vector<Outcome> outcomes;
    outcomes.reserve(replies.size());
    std::string unknown;
    std::string twice;
    for (const auto& r : replies) {
        const auto it = by_id.find(r.thread_id);
        if (it == by_id.end()) {
            unknown += std::format("{}{}", unknown.empty() ? "" : ", ", r.thread_id);
            continue;
        }
        if (std::ranges::any_of(outcomes,
                                [&](const Outcome& o) { return o.thread == it->second; })) {
            twice += std::format("{}{}", twice.empty() ? "" : ", ", r.thread_id);
            continue;
        }
        outcomes.push_back(Outcome{.reply = &r,
                                   .thread = it->second,
                                   .said = Outcome::Said::none,
                                   .want_resolve = false,
                                   .resolved = false,
                                   .failed = {}});
    }
    if (!unknown.empty() || !twice.empty()) {
        co_return fail(std::format(
            "nothing posted:{}{} fix the list (`pr {{action: \"threads\", pr: {}}}` lists the "
            "threads with their ids)",
            unknown.empty() ? "" : std::format(" not review threads of #{}: {};", *pr, unknown),
            twice.empty() ? "" : std::format(" named twice: {};", twice),
            *pr));
    }
    std::vector<Outcome*> to_post;
    for (auto& o : outcomes) {
        const auto& t = *o.thread;
        o.want_resolve = o.reply->resolve;
        if (o.reply->body.empty()) {
            if (!o.reply->resolve) {
                o.failed = "nothing to do: no body and resolve: false";
            } else if (!t.resolved && !t.last_ours) {
                o.failed = std::format(
                    "{} thread and the last word is not yours: reply first (give a body), "
                    "then it resolves",
                    t.bot ? "a review bot's" : "a human reviewer's");
            }
            continue;
        }
        // A re-run after a failure never posts the same answer twice; but only an answer that is
        // still the last word counts: after a reviewer's follow-up, the same words are a new
        // answer. Past the first page of comments only the newest one's author is known.
        const auto same = [&o](const ThreadComment& c) {
            return c.ours && trim(c.body) == o.reply->body;
        };
        const bool whole = t.comments.size() >= t.comments_total;
        const bool said = t.last_ours && (whole ? !t.comments.empty() && same(t.comments.back())
                                                : std::ranges::any_of(t.comments, same));
        if (said) {
            o.said = Outcome::Said::already;
        } else {
            to_post.push_back(&o);
        }
    }
    co_await post(*gh, to_post, ctx.cwd);
    std::vector<Outcome*> to_resolve;
    for (auto& o : outcomes) {
        if (o.want_resolve && o.failed.empty() && !o.thread->resolved) {
            to_resolve.push_back(&o);
        }
    }
    co_await resolve(*gh, to_resolve, ctx.cwd);

    std::size_t with_body = 0;
    std::size_t replied = 0;
    std::size_t wanted = 0;
    std::size_t resolved = 0;
    bool failed = false;
    std::string lines;
    for (const auto& o : outcomes) {
        with_body += o.reply->body.empty() ? 0U : 1U;
        replied += o.said == Outcome::Said::none ? 0 : 1;
        wanted += o.want_resolve ? 1 : 0;
        resolved += o.want_resolve && (o.resolved || o.thread->resolved) ? 1 : 0;
        failed = failed || !o.failed.empty();
        lines += line_of(o);
    }
    auto text = std::format("replied {} of {}, resolved {} of {} on #{}{}",
                            replied,
                            with_body,
                            resolved,
                            wanted,
                            *pr,
                            lines);
    co_return failed ? fail(std::move(text)) : ok(std::move(text));
}

} // namespace lol::tools::forge
