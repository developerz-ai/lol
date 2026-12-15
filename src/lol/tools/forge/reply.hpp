#pragma once

#include <boost/json/value.hpp>

#include <cstddef>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace lol::tools::forge {

struct Reply {
    std::string thread_id;
    std::string body;
    bool resolve = true;
};

struct ReplyDocument {
    std::string query; // one aliased mutation: r<i> = reply i, s<i> = resolve of reply i
    std::vector<std::pair<std::string, std::string>> variables; // t<i> = thread id, b<i> = body
};

// Every reply in ONE GraphQL mutation: no call per thread. Values travel as variables, never
// spliced into the document.
[[nodiscard]] ReplyDocument reply_document(const std::vector<Reply>& replies);

// The second (and last) call: resolves, in one mutation, only the threads whose reply was
// confirmed posted. Each entry is (reply index, thread id); the alias is s<reply index>.
[[nodiscard]] ReplyDocument
resolve_document(const std::vector<std::pair<std::size_t, std::string>>& threads);

// Indices of the replies the reply mutation's response confirms posted.
[[nodiscard]] std::vector<std::size_t> posted_replies(const std::vector<Reply>& replies,
                                                      const boost::json::value& replied);

// Per reply: "posted + resolved" / "posted" / "error: …", from data + errors[].path of both
// responses. `resolved` is null when no resolve was sent or the call failed (`resolve_failure`).
// A thread counts as resolved only when GitHub answers isResolved: true.
[[nodiscard]] std::string render_reply_result(const std::vector<Reply>& replies,
                                              const boost::json::value& replied,
                                              const boost::json::value* resolved,
                                              std::string_view resolve_failure);

} // namespace lol::tools::forge
