#pragma once

// What a history of several models needs before Claude takes it. Internal to src/lol/provider.

#include "lol/provider/dialect_util.hpp"

#include <algorithm>
#include <deque>
#include <format>
#include <string>
#include <string_view>
#include <unordered_map>
#include <unordered_set>
#include <vector>

namespace lol::provider::detail {

// The ids of a conversation's calls as Claude takes them: `[a-zA-Z0-9_-]+`, no two the same, or a
// 400 for every request from then on ("String should match pattern", "`tool_use` ids must be
// unique"). OpenRouter passes that 400 on as it is. Those of other models are neither: Kimi says
// `functions.glob:0`, and some servers number the calls of each reply from `call_0`. One that will
// do goes out as it is. Any other is made of itself and the calls before it, so that each request
// repeats the one before it to the byte.
class CallIds {
public:
    struct Open {
        std::string_view id{};   // as the history has it
        std::string_view sent{}; // as it went out
        std::string_view tool{}; // its name in the history
    };

    // Of the next call. `own`: it goes back as it came, whatever it is.
    std::string_view call(const ToolCall& call, bool own) {
        std::string_view sent = call.id;
        if (!own && (!is_plain(sent) || used_.contains(sent))) {
            sent = made_.emplace_back(unused(sent));
        }
        used_.insert(sent);
        open_.push_back({.id = call.id, .sent = sent, .tool = call.name});
        return sent;
    }

    // What a result answers: the first call of its id that has none yet, in the turn before it. No
    // such call: its own id, and no tool.
    Open result(std::string_view id) {
        const auto call = std::ranges::find(open_, id, &Open::id);
        if (call == open_.end()) {
            return {.id = id, .sent = id};
        }
        const auto answered = *call;
        open_.erase(call);
        return answered;
    }

    // The model answers: what it called before that is over.
    void next_turn() { open_.clear(); }

private:
    std::string unused(std::string_view id) {
        const auto plain = id.empty() ? std::string{"call"} : made_plain(id);
        auto out = plain;
        while (used_.contains(out)) {
            out = std::format("{}_{}", plain, ++times_.try_emplace(plain, 1).first->second);
        }
        return out;
    }

    std::unordered_set<std::string_view> used_{};
    std::deque<std::string> made_{};               // what used_ and open_ see of ids that changed
    std::unordered_map<std::string, int> times_{}; // how often one was made unique
    std::vector<Open> open_{};
};

} // namespace lol::provider::detail
