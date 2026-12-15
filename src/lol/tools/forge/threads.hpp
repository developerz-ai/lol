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

struct ThreadPage {
    std::vector<ReviewThread> threads;
    bool has_next = false;
    std::string end_cursor;
};

// One reviewThreads page of the GraphQL response (data.repository.pullRequest.reviewThreads).
[[nodiscard]] std::expected<ThreadPage, std::string>
parse_thread_page(const boost::json::value& response);

// The pr threads text for these threads (the hunk cut to its last 15 lines).
[[nodiscard]] std::string render_threads(const std::vector<ReviewThread>& threads, bool all);

} // namespace lol::tools::forge
