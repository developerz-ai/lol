#pragma once

// What a caller asks a provider for: one model turn.

#include "lol/provider/message.hpp"
#include "lol/provider/messages.hpp"
#include "lol/provider/quirks.hpp"
#include "lol/provider/reasoning.hpp"

#include <boost/json/object.hpp>

#include <chrono>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace lol::provider {

struct ToolDef {
    std::string name{};
    std::string description{};
    boost::json::object schema{}; // JSON Schema of the args object
};

struct Request {
    std::string model{};
    std::string system{};
    // The volatile end of the system prompt (date, staff, git, tree): after the cached part, so a
    // change to it leaves the long stable part warm. Anthropic: a second system block without a
    // mark; the OpenAI formats: appended after a blank line.
    std::string system_tail{};
    Messages messages{}; // shared with the history they come from, never copied
    std::vector<ToolDef> tools{};
    std::int64_t max_tokens = 16384;
    // A step of an agent's own work: where the user chose a level above `high`, its reply may take
    // more than max_tokens (docs/idea/15 § 11).
    bool long_reply = false;
    // How much more, for the model asked for: the hub says it, 0 = no more. Whoever stands in for
    // that model gets max_tokens, and so does it when it is sent a lower level than the user chose,
    // or once its provider refused the longer reply.
    std::int64_t longest_reply = 0;
    Reasoning reasoning = Reasoning::off;
    // The model list says this model can think: then `off` has to be said (left out, most think at
    // their dearest level). False: unknown or it cannot, and no reasoning parameter is sent for
    // `off`. The router sets it per target.
    bool reasons = false;
    // Whoever spawned the agent chose `reasoning` (`task {thinking}`), off included: no default
    // by tier and role replaces it.
    bool reasoning_chosen = false;
    // lol chose the model, the user did not name it: only hosts that do not keep what is sent.
    // OpenRouter can be asked for that; no other gateway lol knows can.
    bool deny_data_collection = false;
    // False: a provider that is down ends the call after the quick tries, for a caller that has
    // another model to turn to (an automatic pick, which main replaces; docs/idea/15 § 2).
    bool wait_out_outages = true;
    // The provider has broken on this request, or on what it was changed from, since then
    // (Error::broken_since).
    std::optional<std::chrono::system_clock::time_point> broken_since{};
    // Nothing is left to change about it, and the run ends with it. A provider that is ill may
    // refuse the long requests alone for a while: it is asked on, half an hour from the first
    // failure.
    bool ask_on = false;
    // How long it waits for a quota that is used up; unset: until it is back. A subagent's: main
    // sits and waits for it, and can give its work to another model.
    std::optional<std::chrono::minutes> longest_park{};
    std::string agent{}; // the asking agent's name ("main", a subagent's); empty = unnamed
    // How the model list says this model takes thinking (Anthropic format); the router sets it per
    // target. Unset: a form learned from a 400, else the model's name decides.
    std::optional<ThinkingForm> thinking_form{};
    // The levels the model list says this model takes; empty: it does not say. The router sets it
    // per target.
    std::vector<Reasoning> efforts{};
    // What `model` is where a gateway says so and the id does not (ModelInfo::stands_for): which
    // quirks, cache marks and thinking it takes goes by this name. The router sets it per target.
    std::string stands_for{};
    // The session's random secret (the store keeps it, Sessions::secret). The provider layer turns
    // it into session_key(secret, host, agent) for the host it calls: the `x-session-id` header,
    // and `prompt_cache_key` where the quirk allows. Empty: no session header.
    std::string session_secret{};
    // False for a one-shot request (judge, pulse): nothing will read a cache written for it, so no
    // cache mark is sent.
    bool cache = true;
    // The agent waited past 5 minutes between two calls once: cache marks last an hour (2x a write,
    // against rewriting all after each gap). The router sets it.
    bool cache_hour = false;
    // The agent waits, and asks for nothing: what its last request cached, which this one repeats,
    // is read again and so stays for another five minutes. Router::stream.
    bool keep_warm = false;
    // How many times as long as usual its server may hold the line and send nothing but keep-alives
    // (Error::silent). The router sets it per target.
    int patience = 1;
};

} // namespace lol::provider
