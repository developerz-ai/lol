#include "lol/provider/message.hpp"

#include "lol/provider/json_util.hpp"

#include <boost/json/monotonic_resource.hpp>
#include <boost/json/parse.hpp>

#include <array>
#include <format>
#include <utility>

namespace lol::provider {

namespace {

constexpr std::array<std::string_view, 4> kRoles{"system", "user", "assistant", "tool"};
constexpr std::array<std::string_view, 5> kStops{
    "end_turn", "tool_use", "max_tokens", "refusal", "error"};

template <typename Enum, std::size_t N>
std::expected<Enum, DecodeError> parse_enum(const std::array<std::string_view, N>& names,
                                            std::string_view value,
                                            std::string_view what) {
    for (std::size_t i = 0; i < N; ++i) {
        if (names[i] == value) {
            return static_cast<Enum>(i);
        }
    }
    return std::unexpected(DecodeError{std::format("unknown {} \"{}\"", what, value)});
}

boost::json::value part_to_json(const Part& part) {
    return std::visit(
        [](const auto& p) -> boost::json::value {
            using T = std::decay_t<decltype(p)>;
            if constexpr (std::is_same_v<T, Text>) {
                boost::json::object o{{"type", "text"}, {"text", p.text}};
                if (!p.phase.empty()) {
                    o["phase"] = p.phase;
                }
                return o;
            } else if constexpr (std::is_same_v<T, Thinking>) {
                return {{"type", "thinking"},
                        {"text", p.text},
                        {"signature", p.signature},
                        {"redacted", p.redacted}};
            } else if constexpr (std::is_same_v<T, Image>) {
                return {{"type", "image"}, {"media_type", p.media_type}, {"data", p.base64}};
            } else if constexpr (std::is_same_v<T, ToolCall>) {
                boost::json::object o{
                    {"type", "tool_call"}, {"id", p.id}, {"name", p.name}, {"args", p.args}};
                if (!p.raw_args.empty()) {
                    o["raw_args"] = p.raw_args;
                }
                return o;
            } else {
                return {{"type", "tool_result"},
                        {"call_id", p.call_id},
                        {"content", p.content},
                        {"is_error", p.is_error}};
            }
        },
        part);
}

std::expected<Part, DecodeError> part_from_json(const boost::json::value& v) {
    const auto* o = v.if_object();
    if (o == nullptr) {
        return std::unexpected(DecodeError{"part is not an object"});
    }
    const auto type = json::string_at(*o, "type");
    if (type == "text") {
        return Text{.text = std::string{json::string_at(*o, "text")},
                    .phase = std::string{json::string_at(*o, "phase")}};
    }
    if (type == "thinking") {
        return Thinking{.text = std::string{json::string_at(*o, "text")},
                        .signature = std::string{json::string_at(*o, "signature")},
                        .redacted = json::bool_at(*o, "redacted")};
    }
    if (type == "image") {
        return Image{.media_type = std::string{json::string_at(*o, "media_type")},
                     .base64 = std::string{json::string_at(*o, "data")}};
    }
    if (type == "tool_call") {
        const auto* args = json::object_at(*o, "args");
        return ToolCall{.id = std::string{json::string_at(*o, "id")},
                        .name = std::string{json::string_at(*o, "name")},
                        // Its own storage: a plain copy keeps the arena the text was parsed in.
                        .args = args != nullptr ? boost::json::object(*args, {})
                                                : boost::json::object{},
                        .raw_args = std::string{json::string_at(*o, "raw_args")}};
    }
    if (type == "tool_result") {
        return ToolResult{.call_id = std::string{json::string_at(*o, "call_id")},
                          .content = std::string{json::string_at(*o, "content")},
                          .is_error = json::bool_at(*o, "is_error")};
    }
    return std::unexpected(DecodeError{std::format("unknown part type \"{}\"", type)});
}

} // namespace

bool bound_to_prefix(const Thinking& thinking) {
    const std::string_view signature = thinking.signature;
    // multi-ai-router's own, over a GPT account's reasoning or plain text: bound to the account.
    if (signature.starts_with("mrs1.") || signature.starts_with("mar1:")) {
        return false;
    }
    if (thinking.redacted) {
        return true;
    }
    if (signature.empty() || signature.starts_with('{')) { // plain text; an OpenAI reasoning item
        return false;
    }
    // OpenRouter's reasoning_details name the vendor that signed them in `format`.
    return !signature.starts_with('[') || signature.contains("\"anthropic-claude");
}

std::string_view to_string(Role role) {
    return kRoles.at(std::to_underlying(role));
}

std::string_view to_string(StopReason reason) {
    return kStops.at(std::to_underlying(reason));
}

boost::json::value to_json(const Message& message) {
    boost::json::array parts{};
    parts.reserve(message.parts.size());
    for (const auto& part : message.parts) {
        parts.push_back(part_to_json(part));
    }
    return {{"role", to_string(message.role)},
            {"model", message.model},
            {"provider", message.provider},
            {"stop", to_string(message.stop)},
            {"usage",
             {{"in", message.usage.in},
              {"out", message.usage.out},
              {"cache_read", message.usage.cache_read},
              {"cache_write", message.usage.cache_write}}},
            {"parts", std::move(parts)}};
}

std::expected<Message, DecodeError> message_from_json(const boost::json::value& json) {
    const auto* o = json.if_object();
    if (o == nullptr) {
        return std::unexpected(DecodeError{"message is not an object"});
    }
    auto role = parse_enum<Role>(kRoles, json::string_at(*o, "role"), "role");
    if (!role) {
        return std::unexpected(role.error());
    }
    auto stop = parse_enum<StopReason>(kStops, json::string_at(*o, "stop"), "stop reason");
    if (!stop) {
        return std::unexpected(stop.error());
    }
    Message m{.role = *role,
              .model = std::string{json::string_at(*o, "model")},
              .provider = std::string{json::string_at(*o, "provider")},
              .stop = *stop};
    if (const auto* u = json::object_at(*o, "usage")) {
        m.usage = Usage{.in = json::int_at(*u, "in").value_or(0),
                        .out = json::int_at(*u, "out").value_or(0),
                        .cache_read = json::int_at(*u, "cache_read").value_or(0),
                        .cache_write = json::int_at(*u, "cache_write").value_or(0)};
    }
    const auto* parts = json::array_at(*o, "parts");
    if (parts == nullptr) {
        return std::unexpected(DecodeError{"message has no parts array"});
    }
    m.parts.reserve(parts->size());
    for (const auto& p : *parts) {
        auto part = part_from_json(p);
        if (!part) {
            return std::unexpected(part.error());
        }
        m.parts.push_back(std::move(*part));
    }
    return m;
}

std::expected<Message, DecodeError> parse_message(std::string_view text) {
    boost::json::parse_options options{};
    options.max_depth = kMaxMessageDepth;
    boost::system::error_code ec{};
    // Gone with this call: message_from_json() copies what it keeps out of the arena.
    std::array<unsigned char, 4096> first;
    boost::json::monotonic_resource arena(first.data(), first.size());
    const auto json = boost::json::parse(text, ec, &arena, options);
    if (ec) {
        return std::unexpected(DecodeError{"message is not JSON: " + ec.message()});
    }
    return message_from_json(json);
}

std::string text_of(const Message& message) {
    std::string out{};
    for (const auto& part : message.parts) {
        if (const auto* t = std::get_if<Text>(&part)) {
            out += t->text;
        }
    }
    return out;
}

} // namespace lol::provider
