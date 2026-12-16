#pragma once

#include "anthropic_sse.hpp"
#include "fake_provider.hpp"

#include <memory>
#include <mutex>
#include <string>
#include <vector>

namespace lol::e2e {

// A recorded model behind FakeProvider. Requests are routed by what lol's own prompts put in
// them, so the script does not depend on how many calls lol makes or in which order:
// - GET …/models                           → the model ids
// - the judge prompt (prompts/judge.md)    → the next verdict
// - compact / pulse prompts                → a short canned summary
// - a subagent (prompts/subagent.md) whose task carries an agent marker → that agent's turns
// - anything else is the main agent: turn N answers the request whose history already holds
//   N assistant messages, so a retried request gets the same answer.
// A request the script has no answer for gets a 500 naming why, and is listed by misses().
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

    // Shares the script's state; safe to hand to FakeProvider::start.
    [[nodiscard]] Responder responder() const;

    [[nodiscard]] std::vector<std::string> misses() const;
    // The misses, one per line, for a failing test's INFO.
    [[nodiscard]] std::string misses_text() const;
    [[nodiscard]] int judge_calls() const;

    [[nodiscard]] static std::string met();
    [[nodiscard]] static std::string not_met(std::string_view gap);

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
        mutable std::mutex mutex;
        int judge_calls = 0;
        std::vector<std::string> misses;
    };

    static HttpResponse answer(State& state, const HttpRequest& request);

    std::shared_ptr<State> state_;
};

// Number of assistant messages in a request body: the main agent's turn index.
[[nodiscard]] std::size_t assistant_turns(std::string_view body);

} // namespace lol::e2e
