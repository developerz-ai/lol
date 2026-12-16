#include "support/requests.hpp"

#include <boost/json/parse.hpp>
#include <boost/json/value.hpp>

namespace lol::e2e {

namespace json = boost::json;

namespace {

std::string content_text(const json::value& content) {
    if (content.is_string()) {
        return std::string{content.get_string()};
    }
    std::string out;
    if (content.is_array()) {
        for (const auto& block : content.get_array()) {
            const auto* obj = block.if_object();
            if (obj == nullptr) {
                continue;
            }
            if (const auto* text = obj->if_contains("text"); text != nullptr && text->is_string()) {
                out += text->get_string();
            }
        }
    }
    return out;
}

} // namespace

std::optional<SentToolResult> sent_tool_result(const std::vector<HttpRequest>& requests,
                                               std::string_view tool_use_id) {
    for (std::size_t i = 0; i < requests.size(); ++i) {
        boost::system::error_code ec;
        const auto body = json::parse(requests[i].body, ec);
        const auto* root = ec ? nullptr : body.if_object();
        const auto* messages = root == nullptr ? nullptr : root->if_contains("messages");
        if (messages == nullptr || !messages->is_array()) {
            continue;
        }
        for (const auto& message : messages->get_array()) {
            const auto* msg = message.if_object();
            const auto* content = msg == nullptr ? nullptr : msg->if_contains("content");
            if (content == nullptr || !content->is_array()) {
                continue;
            }
            for (const auto& block : content->get_array()) {
                const auto* b = block.if_object();
                if (b == nullptr) {
                    continue;
                }
                const auto* type = b->if_contains("type");
                const auto* id = b->if_contains("tool_use_id");
                if (type == nullptr || !type->is_string() || type->get_string() != "tool_result" ||
                    id == nullptr || !id->is_string() || id->get_string() != tool_use_id) {
                    continue;
                }
                const auto* is_error = b->if_contains("is_error");
                const auto* text = b->if_contains("content");
                return SentToolResult{
                    .request = i,
                    .is_error = is_error != nullptr && is_error->is_bool() && is_error->get_bool(),
                    .text = text == nullptr ? std::string{} : content_text(*text)};
            }
        }
    }
    return std::nullopt;
}

} // namespace lol::e2e
