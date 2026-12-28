#include "lol/app/link_events.hpp"

#include "lol/simd/utf8.hpp"
#include "lol/version.hpp"

#include <unistd.h>

#include <boost/json/array.hpp>
#include <boost/json/object.hpp>
#include <boost/json/serialize.hpp>
#include <boost/json/value.hpp>

#include <format>
#include <iterator>
#include <ranges>

namespace lol::app {

namespace json = boost::json;

namespace {

constexpr int kVersionOfFormat = 1;
constexpr std::size_t kSayMax = 16UZ * 1024; // of a line the user entered: it can hold a pasted log
constexpr std::size_t kGoalMax = 2UZ * 1024; // written anew every second

std::string_view name_of(RunState state) {
    switch (state) {
    case RunState::idle:
        return "idle";
    case RunState::working:
        return "working";
    case RunState::asking:
        return "asking";
    case RunState::paused:
        return "paused";
    case RunState::parked:
        return "parked";
    case RunState::done:
        return "done";
    case RunState::blocked:
        return "blocked";
    case RunState::stopped:
        break;
    }
    return "stopped";
}

std::string_view name_of(tools::TodoStatus status) {
    switch (status) {
    case tools::TodoStatus::pending:
        return "pending";
    case tools::TodoStatus::in_progress:
        return "in_progress";
    case tools::TodoStatus::done:
        return "done";
    case tools::TodoStatus::dropped:
        break;
    }
    return "dropped";
}

template <class Unit>
std::int64_t unix_time(std::chrono::system_clock::time_point at) {
    return std::chrono::duration_cast<Unit>(at.time_since_epoch()).count();
}

template <class T>
json::value or_null(const std::optional<T>& v) {
    return v ? json::value(*v) : json::value(nullptr);
}

} // namespace

std::string shortened(std::string_view text, std::size_t max) {
    if (text.size() <= max) {
        return std::string{text};
    }
    return std::format("{}… ({} bytes)", text.substr(0, simd::utf8_floor(text, max)), text.size());
}

void LinkEvents::hello(std::string_view cwd) {
    emit({{"t", "hello"}, {"v", kVersionOfFormat}, {"lol", kVersion}, {"cwd", clean(cwd)}});
}

// Every text is cut after its keys are gone: half a key is none the scrubber knows.
void LinkEvents::say(std::string_view text) {
    emit({{"t", "say"}, {"text", shortened(clean(text), kSayMax)}});
}

void LinkEvents::state(RunState state, std::string_view reason) {
    json::object event{{"t", "state"}, {"state", name_of(state)}};
    if (!reason.empty()) {
        event["reason"] = clean(reason);
    }
    emit(std::move(event));
}

void LinkEvents::todo(const std::vector<tools::TodoItem>& items) {
    json::array list;
    for (const auto& item : items) {
        json::object one{{"text", clean(item.text)}, {"state", name_of(item.status)}};
        if (!item.pr.empty()) {
            one["pr"] = clean(item.pr);
        }
        list.push_back(std::move(one));
    }
    emit({{"t", "todo"}, {"items", std::move(list)}});
}

void LinkEvents::prs(const std::vector<ui::PrOutcome>& prs) {
    emit({{"t", "prs"}, {"prs", prs_of(prs)}});
}

void LinkEvents::put(json::object& to, const LinkNow::Ask& ask) const {
    to["questions"] = questions_of(ask.questions);
    to["until"] = or_null(ask.until.transform(unix_time<std::chrono::milliseconds>));
    if (!ask.go_on.empty()) {
        to["continue"] = clean(ask.go_on);
    }
}

void LinkEvents::asks(const LinkNow::Ask& ask) {
    json::object event{{"t", "ask"}};
    put(event, ask);
    emit(std::move(event));
}

void LinkEvents::answered(const std::vector<agent::Decision>& decisions) {
    json::array list;
    for (const auto& d : decisions) {
        list.push_back(json::object{
            {"q", clean(d.question)}, {"answer", clean(d.answer)}, {"by_user", d.by_user}});
    }
    emit({{"t", "answered"}, {"answers", std::move(list)}});
}

void LinkEvents::ended(RunState state, std::string_view report, const ui::Report* measured) {
    json::object event{{"t", "done"}, {"state", name_of(state)}, {"report", clean(report)}};
    if (measured != nullptr) {
        event["measured"] = measured_of(*measured);
    }
    emit(std::move(event));
}

void LinkEvents::bye() {
    emit({{"t", "bye"}});
}

std::string LinkEvents::state_file(const LinkNow& now,
                                   std::string_view session,
                                   std::chrono::system_clock::time_point changed_at,
                                   std::chrono::seconds elapsed) const {
    using std::chrono::seconds;
    const auto& n = now.numbers;
    json::object file{{"v", kVersionOfFormat},
                      {"lol", kVersion},
                      {"pid", ::getpid()},
                      {"session", session},
                      {"cwd", clean(now.cwd)},
                      {"model", clean(now.model)},
                      {"state", name_of(now.state)}};
    if (!now.reason.empty()) {
        file["reason"] = clean(now.reason);
    }
    if (!now.goal.empty()) {
        file["goal"] = shortened(clean(now.goal), kGoalMax);
    }
    if (now.started_at) {
        file["started_at"] = unix_time<seconds>(*now.started_at);
    }
    file["changed_at"] = unix_time<seconds>(changed_at);
    file["elapsed_s"] = elapsed.count();
    file["eta_s"] = or_null(n.eta_s);
    file["eta_range_s"] = or_null(n.eta_range_s);
    file["progress"] = json::array{n.done_items, n.total_items};
    file["prs"] = prs_of(now.prs);
    file["tokens"] = n.tokens;
    file["cost_usd"] = or_null(n.cost_usd);
    if (n.cost_estimated) {
        file["cost_estimated"] = true;
    }
    if (now.ask) {
        put(file["ask"].emplace_object(), *now.ask);
    }
    return simd::valid_utf8(json::serialize(file)) + "\n";
}

} // namespace lol::app
