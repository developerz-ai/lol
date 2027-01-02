#pragma once

#include <boost/json/value.hpp>

#include <cstddef>
#include <cstdint>
#include <expected>
#include <map>
#include <string>
#include <string_view>
#include <vector>

namespace lol::config {
class Scrubber;
} // namespace lol::config

namespace lol::tools::forge {

// People of the repository, by GitHub's authorAssociation. Anybody else can write on a public one.
[[nodiscard]] bool is_insider(std::string_view role);

struct ThreadComment {
    std::string author;
    std::string body;
    bool ours = false;     // written by the gh login lol acts as
    bool outsider = false; // of a person with no part in the repository: anybody, on a public one
};

struct ReviewThread {
    std::string id;
    std::string path;
    long long line = 0; // 0 when GitHub has no line (outdated thread on removed code)
    bool resolved = false;
    bool outdated = false;
    std::string diff_hunk;
    std::vector<ThreadComment> comments;
    std::size_t comments_total = 0; // GitHub's count; more than `comments` when past the first 50
    ThreadComment newest;           // the last one then, which `comments` does not reach
    bool bot = false;               // opened by a bot (an AI reviewer), not a person
    bool last_ours = false;         // the newest comment is ours: answered, nobody wrote after it
};

// What a reviewer wrote outside threads: the body of a review, or a comment on the PR.
struct Said {
    std::string author;
    std::string what; // "review, CHANGES_REQUESTED, of 1a2b3c4" or "comment"
    std::string body;
    bool outsider = false; // ThreadComment::outsider
};

// The PR's conversation (the comments under the PR, not in threads), read to its last page: they
// have nothing to resolve, but a "please also change X" there is work, and the last word tells
// whether it is answered.
struct ConversationComment {
    std::string id;     // GitHub's node id: pr_write reply answers it by this
    std::string url;    // …#issuecomment-<n>
    std::string author; // its login
    std::string body;   // as a reader sees it
    std::string created;
    std::string updated; // GitHub's updatedAt: an edit moves it, and so does hiding it
    bool bot = false;
    bool ours = false;
    bool insider = false;  // an owner, member or collaborator of the repository
    bool outsider = false; // ThreadComment::outsider
    bool hidden = false;   // minimized on GitHub: dealt with
    bool answered = false; // see mark_answered
};

// The comments in `nodes` (GraphQL IssueComment objects), oldest first.
[[nodiscard]] std::vector<ConversationComment> conversation_of(const boost::json::array& nodes);

// GitHub keeps no resolved state for a comment, so the proof that one was answered is in the
// answer: a later comment of ours that links it (its whole address, as pr_write reply writes) or
// quotes a line that no other comment holds (GitHub's "Quote reply"). A comment edited after that
// answer was written may ask for something new: it has none yet, whatever is edited in the answer.
void mark_answered(std::vector<ConversationComment>& comments);

// A PR's comments by their id.
using Conversation = std::map<std::string, ConversationComment>;

struct CommentPage {
    std::vector<ConversationComment> comments;
    std::size_t total = 0; // of the whole conversation, where the query asks for it
    bool has_next = false;
    std::string end_cursor;
};

// One comments page of the GraphQL response (data.repository.pullRequest.comments), oldest first.
// A missing list is an error: an unread page must never read as "nothing said".
[[nodiscard]] std::expected<CommentPage, std::string>
parse_comment_page(const boost::json::value& response);

// The conversation section of pr threads: the count, who had the last word, and what still wants
// an answer: every comment of a person that has none, a bot's since our last word (all of them
// with `all`), each cut to kSaidMax unless `all`. Empty for none.
// `known`: whose keys no cut goes through; null: the key shapes alone.
[[nodiscard]] std::string render_conversation(const std::vector<ConversationComment>& comments,
                                              bool all,
                                              const config::Scrubber* known = nullptr);

struct ThreadPage {
    std::vector<ReviewThread> threads;
    bool has_next = false;
    std::string end_cursor;
};

// One reviewThreads page of the GraphQL response (data.repository.pullRequest.reviewThreads).
[[nodiscard]] std::expected<ThreadPage, std::string>
parse_thread_page(const boost::json::value& response);

// The reviews and comments beside the threads, from the same response; the PR author's own words
// and empty bodies left out.
[[nodiscard]] std::vector<Said> parse_said(const boost::json::array& reviews);

// What they say, as a reader sees it, each cut to kSaidMax unless `all`. Empty for none.
inline constexpr std::size_t kSaidMax = 4000;
[[nodiscard]] std::string
render_said(const std::vector<Said>& said, bool all, const config::Scrubber* known = nullptr);

// Which threads `pr threads` shows: unresolved ones (all: resolved too) under `path` (a file, or a
// directory and everything below it; empty: every path), `limit` of them from `offset`.
inline constexpr std::size_t kThreadPage = 50; // as many as one pr_write reply call answers

struct ThreadView {
    std::int64_t pr = 0; // named in the call that pages on
    bool all = false;
    std::string path;
    std::size_t offset = 0;
    std::size_t limit = kThreadPage;
};

// The pr threads text for these threads: a count, the next offset when more are left, a per-file
// summary when they span files, then each thread (its hunk cut to the last 15 lines, without the
// private keys and those that `known` knows; one of these over several lines is not known there, as
// each line of a hunk has a `+`, a `-` or a blank in front).
[[nodiscard]] std::string render_threads(const std::vector<ReviewThread>& threads,
                                         const ThreadView& view,
                                         const config::Scrubber* known);

} // namespace lol::tools::forge
