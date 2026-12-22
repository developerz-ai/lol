// pr_write reply (contracts § 3b): answer many review threads at once and resolve them. Only the
// named threads are read, in one request. Replies go out kMutationBatch per aliased mutation, then
// the answered threads are resolved the same way: a few calls for fifty threads, never two per
// thread. A thread is resolved without a reply only when its last word is already ours; a thread
// someone wrote in after us stays open until answered. A comment on the PR has no resolved state:
// its answer links it, and that link is what tells it apart as answered (mark_answered).

#include "lol/tools/forge/reply.hpp"

#include "lol/guards/guards.hpp"
#include "lol/tools/builtin.hpp"
#include "lol/tools/forge/common.hpp"
#include "lol/tools/forge/receipt.hpp"
#include "lol/tools/services.hpp"

#include <algorithm>
#include <cstdint>
#include <expected>
#include <format>
#include <initializer_list>
#include <optional>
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

// What an id in `replies` names: a review thread, or a comment on the PR itself.
struct Named {
    std::string id;
    std::int64_t pr = 0;
    std::string where;      // "src/a.cpp:3", "ann's comment"
    std::string last_own;   // the newest comment of the thread, when it is ours
    bool last_ours = false; // nobody wrote after us
    bool resolved = false;
    bool bot = false; // opened by a bot, not a person
    // A comment's: the PR to post on, the link that marks the answer, ours that hold it already.
    std::string post_on;
    std::string link;
    std::vector<std::string> answers;
};

// What happened to one entry; rendered one line each.
struct Outcome {
    Reply reply;
    const Named* named = nullptr;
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
            batch.push_back(todo[i]->reply);
        }
        auto resp = co_await run_json(gh, graphql_argv(reply_document(batch)), cwd);
        for (auto i = from; i < to; ++i) {
            auto& o = *todo[i];
            const auto alias = std::format("r{}", i - from);
            if (resp && (!str_at(*resp, {"data", alias, "comment", "url"}).empty() ||
                         !str_at(*resp, {"data", alias, "commentEdge", "node", "url"}).empty())) {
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
            batch.emplace_back(i - from, todo[i]->named->id);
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
    } else if (o.named->resolved && o.want_resolve && o.failed.empty()) {
        state += state.empty() ? "already resolved" : ", already resolved";
    }
    if (!o.failed.empty()) {
        state += std::format("{}failed: {}", state.empty() ? "" : ", ", o.failed);
    }
    return std::format("\n{} ({}): {}", o.named->id, o.named->where, state);
}

bool flag_at(const json::value& v, std::initializer_list<std::string_view> path) {
    const auto* p = at(v, path);
    return p != nullptr && p->is_bool() && p->as_bool();
}

std::int64_t number_at(const json::value& v, std::initializer_list<std::string_view> path) {
    const auto* p = at(v, path);
    return p != nullptr && p->is_int64() ? p->as_int64() : 0;
}

const json::array& list_at(const json::value& v, std::initializer_list<std::string_view> path) {
    static const json::array none;
    const auto* p = at(v, path);
    return p != nullptr && p->is_array() ? p->as_array() : none;
}

// One node of the named_document answer; nullopt when it is neither, or of another repository.
std::optional<Named> named_from(const json::value& node, std::string_view repository) {
    const auto kind = str_at(node, {"__typename"});
    if (str_at(node, {"pullRequest", "repository", "nameWithOwner"}) != repository) {
        return std::nullopt;
    }
    Named n{.id = str_at(node, {"id"}),
            .pr = number_at(node, {"pullRequest", "number"}),
            .where = {},
            .last_own = {},
            .post_on = {},
            .link = {},
            .answers = {}};
    if (kind == "PullRequestReviewThread") {
        const auto line = number_at(node, {"line"});
        n.where = std::format(
            "{}:{}", str_at(node, {"path"}), line != 0 ? line : number_at(node, {"originalLine"}));
        n.resolved = flag_at(node, {"isResolved"});
        if (const auto& first = list_at(node, {"first", "nodes"}); !first.empty()) {
            n.bot = str_at(first.front(), {"author", "__typename"}) == "Bot";
        }
        if (const auto& last = list_at(node, {"last", "nodes"}); !last.empty()) {
            n.last_ours = flag_at(last.front(), {"viewerDidAuthor"});
            n.last_own = n.last_ours ? trim(str_at(last.front(), {"body"})) : std::string();
        }
        return n;
    }
    if (kind != "IssueComment") {
        return std::nullopt;
    }
    const auto author = str_at(node, {"author", "login"});
    n.where = (author.empty() ? "ghost" : author) + "'s comment";
    n.post_on = str_at(node, {"pullRequest", "id"});
    n.link = std::format("Re [{}]({}):", n.where, str_at(node, {"url"}));
    const auto updated = str_at(node, {"updatedAt"});
    for (const auto& c : list_at(node, {"pullRequest", "comments", "nodes"})) {
        // One written before the comment's last edit answered other words (mark_answered).
        if (flag_at(c, {"viewerDidAuthor"}) && str_at(c, {"createdAt"}) >= updated) {
            n.answers.push_back(trim(str_at(c, {"body"})));
        }
    }
    return n;
}

