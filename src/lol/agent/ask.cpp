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
    return out + "Nothing more can be asked in this run: decide the rest yourself.";
}

} // namespace

std::string decision_line(const Decision& decision) {
    return std::format("{}{} {}{}",
                       decision.question,
                       decision.question.ends_with('?') ? "" : ":",
                       decision.answer,
                       decision.by_user ? "" : " (default)");
}

Asking::Asking(Asker& asker,
               bool may_ask,
               std::vector<Decision> earlier,
               std::function<bool()> work_begun,
               std::function<std::string(std::string_view)> scrub)
    : asker_(asker)
    , may_ask_(may_ask)
    , work_begun_(std::move(work_begun))
    , scrub_(std::move(scrub))
    , decisions_(std::move(earlier)) {
}

std::vector<Decision> Asking::decisions() const {
    const std::scoped_lock lock(mutex_);
    return decisions_;
}

boost::asio::awaitable<CallOutcome> Asking::answer(provider::ToolCall call) {
    auto questions = questions_of(call.args);
    if (!questions) {
        co_return reply(call, std::move(questions.error()), true, true);
    }
    bool screen = false;
    {
        const std::scoped_lock lock(mutex_);
        if (asked_ || work_begun_()) {
            // A compaction may have dropped the first answers: they come again.
            co_return reply(call,
                            std::format("not asked: {}. Decide it yourself and name the decision "
                                        "in the report.{}",
                                        asked_ ? "a run asks once" : "the work has begun",
                                        asked_ && !decisions_.empty()
                                            ? "\nAlready decided:\n" + told(decisions_)
                                            : std::string{}),
                            true,
                            false);
        }
        asked_ = true;
        if (!decisions_.empty()) {
            co_return reply(call, told(decisions_), false, false); // asked before it was stopped
        }
        screen = may_ask_;
    }
    std::vector<Decision> decided;
    if (screen) {
        decided = co_await asker_.ask(std::move(*questions));
    } else {
        for (auto& q : *questions) {
            decided.push_back({.question = std::move(q.text), .answer = q.options.front()});
        }
    }
    for (auto& d : decided) {
        d.question = scrub_(d.question);
        d.answer = scrub_(d.answer);
    }
    asker_.decided(decided);
    auto text = told(decided);
    const std::scoped_lock lock(mutex_);
    decisions_ = std::move(decided);
    co_return reply(call, std::move(text), false, false);
}

LocalTool Asking::tool() {
    LocalTool tool;
    tool.def.name = "ask";
    tool.def.description =
        "Ask the user, once per run, before the first change and only for a bigger goal: what the "
        "repo cannot answer and would change the result (money, an account or access it needs, a "
        "real product or taste choice). Never approval, never what you can decide or look up. "
        "After 60 s without an answer the first options are taken.";
    tool.def.schema = ask_schema();
    tool.run = [this](const provider::ToolCall& call, const CallContext& /*ctx*/) {
        return answer(call);
    };
    return tool;
}

} // namespace lol::agent
