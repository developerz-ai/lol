#include "scripted_model.hpp"

#include <format>
#include <utility>

namespace lol::e2e {

namespace {

constexpr std::string_view kJudgeMarker = "You are the judge of an autonomous engineering run";
constexpr std::string_view kSubagentMarker = "agent on a team run by a coordinator";
constexpr std::string_view kAdvisorMarker = "You advise a coordinating engineer";
constexpr std::string_view kCompactMarker = "Summarise this session so an agent";
constexpr std::string_view kPulseMarker = "Write a progress pulse";

HttpResponse
sse(const std::vector<Block>& blocks, std::string_view model, std::string_view request_body = {}) {
    return HttpResponse{.status = 200,
                        .content_type = "text/event-stream",
                        .body = anthropic_sse(blocks, model, request_body),
                        .event_gap = std::chrono::milliseconds{2}};
}

HttpResponse miss(std::vector<std::string>& misses, std::string why) {
    misses.push_back(why);
    return HttpResponse{.status = 501, // waiting does not cure it: lol ends the call at once
                        .content_type = "application/json",
                        .body = std::format(R"({{"type":"error","error":{{"type":"api_error",)"
                                            R"("message":{}}}}})",
                                            json_quote("e2e script: " + why)),
                        .event_gap = {}};
}

std::size_t count(std::string_view haystack, std::string_view needle) {
    std::size_t n = 0;
    for (auto at = haystack.find(needle); at != std::string_view::npos;
         at = haystack.find(needle, at + needle.size())) {
        ++n;
    }
    return n;
}

} // namespace

std::size_t assistant_turns(std::string_view body) {
    // lol serialises JSON compactly (Boost.JSON), so the key/value pair has no spaces.
    return count(body, R"("role":"assistant")");
}

ScriptedModel::ScriptedModel(std::string model_id) : state_(std::make_shared<State>()) {
    state_->listed.push_back(model_id);
    state_->model_id = std::move(model_id);
}

ScriptedModel& ScriptedModel::also_lists(std::string model_id) {
    const std::scoped_lock lock(state_->mutex);
    state_->listed.push_back(std::move(model_id));
    return *this;
}

ScriptedModel& ScriptedModel::main(std::vector<Turn> turns) {
    const std::scoped_lock lock(state_->mutex);
    state_->main = std::move(turns);
    return *this;
}

ScriptedModel& ScriptedModel::agent(std::string marker, std::vector<Turn> turns) {
    const std::scoped_lock lock(state_->mutex);
    state_->agents.push_back(Agent{.marker = std::move(marker), .turns = std::move(turns)});
    return *this;
}

ScriptedModel& ScriptedModel::judge(std::vector<std::string> verdicts) {
    const std::scoped_lock lock(state_->mutex);
    state_->verdicts = std::move(verdicts);
    return *this;
}

ScriptedModel& ScriptedModel::pulse(std::string reply) {
    const std::scoped_lock lock(state_->mutex);
    state_->pulse = std::move(reply);
    return *this;
}

ScriptedModel& ScriptedModel::priced(double usd_per_million) {
    const std::scoped_lock lock(state_->mutex);
    state_->usd_per_million = usd_per_million;
    return *this;
}

ScriptedModel& ScriptedModel::context(std::int64_t tokens) {
    const std::scoped_lock lock(state_->mutex);
    state_->context = tokens;
    return *this;
}

ScriptedModel& ScriptedModel::reasons() {
    const std::scoped_lock lock(state_->mutex);
    state_->reasons = true;
    return *this;
}

ScriptedModel& ScriptedModel::counts_input() {
    const std::scoped_lock lock(state_->mutex);
    state_->counts_input = true;
    return *this;
}

ScriptedModel& ScriptedModel::cached(int tokens) {
    const std::scoped_lock lock(state_->mutex);
    state_->cached_tokens = tokens;
    return *this;
}

ScriptedModel& ScriptedModel::refuses_once(std::size_t turn, std::string why) {
    const std::scoped_lock lock(state_->mutex);
    state_->refused_turn = turn;
    state_->refusal = std::move(why);
    return *this;
}

ScriptedModel& ScriptedModel::compact_gap(std::chrono::milliseconds gap) {
    const std::scoped_lock lock(state_->mutex);
    state_->compact_gap = gap;
    return *this;
}

Responder ScriptedModel::responder() const {
    return [state = state_](const HttpRequest& request) {
        auto reply = answer(*state, request);
        constexpr std::string_view kFixed = R"("input_tokens":120,)";
        if (const auto at = reply.body.find(kFixed);
            state->counts_input && at != std::string::npos) {
            reply.body.replace(
                at, kFixed.size(), std::format(R"("input_tokens":{},)", request.body.size() / 4));
        }
        constexpr std::string_view kUsage = R"("usage":{"input_tokens")";
        if (const auto at = reply.body.find(kUsage);
            state->cached_tokens > 0 && at != std::string::npos) {
            reply.body.insert(
                at + kUsage.find('{') + 1,
                std::format(R"("cache_read_input_tokens":{},)", state->cached_tokens));
        }
        return reply;
    };
}

std::string ScriptedModel::misses_text() const {
    std::string out;
    for (const auto& m : misses()) {
        out += m + "\n";
    }
    return out;
}

std::vector<std::string> ScriptedModel::misses() const {
    const std::scoped_lock lock(state_->mutex);
    return state_->misses;
}

std::size_t ScriptedModel::main_served() const {
    const std::scoped_lock lock(state_->mutex);
    return state_->main_served.size();
}

int ScriptedModel::judge_calls() const {
    const std::scoped_lock lock(state_->mutex);
    return state_->judge_calls;
}

std::string ScriptedModel::met() {
    return R"({"verdict":"met","gaps":[],"progress":true})";
}

std::string ScriptedModel::not_met(std::string_view gap) {
    return std::format(R"({{"verdict":"not_met","gaps":[{}],"progress":true}})", json_quote(gap));
}

std::string ScriptedModel::wait(std::string_view gap) {
    return std::format(R"({{"verdict":"not_met","gaps":[{}],"progress":true,"wait":true}})",
                       json_quote(gap));
}

HttpResponse ScriptedModel::answer(State& state, const HttpRequest& request) {
    const std::scoped_lock lock(state.mutex);
    const std::string_view body = request.body;
    if (request.method == "GET" && request.target.contains("/models")) {
        return HttpResponse{
            .status = 200,
            .content_type = "application/json",
            .body = models_json(state.listed, state.usd_per_million, state.context, state.reasons),
            .event_gap = {}};
    }
    if (request.method != "POST" || !request.target.contains("/messages")) {
        return miss(state.misses, std::format("unscripted {} {}", request.method, request.target));
    }
    if (body.find(kJudgeMarker) != std::string_view::npos) {
        if (state.verdicts.empty()) {
            return miss(state.misses, "judge called but no verdict scripted");
        }
        const auto i =
            std::min(static_cast<std::size_t>(state.judge_calls), state.verdicts.size() - 1);
        ++state.judge_calls;
        return sse({Say{state.verdicts[i]}}, state.model_id);
    }
    if (body.find(kPulseMarker) != std::string_view::npos) {
        return sse({Say{state.pulse}}, state.model_id);
    }
    if (body.find(kCompactMarker) != std::string_view::npos) {
        auto reply = sse({Say{"## Goal\ne2e run\n## Next step\ncontinue"}}, state.model_id);
        reply.event_gap = std::exchange(state.compact_gap, std::chrono::milliseconds{2});
        return reply;
    }
    const auto turn = assistant_turns(body);
    if (body.contains(kSubagentMarker) || body.contains(kAdvisorMarker)) {
        for (const auto& agent : state.agents) {
            if (body.find(agent.marker) == std::string_view::npos) {
                continue;
            }
            if (turn >= agent.turns.size()) {
                return miss(state.misses,
                            std::format("agent {} turn {} unscripted", agent.marker, turn));
            }
            return sse(agent.turns[turn], state.model_id, body);
        }
        return miss(state.misses, "subagent with no scripted marker");
    }
    if (!state.refusal.empty() && state.refused_turn == turn) {
        const auto why = std::exchange(state.refusal, {});
        return HttpResponse{.status = 400,
                            .content_type = "application/json",
                            .body = std::format(R"({{"type":"error","error":{{"type":)"
                                                R"("invalid_request_error","message":{}}}}})",
                                                json_quote(why)),
                            .event_gap = {}};
    }
    if (turn >= state.main.size()) {
        // The tail of the request says which turn lol sent that the script did not expect.
        const auto tail = body.substr(body.size() > 700 ? body.size() - 700 : 0);
        return miss(state.misses,
                    std::format("main turn {} unscripted; request ends: {}", turn, tail));
    }
    state.main_served.insert(turn);
    return sse(state.main[turn], state.model_id, body);
}

} // namespace lol::e2e
