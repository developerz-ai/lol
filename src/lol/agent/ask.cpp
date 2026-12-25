#include "lol/agent/ask.hpp"

#include <boost/json.hpp>

#include <algorithm>
#include <expected>
#include <format>
#include <utility>

namespace lol::agent {

namespace json = boost::json;

namespace {

constexpr std::size_t kMaxQuestions = 4;
constexpr std::size_t kMinOptions = 2;
constexpr std::size_t kMaxOptions = 4;

bool blank(std::string_view text) {
    return text.find_first_not_of(" \t\r\n") == std::string_view::npos;
}

json::object ask_schema() {
    return json::object{
        {"type", "object"},
        {"properties",
         json::object{
             {"questions",
              json::object{
                  {"type", "array"},
                  {"minItems", 1},
                  {"maxItems", kMaxQuestions},
                  {"items",
                   json::object{
                       {"type", "object"},
                       {"properties",
                        json::object{{"q", json::object{{"type", "string"}}},
                                     {"options",
                                      json::object{{"type", "array"},
                                                   {"minItems", kMinOptions},
                                                   {"maxItems", kMaxOptions},
                                                   {"items", json::object{{"type", "string"}}},
                                                   {"description", "short; recommended first"}}},
                                     {"why",
                                      json::object{{"type", "string"},
                                                   {"description", "what it changes"}}}}},
                       {"required", json::array{"q", "options"}}}}}}}},
        {"required", json::array{"questions"}}};
}

std::expected<Question, std::string> question_of(const json::value& v) {
    const auto* o = v.if_object();
    const auto* q = o == nullptr ? nullptr : o->if_contains("q");
    const auto* options = o == nullptr ? nullptr : o->if_contains("options");
    if (q == nullptr || !q->is_string() || blank(q->get_string()) || options == nullptr ||
        !options->is_array()) {
        return std::unexpected(std::string{"each question needs \"q\" and \"options\""});
    }
    Question out{.text = std::string{q->get_string()}, .options = {}, .why = {}};
    for (const auto& option : options->get_array()) {
        if (!option.is_string() || blank(option.get_string()) ||
            std::ranges::contains(out.options, std::string_view{option.get_string()})) {
            return std::unexpected(std::string{"options are different, non-empty strings"});
        }
        out.options.emplace_back(option.get_string());
    }
    if (out.options.size() < kMinOptions || out.options.size() > kMaxOptions) {
        return std::unexpected(std::string{"each question has 2 to 4 options"});
    }
    if (const auto* why = o->if_contains("why"); why != nullptr && why->is_string()) {
        out.why = why->get_string();
    }
    return out;
}

std::expected<std::vector<Question>, std::string> questions_of(const json::object& args) {
    const auto* list = args.if_contains("questions");
    if (list == nullptr || !list->is_array() || list->get_array().empty() ||
        list->get_array().size() > kMaxQuestions) {
        return std::unexpected(std::string{"ask needs \"questions\", 1 to 4 of them"});
    }
    std::vector<Question> out;
    for (const auto& v : list->get_array()) {
        auto question = question_of(v);
        if (!question) {
            return std::unexpected("ask: " + question.error());
        }
        out.push_back(std::move(*question));
    }
    return out;
}

CallOutcome reply(const provider::ToolCall& call, std::string text, bool error, bool malformed) {
    return CallOutcome{
        .result =
            provider::ToolResult{.call_id = call.id, .content = std::move(text), .is_error = error},
        .malformed = malformed};
}

std::string told(const std::vector<Decision>& decisions) {
    std::string out;
    for (std::size_t i = 0; i < decisions.size(); ++i) {
        const auto& d = decisions[i];
        out += std::format("{}. {}: {} ({})\n",
                           i + 1,
                           d.question,
                           d.answer,
                           d.by_user ? "chosen by the user" : "default, no answer");
    }
    return out;
}

} // namespace

std::string questions_text(const std::vector<Question>& questions) {
    std::string out;
    for (std::size_t i = 0; i < questions.size(); ++i) {
        const auto& q = questions[i];
        out += std::format("{}. {}\n   options: ", i + 1, q.text);
        for (std::size_t k = 0; k < q.options.size(); ++k) {
            const bool mark =
                k == 0 && !q.options[k].contains("ecommended"); // it may say so itself
            out += std::format(
                "{}{}{}", k == 0 ? "" : " · ", q.options[k], mark ? " (recommended)" : "");
        }
        out += '\n';
        if (!q.why.empty()) {
            out += std::format("   why: {}\n", q.why);
        }
    }
    return out;
}

std::string decision_line(const Decision& decision) {
    return std::format("{}{} {}{}",
                       decision.question,
                       decision.question.ends_with('?') ? "" : ":",
                       decision.answer,
                       decision.by_user ? "" : " (default)");
}

Asking::Asking(Asker* asker,
               AskMode mode,
               std::vector<Decision> earlier,
               std::function<bool()> work_begun,
               std::function<std::string(std::string_view)> scrub,
               std::function<void(std::string_view)> heard)
    : asker_(asker)
    , mode_(mode)
    , work_begun_(std::move(work_begun))
    , scrub_(std::move(scrub))
    , heard_(std::move(heard))
    , decisions_(std::move(earlier)) {
    tell(decisions_);
}

void Asking::tell(const std::vector<Decision>& decisions) const {
    for (const auto& d : decisions) {
        if (heard_ && d.by_user) {
            heard_(d.answer);
        }
    }
}

std::vector<Decision> Asking::decisions() const {
    const std::scoped_lock lock(mutex_);
    return decisions_;
}

std::vector<Question> Asking::pending() const {
    const std::scoped_lock lock(mutex_);
    return pending_;
}

boost::asio::awaitable<CallOutcome> Asking::answer(provider::ToolCall call) {
    auto questions = questions_of(call.args);
    if (!questions) {
        co_return reply(call, std::move(questions.error()), true, true);
    }
    if (mode_ == AskMode::stop || asker_ == nullptr) {
        // Nobody to answer: a guess would pass for a decision, so the run stops for the answers.
        const std::scoped_lock lock(mutex_);
        for (auto& q : *questions) {
            q.text = scrub_(q.text);
            q.why = q.why.empty() ? q.why : scrub_(q.why);
            for (auto& option : q.options) {
                option = scrub_(option);
            }
            pending_.push_back(std::move(q));
        }
        auto outcome = reply(call,
                             "asked: nobody is at the keyboard, so the run stops after this step "
                             "with these questions. The user's answers come as the next message.",
                             false,
                             false);
        outcome.ends_run = true;
        co_return outcome;
    }
    if (mode_ == AskMode::screen && work_begun_()) {
        const std::scoped_lock lock(mutex_);
        // A compaction may have dropped the earlier answers: they come again.
        co_return reply(call,
                        std::format("not asked: the work has begun, and questions come only before "
                                    "the first change. Decide it yourself and say why in the "
                                    "report.{}",
                                    decisions_.empty() ? std::string{}
                                                       : "\nAlready decided:\n" + told(decisions_)),
                        true,
                        false);
    }
    auto decided = co_await asker_->ask(std::move(*questions), mode_ == AskMode::any_time);
    for (auto& d : decided) {
        d.question = scrub_(d.question);
        d.answer = scrub_(d.answer);
    }
    asker_->decided(decided);
    tell(decided);
    auto text = told(decided);
    if (mode_ == AskMode::screen) {
        text += "Another round only if an answer raises a new question, before your first change; "
                "after it, decide yourself.";
    }
    const std::scoped_lock lock(mutex_);
    decisions_.insert(decisions_.end(), decided.begin(), decided.end());
    co_return reply(call, std::move(text), false, false);
}

LocalTool Asking::tool() {
    LocalTool tool;
    tool.def.name = "ask";
    tool.def.description =
        "Ask the user. In a message: at any time, when the answer would change the work. In a run: "
        "only before your first change (the first options are taken after 60 s), and only what you "
        "cannot do without them (a key, an account, where to deploy), cannot undo (money, data) or "
        "cannot recommend (pure taste); never scope, design or approval. With nobody there (-p) "
        "the run stops for the answers.";
    tool.def.schema = ask_schema();
    tool.run = [this](const provider::ToolCall& call, const CallContext& /*ctx*/) {
        return answer(call);
    };
    return tool;
}

} // namespace lol::agent
