#include "lol/agent/judge.hpp"

#include "lol/agent/failover.hpp"
#include "lol/agent/files.hpp"
#include "lol/agent/history.hpp"
#include "lol/agent/loop.hpp"
#include "lol/prompt/render.hpp"

#include <algorithm>
#include <array>
#include <cstddef>
#include <format>
#include <iterator>
#include <utility>

namespace lol::agent {

namespace {

// docs/idea/03 § The escalation ladder, one instruction per rung.
constexpr std::array<std::string_view, Ladder::kRungs> kRungText = {
    "Escalation rung 1 of 4: the last round made no progress. Change approach: restate the "
    "problem, list your assumptions, test the weakest one first, then take a new route.",
    "Escalation rung 2 of 4: still no progress. Go deeper: build a minimal repro, bisect, read the "
    "dependency's source and issue tracker, web search the exact error, add instrumentation.",
    "Escalation rung 3 of 4: still no progress. Widen: run parallel explorers (task, role "
    "explore) on competing hypotheses, and give the stuck piece to the strongest model in the "
    "profile, of another family when one is served (task with model).",
    "Escalation rung 4 of 4: still no progress. Route around: pick another library or design that "
    "meets the same done-when, and build that instead.",
};

} // namespace

boost::asio::awaitable<std::expected<Verdict, Failure>>
Judge::judge(std::string_view goal,
             const std::vector<std::string>& done_when,
             const Evidence& evidence,
             OnSwitch on_switch) {
    const auto shown = [this](std::string_view text) {
        return redact_ ? redact_(text) : std::string(text);
    };
    std::string items; // numbered: `proved` names an item by its number
    for (std::size_t i = 0; i < done_when.size(); ++i) {
        items += std::format("{}. {}\n", i + 1, shown(done_when[i]));
    }
    if (items.empty()) {
        // contracts § 4 derives items with a separate call; folding it into this one saves the
        // round trip and judges the same thing.
        items = "(none recorded: derive the checkable items from the goal yourself and judge "
                "against them; name each missing one as a gap)";
    }
    const auto asked = shown(goal);
    const auto ev = shown(evidence.render(redact_));
    std::array vars{
        prompt::Var{"goal", asked}, prompt::Var{"done_when", items}, prompt::Var{"evidence", ev}};
    auto text = prompt::render(prompt_, vars);
    if (!text) {
        co_return std::unexpected(Failure{.message = "judge prompt: " + text.error().message});
    }
    provider::Messages question;
    question.push_back(user_message(*text));
    if (unread_ && unread_->question == *text) {
        // The same question alone brings the same mistake.
        provider::Message said;
        said.role = provider::Role::assistant;
        said.parts.emplace_back(provider::Text{.text = unread_->answer});
        question.push_back(std::move(said));
        question.push_back(user_message(std::format(
            "That could not be read: {}. Send the whole verdict again as one JSON object and "
            "nothing else, each quote and line break inside a string escaped.",
            unread_->why)));
    }
    auto reply = co_await answer(std::move(question), std::move(on_switch), true);
    if (!reply) {
        co_return std::unexpected(std::move(reply.error()));
    }
    unread_.reset();
    auto verdict = parse_verdict(*reply);
    if (!verdict) {
        if (!trim(*reply).empty()) {
            unread_ = Unread{
                .question = std::move(*text), .answer = std::move(*reply), .why = verdict.error()};
        }
        co_return std::unexpected(Failure{.message = std::move(verdict.error())});
    }
    co_return without_wishes(std::move(*verdict), goal, done_when, evidence);
}

boost::asio::awaitable<std::expected<std::string, Failure>> Judge::ask(std::string question,
                                                                       OnSwitch on_switch) {
    if (redact_) {
        question = redact_(question);
    }
    provider::Messages asked;
    asked.push_back(user_message(std::move(question)));
    co_return co_await answer(std::move(asked), std::move(on_switch), false);
}

boost::asio::awaitable<std::expected<std::string, Failure>>
Judge::answer(provider::Messages question, OnSwitch on_switch, bool ask_on) {
    provider::Request req;
    auto models = model_();
    req.model = models.empty() ? std::string{} : models.front();
    req.agent = "judge"; // its effort and its identity to the staff
    req.session_secret = session_;
    req.cache = false; // asked once: a cache written for it is never read
    req.messages = std::move(question);
    req.max_tokens = room_; // a reasoning model thinks in them first
    if (plain_) {
        req.reasoning = provider::Reasoning::off;
        req.reasoning_chosen = true;
    }
    provider::NullSink sink;
    auto reply = co_await stream_through(provider_, req, sink, models, nullptr, on_switch);
    if (ask_on && !reply && reply.error().only_this) {
        // The run ends without a verdict, over what may be a provider that is ill for a while. The
        // one that broke on it is asked, which need not be the first of the list.
        req.ask_on = true;
        req.broken_since = reply.error().broken_since;
        req.max_tokens = room_;
        models = {req.model};
        auto others = std::move(reply.error().no_help);
        reply =
            co_await stream_through(provider_, req, sink, std::move(models), nullptr, on_switch);
        if (!reply) { // who failed for good still did: a person may cure that (failure_of)
            auto& told = reply.error().no_help;
            std::erase_if(others, [&told](const provider::Error& other) {
                return std::ranges::any_of(told, [&other](const provider::Error& it) {
                    return it.provider == other.provider && it.model == other.model;
                });
            });
            std::ranges::move(others, std::back_inserter(told));
        }
    }
    if (!reply) {
        cuts_ = 0; // an outage: that one waits before it asks again
        co_return std::unexpected(failure_of(reply.error(), "judge call failed: "));
    }
    if (reply->stop == provider::StopReason::max_tokens) {
        ++cuts_;
        plain_ = true;
        room_ *= 2;
    } else {
        cuts_ = 0;
    }
    if (reply->stop == provider::StopReason::max_tokens ||
        reply->stop == provider::StopReason::error) {
        // A cut or failed reply is no verdict, whatever object it got as far as writing.
        co_return std::unexpected(Failure{
            .message = std::format("judge reply ended with {}", provider::to_string(reply->stop)),
            .cause = cause_of(reply->stop)});
    }
    co_return provider::text_of(*reply);
}

std::string gaps_turn(const std::vector<std::string>& gaps) {
    std::string out(kGapsHead);
    for (const auto& g : gaps) {
        out += std::format("- {}\n", g);
    }
    out += "Continue.";
    return out;
}

std::string not_proven(const std::vector<std::string>& gaps) {
    std::string out =
        "Not proven: the judge asked again, and since its last question nothing new came in, so "
        "the run ends here. Open:\n";
    for (const auto& g : gaps) {
        out += std::format("- {}\n", g);
    }
    out.pop_back();
    return out;
}

std::string_view Ladder::rung_text(int rung) {
    if (rung < 1 || rung > kRungs) {
        return {};
    }
    return kRungText[static_cast<std::size_t>(rung - 1)];
}

Ladder::Climb Ladder::next(const Verdict& verdict, bool progress, std::string_view last_text) {
    if (progress) {
        rung_ = 0;
        attempts_.clear();
        return Climb{gaps_turn(verdict.gaps), 0, false, {}};
    }
    attempts_.push_back(
        Attempt{rung_, verdict.gaps, std::string(first_line(trim(last_text), 400))});
    if (rung_ == kRungs) {
        std::string deferred = std::format(
            "Deferred: no progress after all {} escalation rungs. What was tried and what each "
            "proved:\n",
            kRungs);
        for (const auto& a : attempts_) {
            auto label =
                a.rung == 0 ? std::string("before escalation") : std::format("rung {}", a.rung);
            deferred += std::format("- {}: still open: {}. Agent reported: {}\n",
                                    label,
                                    join(a.gaps, "; "),
                                    a.outcome.empty() ? "(nothing)" : a.outcome);
        }
        deferred += std::format("Best hypothesis: {}",
                                attempts_.back().outcome.empty() ? "none stated"
                                                                 : attempts_.back().outcome);
        return Climb{{}, rung_, true, std::move(deferred)};
    }
    ++rung_;
    return Climb{
        gaps_turn(verdict.gaps) + "\n\n" + std::string(rung_text(rung_)), rung_, false, {}};
}

} // namespace lol::agent
