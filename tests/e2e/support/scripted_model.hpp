#pragma once

#include "anthropic_sse.hpp"
#include "fake_provider.hpp"

#include <chrono>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <mutex>
#include <optional>
#include <set>
#include <string>
#include <vector>

namespace lol::e2e {

// A recorded model behind FakeProvider. Requests are routed by what lol's own prompts put in
// them, so the script does not depend on how many calls lol makes or in which order:
// - GET …/models                           → the model ids
// - the judge prompt (prompts/judge.md)    → the next verdict
// - compact / pulse prompts                → a short canned summary
// - a subagent (prompts/subagent.md, advisor.md) whose task carries a marker → that agent's turns
// - anything else is the main agent: turn N answers the request whose history already holds
//   N assistant messages, so a retried request gets the same answer.
// A request the script has no answer for gets a 501 naming why, and is listed by misses().
class ScriptedModel {
public:
    using Turn = std::vector<Block>;

    explicit ScriptedModel(std::string model_id);

    // The script may still change while the provider runs, between two runs of lol.
    // Another id GET …/models lists after the first; the same script answers for it.
    ScriptedModel& also_lists(std::string model_id);
    ScriptedModel& main(std::vector<Turn> turns);
    ScriptedModel& agent(std::string marker, std::vector<Turn> turns);
    // Raw judge JSON answers, in order; the last one repeats.
    ScriptedModel& judge(std::vector<std::string> verdicts);

    // What a progress pulse is answered with (the four lines of prompts/pulse.md).
    ScriptedModel& pulse(std::string reply);
    // USD per million tokens, in and out alike, that GET …/models lists for every model; without
    // it the price is unknown.
    ScriptedModel& priced(double usd_per_million);
    // The context window GET …/models lists for every model; without it lol uses its default.
    ScriptedModel& context(std::int64_t tokens);
    // GET …/models says every model reasons (supported_parameters), as models.dev does.
    ScriptedModel& reasons();
    // Every reply says it read the request's bytes / 4 tokens, as a provider counts, instead of
    // a fixed 120: what lol sent decides when it compacts.
    ScriptedModel& counts_input();
    // Every reply also read this many cached tokens; priced() lists no price for those.
    ScriptedModel& cached(int tokens);
    // Main's first request with `turn` assistant turns is refused (a 400 that says `why`); the
    // next one gets that turn's reply.
    ScriptedModel& refuses_once(std::size_t turn, std::string why);
    // The pause between the pieces of a compaction's summary.
    ScriptedModel& compact_gap(std::chrono::milliseconds gap);

    // Shares the script's state; safe to hand to FakeProvider::start.
    [[nodiscard]] Responder responder() const;

    [[nodiscard]] std::vector<std::string> misses() const;
    // The misses, one per line, for a failing test's INFO.
    [[nodiscard]] std::string misses_text() const;
    [[nodiscard]] int judge_calls() const;
    // How many of main's scripted turns a request was answered with: a run that stopped early
    // served fewer than main() holds.
    [[nodiscard]] std::size_t main_served() const;

    [[nodiscard]] static std::string met();
    [[nodiscard]] static std::string not_met(std::string_view gap);
    // Not met, and what is missing comes from something that still runs.
    [[nodiscard]] static std::string wait(std::string_view gap);

private:
    struct Agent {
        std::string marker;
        std::vector<Turn> turns;
    };

    struct State {
        std::string model_id;
        std::vector<std::string> listed;
        std::vector<Turn> main;
        std::vector<Agent> agents;
        std::vector<std::string> verdicts;
        std::string pulse = "done nothing yet\nnow e2e run\nnext the rest\nETA ~30 min (±5)";
        std::optional<double> usd_per_million;
        std::optional<std::int64_t> context;
        int cached_tokens = 0;
        bool counts_input = false;
        bool reasons = false;
        std::size_t refused_turn = 0;
        std::string refusal; // empty: none, or said already
        std::chrono::milliseconds compact_gap{2};
        mutable std::mutex mutex;
        int judge_calls = 0;
        std::set<std::size_t> main_served;
        std::vector<std::string> misses;
    };

    static HttpResponse answer(State& state, const HttpRequest& request);

    std::shared_ptr<State> state_;
};

// Number of assistant messages in a request body: the main agent's turn index.
[[nodiscard]] std::size_t assistant_turns(std::string_view body);

} // namespace lol::e2e
