#pragma once
// PROVISIONAL, owned by slice 05 (provider): written from docs/idea/15-contracts.md § 1 so the
// agent builds before slice 05 lands. Replaced by slice 05's header on rebase.

#include <boost/json/object.hpp>

#include <cstdint>
#include <string>
#include <variant>
#include <vector>

namespace lol::provider {

enum class Role { system, user, assistant, tool };

struct Usage {
    std::int64_t in = 0;
    std::int64_t out = 0;
    std::int64_t cache_read = 0;
    std::int64_t cache_write = 0;
};

struct Text {
    std::string text;
};

struct Thinking {
    std::string text;
    std::string signature;
};

struct Image {
    std::string media_type;
    std::string base64;
};

struct ToolCall {
    std::string id;
    std::string name;
    boost::json::object args;
};

struct ToolResult {
    std::string call_id;
    std::string content;
    bool is_error = false;
};

using Part = std::variant<Text, Thinking, Image, ToolCall, ToolResult>;

struct Message {
    Role role = Role::user;
    std::vector<Part> parts;
    std::string model;
    Usage usage;
};

enum class StopReason { end_turn, tool_use, max_tokens, refusal, error };

} // namespace lol::provider
