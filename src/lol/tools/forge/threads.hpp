#pragma once

#include <boost/json/value.hpp>

#include <cstddef>
#include <expected>
#include <string>
#include <vector>

namespace lol::tools::forge {

struct ThreadComment {
    std::string author;
    std::string body;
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
};

// What a reviewer wrote outside threads: the body of a review, or a comment on the PR.
struct Said {
    std::string author;
    std::string what; // "review, CHANGES_REQUESTED, of 1a2b3c4" or "comment"
    std::string body;
};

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
[[nodiscard]] std::vector<Said> parse_said(const boost::json::value& response);

// What they say, as a reader sees it, each cut to kSaidMax unless `all`. Empty for none.
inline constexpr std::size_t kSaidMax = 4000;
[[nodiscard]] std::string render_said(const std::vector<Said>& said, bool all);

// The pr threads text for these threads (the hunk cut to its last 15 lines).
[[nodiscard]] std::string render_threads(const std::vector<ReviewThread>& threads, bool all);

} // namespace lol::tools::forge