// The threads and comments `ids` name, one request whatever the PR holds. An id GitHub does not
// know is left out; any other gap in the answer is an error, never "not there".
asio::awaitable<std::expected<std::vector<Named>, std::string>>
fetch_named(GhRunner& gh, const std::vector<std::string>& ids, const std::filesystem::path& cwd) {
    auto argv = graphql_argv(named_document(ids));
    argv.insert(argv.end(), {"-F", "owner={owner}", "-F", "name={repo}"});
    auto resp = co_await run_json(gh, std::move(argv), cwd);
    if (!resp) {
        co_return std::unexpected(resp.error());
    }
    for (const auto& e : list_at(*resp, {"errors"})) {
        if (str_at(e, {"type"}) != "NOT_FOUND") {
            co_return std::unexpected(std::format("GitHub returned partial data ({}); nothing "
                                                  "posted, try again",
                                                  str_at(e, {"message"})));
        }
    }
    const auto repository = str_at(*resp, {"data", "repository", "nameWithOwner"});
    const auto* nodes = at(*resp, {"data", "nodes"});
    if (repository.empty() || nodes == nullptr || !nodes->is_array()) {
        co_return std::unexpected(std::string("GitHub's answer names no threads; nothing posted, "
                                              "try again"));
    }
    std::vector<Named> out;
    for (const auto& node : nodes->as_array()) {
        if (auto n = node.is_object() ? named_from(node, repository) : std::nullopt) {
            out.push_back(std::move(*n));
        }
    }
    co_return out;
}

} // namespace

ReplyDocument named_document(std::span<const std::string> ids) {
    ReplyDocument doc;
    std::string params;
    std::string list;
    for (std::size_t i = 0; i < ids.size(); ++i) {
        params += std::format(", $t{}: ID!", i);
        list += std::format("{}$t{}", i == 0 ? "" : ", ", i);
        doc.variables.emplace_back(std::format("t{}", i), ids[i]);
    }
    doc.query = std::format(
        "query($owner: String!, $name: String!{}) {{ repository(owner: $owner, name: $name) {{ "
        "nameWithOwner }} nodes(ids: [{}]) {{ __typename ... on PullRequestReviewThread {{ id "
        "isResolved path line originalLine pullRequest {{ number repository {{ nameWithOwner }} }} "
        "first: comments(first: 1) {{ nodes {{ author {{ __typename }} }} }} last: comments(last: "
        "1) {{ nodes {{ viewerDidAuthor body }} }} }} ... on IssueComment {{ id url updatedAt "
        "author {{ login }} pullRequest {{ id number repository {{ nameWithOwner }} "
        "comments(last: 50) {{ nodes {{ viewerDidAuthor createdAt body }} }} }} }} }} }}",
        params,
        list);
    return doc;
}

