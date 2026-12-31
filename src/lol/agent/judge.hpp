#pragma once

#include "lol/agent/evidence.hpp"
#include "lol/agent/ports.hpp"
#include "lol/agent/verdict.hpp"

#include <boost/asio/awaitable.hpp>

#include <cstdint>
#include <expected>
#include <functional>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

// "Is the goal met?" after every end_turn of a judged run (docs/idea/03 § Never stops early,
// contracts § 4): the question, and the ladder that a run climbs without progress. What the judge
// is shown is in evidence.hpp, what its answer means in verdict.hpp.
namespace lol::agent {

// What one verdict may take at first, thinking included. A reply that is cut costs the whole
// question once more; room that is not used costs nothing. evals/judge.py has the same limit.
inline constexpr std::int64_t kJudgeReply = 16384;

class Judge {
public:
    // `prompt` = prompts/judge.md; `model` = the judge role's model.
    // `redact`: what the goal, its items and the evidence go through: any of them may hold a key,
    // and the judge may be another provider than the one that saw it.
    using Redact = std::function<std::string(std::string_view)>;

    Judge(Model& provider, std::string model, std::string prompt, Redact redact = {})
        : Judge(
              provider,
              [m = std::move(model)] { return std::vector<std::string>{m}; },
              std::move(prompt),
              std::move(redact)) {}

    // `models` is asked before each verdict: who judges depends on who did the work. The first
    // judges; the rest stand in, in order, when it fails (stream_through).
    Judge(Model& provider,
          std::function<std::vector<std::string>()> model,
          std::string prompt,
          Redact redact = {})
        : provider_(provider)
        , model_(std::move(model))
        , prompt_(std::move(prompt))
        , redact_(std::move(redact)) {}

    // `on_switch`: told when another model of the list stands in (failover_notice).
    [[nodiscard]] boost::asio::awaitable<std::expected<Verdict, Failure>>
    judge(std::string_view goal,
          const std::vector<std::string>& done_when,
          const Evidence& evidence,
          OnSwitch on_switch = {});

    // One question of its own, answered in text.
    [[nodiscard]] boost::asio::awaitable<std::expected<std::string, Failure>>
    ask(std::string question, OnSwitch on_switch = {});

    // How many replies in a row were cut at their limit. A model that reasons can spend all of it
    // before the first word: from the first cut on it is asked not to, with twice the room each
    // time, for the rest of the run. The same request again would only be paid twice.
    [[nodiscard]] int cuts() const { return cuts_; }

    // Who is asked first.
    [[nodiscard]] std::string model() const {
        const auto models = model_();
        return models.empty() ? std::string{} : models.front();
    }

    // The session's secret (Sessions::secret): the judge's requests carry it as agent `judge`.
    void set_session(std::string secret) { session_ = std::move(secret); }

private:
    // `ask_on`: the run ends without this answer, so a request its provider breaks on is asked on
    // (Request::ask_on).
    boost::asio::awaitable<std::expected<std::string, Failure>>
    answer(provider::Messages question, OnSwitch on_switch, bool ask_on);

    // An answer that held no verdict: asked the same again, its model is told why.
    struct Unread {
        std::string question;
        std::string answer;
        std::string why;
    };

    Model& provider_;
    std::function<std::vector<std::string>()> model_;
    std::string prompt_;
    Redact redact_;
    std::string session_;
    int cuts_ = 0;
    bool plain_ = false;              // no reasoning any more
    std::int64_t room_ = kJudgeReply; // of a reply
    std::optional<Unread> unread_;    // to the last question
};

// `Not done yet. Gaps:\n- …\nContinue.` (contracts § 4)
inline constexpr std::string_view kGapsHead = "Not done yet. Gaps:\n";
// The open gap of a run whose judge only a person can bring back, for the turn that goes on.
inline constexpr std::string_view kNoJudge =
    "No judge could be reached to weigh your last report: it stands, and only the proof is owed.";
[[nodiscard]] std::string gaps_turn(const std::vector<std::string>& gaps);

// What a run ends with when a verdict's gaps brought no new fact: asking again would cost a round
// and bring the same.
[[nodiscard]] std::string not_proven(const std::vector<std::string>& gaps);

// The escalation ladder: each judge round without progress climbs one rung; progress resets
// it; no progress after rung 4 ends the run with what was tried.
class Ladder {
public:
    static constexpr int kRungs = 4;

    struct Climb {
        std::string turn; // the next user turn: the gaps plus the rung's instruction
        int rung = 0;     // 0 = no escalation
        bool exhausted = false;
        std::string deferred; // set when exhausted: `Deferred: …`
    };

    // `progress` = the judge said so and the evidence fingerprint changed. `last_text`, the agent's
    // reply, without keys (Agent::scrubbed): the report has the start of it.
    [[nodiscard]] Climb next(const Verdict& verdict, bool progress, std::string_view last_text);

    [[nodiscard]] int rung() const { return rung_; }

    [[nodiscard]] static std::string_view rung_text(int rung);

private:
    struct Attempt {
        int rung = 0;
        std::vector<std::string> gaps;
        std::string outcome; // the agent's last words at that rung
    };

    int rung_ = 0;
    std::vector<Attempt> attempts_;
};

} // namespace lol::agent
