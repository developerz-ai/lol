// pr_reply (contracts § 3b): answer every review thread in one mutation, then resolve, in a second
// one, only the threads whose reply was posted.

#include "lol/tools/forge/reply.hpp"

#include "lol/tools/builtin.hpp"
#include "lol/tools/forge/common.hpp"
#include "lol/tools/services.hpp"

#include <boost/json/parse.hpp>

#include <format>
#include <map>
#include <optional>
#include <utility>

namespace lol::tools::forge {

namespace asio = boost::asio;
namespace json = boost::json;

namespace {

constexpr std::size_t kMaxReplies = 50;

// alias → first error message, from errors[].path[0]
std::map<std::string, std::string> errors_by_alias(const json::value& response) {
    std::map<std::string, std::string> out;
    const auto* errs = at(response, {"errors"});
    if (errs == nullptr || !errs->is_array()) {
        return out;
    }
    for (const auto& e : errs->as_array()) {
        const auto* path = at(e, {"path"});
        if (path != nullptr && path->is_array() && !path->as_array().empty() &&
            path->as_array().front().is_string()) {
            out.emplace(std::string(path->as_array().front().as_string()), str_at(e, {"message"}));
        }
    }
    return out;
}

// A reply counts as posted only when GitHub returns the new comment's URL: a present alias with a
// null comment (a partial response) is not a reply.
bool reply_posted(const json::value& response, const std::string& alias) {
    return !str_at(response, {"data", alias, "comment", "url"}).empty();
}

asio::awaitable<ToolResult> run_pr_reply(const Args& args, Ctx& ctx) {
    auto* gh = ctx.services.gh;
    if (gh == nullptr) {
        co_return no_gh();
    }
    std::vector<Reply> replies;
    for (const auto& r : args.at("replies").as_array()) {
        const auto& o = r.as_object();
        replies.push_back(Reply{.thread_id = std::string(o.at("thread_id").as_string()),
                                .body = std::string(o.at("body").as_string()),
                                .resolve = !o.contains("resolve") || o.at("resolve").as_bool()});
    }
    if (replies.empty()) {
        co_return fail("replies is empty");
    }
    if (replies.size() > kMaxReplies) {
        co_return fail(std::format("at most {} replies per call", kMaxReplies));
    }
    const auto doc = reply_document(replies);
    std::vector<std::string> argv{"api", "graphql", "-f", "query=" + doc.query};
    for (const auto& [k, v] : doc.variables) {
        argv.insert(argv.end(), {"-f", std::format("{}={}", k, v)});
    }
    auto resp = co_await run_json(*gh, std::move(argv), ctx.cwd);
    if (!resp) {
        co_return fail(resp.error());
    }
    // Resolve only what was answered: a thread whose reply failed stays open.
    std::vector<std::pair<std::size_t, std::string>> to_resolve;
    for (const auto i : posted_replies(replies, *resp)) {
        if (replies[i].resolve) {
            to_resolve.emplace_back(i, replies[i].thread_id);
        }
    }
    std::optional<json::value> resolved;
    std::string resolve_failure;
    if (!to_resolve.empty()) {
        const auto rdoc = resolve_document(to_resolve);
        std::vector<std::string> rargv{"api", "graphql", "-f", "query=" + rdoc.query};
        for (const auto& [k, v] : rdoc.variables) {
            rargv.insert(rargv.end(), {"-f", std::format("{}={}", k, v)});
        }
        auto r = co_await run_json(*gh, std::move(rargv), ctx.cwd);
        if (r) {
            resolved = std::move(*r);
        } else {
            resolve_failure = r.error();
        }
    }
    auto text =
        render_reply_result(replies, *resp, resolved ? &*resolved : nullptr, resolve_failure);
    const bool any_error = text.find("error:") != std::string::npos;
    co_return any_error ? fail(std::move(text)) : ok(std::move(text));
}

} // namespace

ReplyDocument reply_document(const std::vector<Reply>& replies) {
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

ReplyDocument resolve_document(const std::vector<std::pair<std::size_t, std::string>>& threads) {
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

std::vector<std::size_t> posted_replies(const std::vector<Reply>& replies,
                                        const json::value& replied) {
    std::vector<std::size_t> out;
    for (std::size_t i = 0; i < replies.size(); ++i) {
        if (reply_posted(replied, std::format("r{}", i))) {
            out.push_back(i);
        }
    }
    return out;
}

std::string render_reply_result(const std::vector<Reply>& replies,
                                const json::value& replied,
                                const json::value* resolved,
                                std::string_view resolve_failure) {
    const auto errors = errors_by_alias(replied);
    const auto resolve_errors =
        resolved != nullptr ? errors_by_alias(*resolved) : std::map<std::string, std::string>{};
    std::string out;
    std::size_t posted = 0;
    for (std::size_t i = 0; i < replies.size(); ++i) {
        const auto& r = replies[i];
        const auto ra = std::format("r{}", i);
        const auto sa = std::format("s{}", i);
        out += std::format("\n{}: ", r.thread_id);
        if (!reply_posted(replied, ra)) {
            const auto it = errors.find(ra);
            out += "error: " + (it != errors.end() ? it->second : std::string("reply not posted"));
            continue;
        }
        ++posted;
        out += "posted";
        if (!r.resolve) {
            continue;
        }
        const auto* is =
            resolved != nullptr ? at(*resolved, {"data", sa, "thread", "isResolved"}) : nullptr;
        if (is != nullptr && is->is_bool() && is->as_bool()) {
            out += " + resolved";
        } else if (!resolve_failure.empty()) {
            out += "; resolve error: " + std::string(resolve_failure);
        } else {
            const auto it = resolve_errors.find(sa);
            out += "; resolve error: " +
                   (it != resolve_errors.end() ? it->second : std::string("not resolved"));
        }
    }
    return std::format("{} of {} replies posted", posted, replies.size()) + out;
}

constexpr std::string_view kSchema = R"json({
    "type": "object",
    "properties": {
        "replies": {
            "type": "array",
            "description": "one entry per thread",
            "items": {
                "type": "object",
                "properties": {
                    "thread_id": {
                        "type": "string",
                        "description": "the thread id from pr_threads"
                    },
                    "body": {
                        "type": "string",
                        "description": "the reply text"
                    },
                    "resolve": {
                        "type": "boolean",
                        "description": "resolve the thread too (default true)"
                    }
                },
                "required": [
                    "thread_id",
                    "body"
                ]
            }
        }
    },
    "required": [
        "replies"
    ]
})json";

Tool pr_reply_tool() {
    return Tool{
        .name = "pr_reply",
        .description =
            "Answer review threads, all in one call: each reply posts `body` to `thread_id` (from "
            "pr_threads) and, once posted, resolves the thread unless resolve:false. Per reply: "
            "posted + "
            "resolved, or the error.",
        .schema = schema(kSchema),
        .run = run_pr_reply,
    };
}

} // namespace lol::tools::forge