ReplyDocument reply_document(std::span<const Reply> replies) {
    ReplyDocument doc;
    std::string params;
    std::string body;
    for (std::size_t i = 0; i < replies.size(); ++i) {
        const auto& r = replies[i];
        params += std::format("{}$t{}: ID!, $b{}: String!", i == 0 ? "" : ", ", i, i);
        body += r.comment
                    ? std::format(" r{0}: addComment(input: {{subjectId: $t{0}, body: $b{0}}}) {{ "
                                  "commentEdge {{ node {{ url }} }} }}",
                                  i)
                    : std::format(
                          " r{0}: addPullRequestReviewThreadReply(input: "
                          "{{pullRequestReviewThreadId: $t{0}, body: $b{0}}}) {{ comment {{ url "
                          "}} }}",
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
    std::vector<std::string> ids;
    std::string twice;
    for (const auto& r : replies) {
        if (std::ranges::contains(ids, r.thread_id)) {
            twice += std::format("{}{}", twice.empty() ? "" : ", ", r.thread_id);
        } else {
            ids.push_back(r.thread_id);
        }
    }
    const auto named = co_await fetch_named(*gh, ids, ctx.cwd);
    if (!named) {
        co_return fail(named.error());
    }
    // The ids name the PR; `pr` says which one was meant.
    const auto pr = opt_int(args, "pr").value_or(named->empty() ? 0 : named->front().pr);
    std::vector<Outcome> outcomes;
    outcomes.reserve(replies.size());
    std::string unknown;
    for (const auto& id : ids) {
        const auto it =
            std::ranges::find_if(*named, [&](const Named& n) { return n.id == id && n.pr == pr; });
        if (it == named->end()) {
            unknown += std::format("{}{}", unknown.empty() ? "" : ", ", id);
            continue;
        }
        outcomes.push_back(Outcome{.reply = *std::ranges::find(replies, id, &Reply::thread_id),
                                   .named = &*it,
                                   .said = Outcome::Said::none,
                                   .want_resolve = false,
                                   .resolved = false,
                                   .failed = {}});
    }
    const auto of_pr = pr == 0 ? std::string("this repository") : std::format("#{}", pr);
    if (!unknown.empty() || !twice.empty()) {
        co_return fail(std::format(
            "nothing posted:{}{} fix the list (`pr {{action: \"threads\"{}}}` lists the "
            "threads and comments with their ids)",
            unknown.empty() ? "" : std::format(" not review threads of {}: {};", of_pr, unknown),
            twice.empty() ? "" : std::format(" named twice: {};", twice),
            pr == 0 ? "" : std::format(", pr: {}", pr)));
    }
    std::vector<Outcome*> to_post;
    for (auto& o : outcomes) {
        const auto& n = *o.named;
        auto& reply = o.reply;
        reply.comment = !n.post_on.empty();
        o.want_resolve = reply.resolve && !reply.comment;
        if (reply.body.empty()) {
            if (reply.comment) {
                o.failed = "a comment has nothing to resolve: give a body";
            } else if (!reply.resolve) {
                o.failed = "nothing to do: no body and resolve: false";
            } else if (!n.resolved && !n.last_ours) {
                o.failed = std::format(
                    "{} thread and the last word is not yours: reply first (give a body), "
                    "then it resolves",
                    n.bot ? "a review bot's" : "a human reviewer's");
            }
            continue;
        }
        if (reply.comment) { // the link is what marks the comment answered
            reply.thread_id = n.post_on;
            reply.body = std::format("{}\n\n{}", n.link, reply.body);
        }
        // A re-run after a failure never posts the same answer twice; but in a thread only an
        // answer that is still the last word counts: after a reviewer's follow-up, the same words
        // are a new answer.
        if (reply.comment ? std::ranges::contains(n.answers, reply.body)
                          : n.last_ours && n.last_own == reply.body) {
            o.said = Outcome::Said::already;
        } else {
            to_post.push_back(&o);
        }
    }
    co_await post(*gh, to_post, ctx.cwd);
    std::vector<Outcome*> to_resolve;
    for (auto& o : outcomes) {
        if (o.want_resolve && o.failed.empty() && !o.named->resolved) {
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
        with_body += o.reply.body.empty() ? 0U : 1U;
        replied += o.said == Outcome::Said::none ? 0 : 1;
        wanted += o.want_resolve ? 1 : 0;
        resolved += o.want_resolve && (o.resolved || o.named->resolved) ? 1 : 0;
        failed = failed || !o.failed.empty();
        lines += line_of(o);
    }
    auto text = std::format("replied {} of {}, resolved {} of {} on {}{}",
                            replied,
                            with_body,
                            resolved,
                            wanted,
                            of_pr,
                            lines);
    text += co_await refresh_receipt(*gh, pr, ctx);
    co_return failed ? fail(std::move(text)) : ok(std::move(text));
}

} // namespace lol::tools::forge
