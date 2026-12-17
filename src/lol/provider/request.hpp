#pragma once

// What a caller asks a provider for: one model turn.

#include "lol/provider/message.hpp"

#include <boost/json/object.hpp>

#include <cstdint>
#include <string>
#include <vector>

namespace lol::provider {

struct ToolDef {
    std::string name{};
    std::string description{};
    boost::json::object schema{}; // JSON Schema of the args object
};

enum class Reasoning : std::uint8_t { off, low, medium, high };

struct Request {
    std::string model{};
    std::string system{};
    std::vector<Message> messages{};
    std::vector<ToolDef> tools{};
    std::int64_t max_tokens = 16384;
    Reasoning reasoning = Reasoning::off;
    std::string cache_key{}; // session id; OpenAI-compat `prompt_cache_key` when the quirk says so
};

} // namespace lol::provider
