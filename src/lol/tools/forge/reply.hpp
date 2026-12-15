#pragma once

#include <boost/json/value.hpp>

#include <string>
#include <utility>
#include <vector>

namespace lol::tools::forge {

struct Reply {
    std::string thread_id;
    std::string body;
    bool resolve = true;
};

struct ReplyDocument {
    std::string query; // one mutation: r<i> = reply, s<i> = resolve (aliased)
    std::vector<std::pair<std::string, std::string>> variables; // t<i> = thread id, b<i> = body
};

// Every reply (and resolve) in ONE GraphQL mutation: no call per thread. Values travel as
// variables, never spliced into the document.
[[nodiscard]] ReplyDocument reply_document(const std::vector<Reply>& replies);

// Per reply: "posted + resolved" / "posted" / "error: …", from data + errors[].path.
[[nodiscard]] std::string render_reply_result(const std::vector<Reply>& replies,
                                              const boost::json::value& response);

} // namespace lol::tools::forge
