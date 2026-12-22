#pragma once

#include <boost/json/value.hpp>

#include <cstddef>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace lol::tools::forge {

// One entry of pr_write reply: an answer in a review thread, or to a comment on the PR (`pr
// threads` lists both with their ids). No body: resolve only, allowed on a thread whose last word
// is ours (a human's thread is never closed without an answer).
struct Reply {
    std::string thread_id; // the thread; for a comment, the pull request it is posted on
    std::string body;
    bool resolve = true;
    bool comment = false; // answers a comment on the PR: posted beside it, nothing to resolve
};

// Replies and resolves go out in aliased mutations of this many each: never a call per thread, and
// small enough that GitHub does not refuse the size.
inline constexpr std::size_t kMutationBatch = 10;

struct ReplyDocument {
    std::string query; // one aliased mutation: r<i> = reply i, s<i> = resolve i
    std::vector<std::pair<std::string, std::string>> variables; // t<i> = thread id, b<i> = body
};

// What these ids name, in ONE GraphQL query (variables t0…): the thread or comment itself, never
// the PR's whole list.
[[nodiscard]] ReplyDocument named_document(std::span<const std::string> ids);

// These replies in ONE GraphQL mutation (aliases r0…). Values travel as variables, never spliced
// into the document.
[[nodiscard]] ReplyDocument reply_document(std::span<const Reply> replies);

// These threads resolved in ONE mutation. Each entry is (index, thread id); the alias is s<index>.
[[nodiscard]] ReplyDocument
resolve_document(std::span<const std::pair<std::size_t, std::string>> threads);

} // namespace lol::tools::forge
