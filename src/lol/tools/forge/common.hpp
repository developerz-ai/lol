#pragma once

// Helpers the forge tools share: the one-call PR status fetch and argument access.

#include "lol/tools/forge/gh.hpp"
#include "lol/tools/forge/threads.hpp"
#include "lol/tools/forge/verdict.hpp"
#include "lol/tools/result.hpp"
#include "lol/tools/tool.hpp"

#include <boost/asio/awaitable.hpp>
#include <boost/json/array.hpp>
#include <boost/json/value.hpp>

#include <cstdint>
#include <expected>
#include <filesystem>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace lol::tools::forge {

struct Status {
    PrFacts facts;
    Decision decision;
};

// ONE `gh api graphql` call on the fast path (more only past 100 review threads, via
// fetch_threads): the PR (by number, or the current branch's latest), its head commit's check
// rollup with step counts and annotations, mergeability, review decision, thread states. A partial
// response is an error, never a verdict.
[[nodiscard]] boost::asio::awaitable<std::expected<Status, std::string>>
fetch_status(GhRunner& gh, std::optional<std::int64_t> pr, const std::filesystem::path& cwd);

// Every review thread of the PR: 100 per page, following cursors to the end (a repeated cursor or
// more than 50 pages is an error, never a short list), deduped by id.
// `said`: also the reviews' bodies; `conversation`: also every PR comment, paged to the end (the
// first page comes with the first threads page; more cost a call per 100).
[[nodiscard]] boost::asio::awaitable<std::expected<std::vector<ReviewThread>, std::string>>
fetch_threads(GhRunner& gh,
              std::int64_t pr,
              const std::filesystem::path& cwd,
              std::vector<Said>* said = nullptr,
              std::vector<ConversationComment>* conversation = nullptr);

// What lol reads of a review, as GraphQL fields.
inline constexpr std::string_view kReviewFields =
    "authorAssociation author { __typename login } viewerDidAuthor state body commit { oid } "
    "comments(first: 1) { nodes { replyTo { id } } }";

// Every review of the PR, oldest first. `newest` is the last page as another query read it
// (`reviews(last: 100) { pageInfo { hasPreviousPage startCursor } nodes { kReviewFields } }`); the
// ones before it cost a call per 100. Each answer in a thread is a review of its own, so ours alone
// can fill that page and hide what a person wrote.
[[nodiscard]] boost::asio::awaitable<std::expected<boost::json::array, std::string>>
all_reviews(GhRunner& gh,
            std::int64_t pr,
            const boost::json::value* newest,
            const std::filesystem::path& cwd);

// The PR's whole conversation, oldest first, with what is answered marked. Read once per session
// (`url` is the PR's), then only what changed since: one call when nothing did.
[[nodiscard]] boost::asio::awaitable<std::expected<std::vector<ConversationComment>, std::string>>
fetch_conversation(GhRunner& gh,
                   std::int64_t pr,
                   const std::string& url,
                   const std::filesystem::path& cwd);

[[nodiscard]] int unresolved_count(const std::vector<ReviewThread>& threads);

// The status GraphQL document (exposed for the fixture test).
[[nodiscard]] std::string status_query(bool by_branch);

// What the status says, after lol did what it can do by itself about a red one: re-run once what
// failed for a reason that is not the change (contracts § 3b).
struct Settled {
    std::string text;
    bool rerunning = false; // the result of a re-run is still to come
};

[[nodiscard]] boost::asio::awaitable<Settled>
settle_status(GhRunner& gh, const Status& s, const std::filesystem::path& cwd);

[[nodiscard]] std::optional<std::int64_t> opt_int(const Args& args, std::string_view key);
[[nodiscard]] bool opt_bool(const Args& args, std::string_view key, bool fallback = false);
[[nodiscard]] std::string opt_str(const Args& args, std::string_view key);

[[nodiscard]] ToolResult no_gh();

// The actions behind `pr` and `pr_write` (contracts § 3b). tools.cpp dispatches to them after it
// has checked that ctx.services.gh is set and that the action's required arguments are present.
[[nodiscard]] boost::asio::awaitable<ToolResult> pr_status_action(const Args& args, Ctx& ctx);
[[nodiscard]] boost::asio::awaitable<ToolResult> pr_threads_action(const Args& args, Ctx& ctx);
[[nodiscard]] boost::asio::awaitable<ToolResult> pr_logs_action(const Args& args, Ctx& ctx);
[[nodiscard]] boost::asio::awaitable<ToolResult> pr_wait_action(const Args& args, Ctx& ctx);
[[nodiscard]] boost::asio::awaitable<ToolResult> pr_create_action(const Args& args, Ctx& ctx);
[[nodiscard]] boost::asio::awaitable<ToolResult> pr_reply_action(const Args& args, Ctx& ctx);
[[nodiscard]] boost::asio::awaitable<ToolResult> pr_merge_action(const Args& args, Ctx& ctx);

} // namespace lol::tools::forge
