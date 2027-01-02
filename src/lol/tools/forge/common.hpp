#pragma once

// Helpers the forge tools share: the one-call PR status fetch and argument access.

#include "lol/tools/forge/gh.hpp"
#include "lol/tools/forge/threads.hpp"
#include "lol/tools/forge/verdict.hpp"
#include "lol/tools/result.hpp"
#include "lol/tools/tool.hpp"

#include <boost/asio/any_io_executor.hpp>
#include <boost/asio/awaitable.hpp>
#include <boost/json/array.hpp>
#include <boost/json/value.hpp>

#include <cstdint>
#include <expected>
#include <filesystem>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace lol::tools {
class Reminders;
} // namespace lol::tools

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

// A merge commit as its base branch has it now.
struct Landed {
    PrFacts facts{}; // for decide(): its checks alone, with nothing of a PR in their way
    std::string tip; // where the base branch is
};

// A repository by name, for calls that depend on no checkout.
struct Repo {
    std::string host;
    std::string owner;
    std::string name;
};

// That of `https://github.com/acme/widget/pull/12`.
[[nodiscard]] std::optional<Repo> repo_of(std::string_view pr_url);

// One GraphQL call (more past 100 checks). A commit GitHub does not show yet is an error.
[[nodiscard]] boost::asio::awaitable<std::expected<Landed, std::string>>
fetch_landed(GhRunner& gh, const Repo& repo, const std::string& sha, const std::string& base);

// Who looks at what a merge starts, and who hears of it.
struct Watcher {
    explicit Watcher(const Ctx& ctx);

    Watcher(GhRunner& runner, boost::asio::any_io_executor on, std::shared_ptr<Reminders> to)
        : gh(&runner), executor(std::move(on)), main(std::move(to)) {}

    GhRunner* gh;
    boost::asio::any_io_executor executor;
    std::shared_ptr<Reminders> main;
    std::string where; // where_it_is()
};

// Looks at the checks of a merge commit on its base branch from now on, in the background: red
// wakes main once, green and none are silent. `merged` names the commit. What the result of the
// call says about it, a line; empty when GitHub named no commit, or this one was watched already.
[[nodiscard]] std::string watch_merge(const PrFacts& merged, const Watcher& watcher);

// Looks at a PR from now on that waits for nothing but a person's review, in the background and far
// apart: news wakes main, once for what comes together. `s` is how main is shown it now. What the
// result says about it, a sentence; empty when this lol does not stay open (ForgeState::on_review).
[[nodiscard]] std::string
watch_review(const Status& s, const Watcher& watcher, const std::filesystem::path& cwd);

// Goes on with what an earlier lol on this session watched. Nothing where watch_review does none.
void watch_reviews_again(const Watcher& watcher, const ReviewsKept& kept);

// An agent is shown this status: its verdict and its reviews are no news to such a watch.
void note_shown(ForgeState& state, const Status& s);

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
    "comments(first: 1) { nodes { replyTo { id } } } id";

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

// Whether what runs in ctx.cwd is about the project's own PRs (Services::in_project).
[[nodiscard]] bool of_project(const Ctx& ctx);

// What a text about a PR of another repository ends with: how to name it in the next call, as its
// number can be one here too. Empty for the project's own.
[[nodiscard]] std::string where_it_is(const Ctx& ctx);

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
