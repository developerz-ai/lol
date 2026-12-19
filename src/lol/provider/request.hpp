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
    // Whoever spawned the agent chose `reasoning` (`task {thinking}`), off included: no default
    // by tier and role replaces it.
    bool reasoning_chosen = false;
    // lol chose the model, the user did not name it: only hosts that do not keep what is sent.
    // OpenRouter can be asked for that; no other gateway lol knows can.
    bool deny_data_collection = false;
    // False: a provider that is down ends the call after the quick tries, for a caller that has
    // another model to turn to (an automatic pick, which main replaces; docs/idea/15 § 2).
    bool wait_out_outages = true;
    std::string cache_key{}; // session id; OpenAI-compat `prompt_cache_key` when the quirk says so
    std::string agent{};     // the asking agent's name ("main", a subagent's); empty = unnamed
};

} // namespace lol::provider
