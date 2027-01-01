#include "lol/app/json_events.hpp"

#include "lol/app/run_board.hpp"
#include "lol/simd/utf8.hpp"
#include "lol/tools/heavy.hpp"
#include "lol/ui/pulse.hpp"
#include "lol/ui/report.hpp"
#include "lol/ui/status.hpp"

#include <boost/json/object.hpp>
#include <boost/json/serialize.hpp>
#include <boost/json/value.hpp>

#include <algorithm>
#include <format>
#include <utility>

namespace lol::app {

namespace json = boost::json;

namespace {

json::value number_or_null(const std::optional<double>& v) {
    return v ? json::value(*v) : json::value(nullptr);
}

json::value number_or_null(const std::optional<std::int64_t>& v) {
    return v ? json::value(*v) : json::value(nullptr);
}

// `done` as its fragments: `net merged (#12) · config green`.
std::vector<std::string> fragments(std::string_view text) {
    constexpr std::string_view kSeparator = " · ";
    std::vector<std::string> out;
    while (!text.empty()) {
        const auto at = std::min(text.find(kSeparator), text.size());
        if (at > 0) {
            out.emplace_back(text.substr(0, at));
        }
        text.remove_prefix(std::min(at + kSeparator.size(), text.size()));
    }
    return out;
}

std::int64_t seconds_of(std::chrono::seconds s) {
    return s.count();
}

} // namespace

JsonEvents::Status status_of(const ui::RunView& view) {
    return {.tokens = static_cast<std::int64_t>(view.tokens),
            .tokens_subs = static_cast<std::int64_t>(view.tokens_subs),
            .cost_usd = view.cost.usd,
            .cost_estimated = view.cost.estimated,
            .eta_s = view.eta.transform(seconds_of),
            .eta_range_s = view.eta_range.transform(seconds_of),
            .prs_merged = view.prs_merged,
            .prs_opened = view.prs_opened,
            .done_items = view.done,
            .total_items = view.total};
}

JsonEvents::Pulse pulse_of(const ui::Pulse& pulse, const ui::PulseSnapshot& state) {
    JsonEvents::Pulse e;
    e.done = fragments(pulse.done);
    e.now = fragments(pulse.now);
    e.next = fragments(pulse.next);
    e.eta_s = pulse.eta.transform(seconds_of);
    e.eta_range_s = pulse.range.transform(seconds_of);
    e.prs_merged = static_cast<int>(std::ranges::count(state.prs, "merged", &ui::PrState::state));
    e.prs_open = open_prs(state.prs);
    return e;
}

JsonEvents::JsonEvents(Write write, Scrub scrub, bool stamped)
    : write_(std::move(write)), scrub_(std::move(scrub)), stamped_(stamped) {
}

std::string JsonEvents::clean(std::string_view s) const {
    return simd::valid_utf8(scrub_(s));
}

void JsonEvents::emit(json::object&& event) {
    if (stamped_) {
        event["at"] = std::chrono::duration_cast<std::chrono::milliseconds>(
                          std::chrono::system_clock::now().time_since_epoch())
                          .count();
    }
    // A model or a command can send any bytes, and a line that is not UTF-8 is not JSON.
    auto line = simd::valid_utf8(json::serialize(event));
    line += '\n';
    if (!write_(line)) {
        failed_ = true;
    }
}

void JsonEvents::session(std::string_view id, const Staff& staff) {
    json::array workers;
    for (const auto& w : staff.worker) {
        workers.emplace_back(clean(w));
    }
    emit({{"t", "session"},
          {"id", clean(id)},
          {"models",
           {{"main", clean(staff.main)},
            {"worker", std::move(workers)},
            {"explore", clean(staff.explore)},
            {"judge", clean(staff.judge)},
            {"plan", clean(staff.plan)}}}});
}

void JsonEvents::text(std::string_view agent, std::string_view delta) {
    emit({{"t", "text"}, {"agent", clean(agent)}, {"delta", clean(delta)}});
}

void JsonEvents::tool(std::string_view agent,
                      std::string_view id,
                      std::string_view name,
                      const json::value& args) {
    emit({{"t", "tool"},
          {"agent", clean(agent)},
          {"id", clean(id)},
          {"name", clean(name)},
          {"args", scrub_json(args, [this](std::string_view s) { return clean(s); })}});
}

void JsonEvents::tool_result(std::string_view agent,
                             std::string_view id,
                             bool ok,
                             std::string_view summary) {
    emit({{"t", "tool_result"},
          {"agent", clean(agent)},
          {"id", clean(id)},
          {"ok", ok},
          {"summary", clean(summary)}});
}

void JsonEvents::agent(std::string_view id,
                       std::string_view role,
                       bool done,
                       const std::vector<std::string>& files,
                       std::string_view model) {
    json::array list;
    for (const auto& f : files) {
        list.emplace_back(clean(f));
    }
    emit({{"t", "agent"},
          {"id", clean(id)},
          {"role", clean(role)},
          {"state", done ? "done" : "start"},
          {"files", std::move(list)},
          {"model", clean(model)}});
}

void JsonEvents::usage(const Usage& u) {
    json::object event{{"t", "usage"},
                       {"agent", clean(u.agent)},
                       {"model", clean(u.model)},
                       {"in", u.in},
                       {"out", u.out},
                       {"cache_read", u.cache_read},
                       {"cache_write", u.cache_write},
                       {"cost_usd", number_or_null(u.cost_usd)}};
    if (u.cost_estimated) {
        event["cost_estimated"] = true;
    }
    emit(std::move(event));
}

void JsonEvents::status(const Status& s) {
    json::object event{{"t", "status"},
                       {"tokens", s.tokens},
                       {"tokens_subs", s.tokens_subs},
                       {"cost_usd", number_or_null(s.cost_usd)},
                       {"eta_s", number_or_null(s.eta_s)},
                       {"eta_range_s", number_or_null(s.eta_range_s)},
                       {"prs", json::array{s.prs_merged, s.prs_opened}},
                       {"progress", json::array{s.done_items, s.total_items}}};
    if (s.cost_estimated) {
        event["cost_estimated"] = true;
    }
    emit(std::move(event));
}

json::array JsonEvents::strings(const std::vector<std::string>& items) const {
    json::array list;
    for (const auto& item : items) {
        list.emplace_back(clean(item));
    }
    return list;
}

void JsonEvents::pulse(const Pulse& p) {
    emit({{"t", "pulse"},
          {"done", strings(p.done)},
          {"now", strings(p.now)},
          {"next", strings(p.next)},
          {"eta_s", number_or_null(p.eta_s)},
          {"eta_range_s", number_or_null(p.eta_range_s)},
          {"prs", {{"merged", p.prs_merged}, {"open", p.prs_open}}}});
}

void JsonEvents::judge(bool met, const std::vector<std::string>& gaps, bool waits) {
    boost::json::object event{
        {"t", "judge"}, {"verdict", met ? "met" : "not_met"}, {"gaps", strings(gaps)}};
    if (waits) {
        event["wait"] = true;
    }
    emit(std::move(event));
}

void JsonEvents::park(const provider::Park& park) {
    boost::json::object event{
        {"t", "park"},
        {"until", std::format("{:%FT%TZ}", std::chrono::floor<std::chrono::seconds>(park.until))},
        {"model", clean(park.model)}};
    if (!park.stand_in.empty()) {
        event["stand_in"] = clean(park.stand_in);
    }
    if (!park.accounts.empty()) {
        event["accounts"] = clean(park.accounts);
    }
    emit(std::move(event));
}

void JsonEvents::wait(std::string_view provider,
                      std::chrono::system_clock::time_point since,
                      std::string_view why) {
    emit({{"t", "wait"},
          {"provider", clean(provider)},
          {"since", std::format("{:%FT%TZ}", std::chrono::floor<std::chrono::seconds>(since))},
          {"why", clean(why)}});
}

void JsonEvents::wait_over(std::string_view provider, bool answered) {
    emit({{"t", "wait_over"}, {"provider", clean(provider)}, {"answered", answered}});
}

void JsonEvents::queue(std::string_view agent,
                       std::string_view command,
                       const tools::HeavyWait& wait) {
    json::object event{{"t", "queue"},
                       {"agent", clean(agent)},
                       {"command", clean(command)},
                       {"ahead", wait.ahead}};
    if (!wait.holder.empty()) {
        event["holder"] = clean(wait.holder);
        event["repo"] = clean(wait.repo);
    }
    emit(std::move(event));
}

void JsonEvents::queue_over(std::string_view agent, std::string_view command) {
    emit({{"t", "queue_over"}, {"agent", clean(agent)}, {"command", clean(command)}});
}

void JsonEvents::restart(std::string_view agent) {
    emit({{"t", "restart"}, {"agent", clean(agent)}});
}

void JsonEvents::compact(std::string_view agent, std::int64_t before, std::int64_t after) {
    emit({{"t", "compact"}, {"agent", clean(agent)}, {"before", before}, {"after", after}});
}

void JsonEvents::notice(std::string_view text) {
    emit({{"t", "notice"}, {"text", clean(text)}});
}

json::array JsonEvents::questions_of(const std::vector<Question>& questions) const {
    json::array list;
    for (const auto& q : questions) {
        json::object entry{{"q", clean(q.q)}, {"options", strings(q.options)}};
        if (!q.why.empty()) {
            entry["why"] = clean(q.why);
        }
        list.emplace_back(std::move(entry));
    }
    return list;
}

void JsonEvents::ask(const std::vector<Question>& questions, std::string_view continue_with) {
    emit(
        {{"t", "ask"}, {"questions", questions_of(questions)}, {"continue", clean(continue_with)}});
}

json::array JsonEvents::prs_of(const std::vector<ui::PrOutcome>& prs) const {
    json::array list;
    for (const auto& pr : prs) {
        json::object one{{"number", pr.number}, {"state", pr.state}};
        for (const auto& [name, value] :
             {std::pair{"title", &pr.title}, {"repo", &pr.repo}, {"url", &pr.url}}) {
            if (!value->empty()) {
                one[name] = clean(*value);
            }
        }
        list.push_back(std::move(one));
    }
    return list;
}

json::object JsonEvents::measured_of(const ui::Report& report) const {
    json::object run{{"elapsed_s", report.elapsed.count()},
                     {"tokens", report.tokens},
                     {"tokens_subs", report.tokens_subs},
                     {"cost_usd", number_or_null(report.cost.usd)},
                     {"verified", strings(report.verified)},
                     {"failed", strings(report.failed)},
                     {"unknown", strings(report.unknown)},
                     {"prs", prs_of(report.prs)}};
    if (report.cost.estimated) {
        run["cost_estimated"] = true;
    }
    if (!report.timings.empty()) {
        run["timings"] = strings(report.timings);
    }
    return run;
}

void JsonEvents::done(int exit,
                      std::string_view report,
                      std::string_view continue_with,
                      const ui::Report* measured) {
    json::object event{{"t", "done"}, {"exit", exit}, {"report", clean(report)}};
    if (!continue_with.empty()) {
        event["continue"] = clean(continue_with);
    }
    if (measured != nullptr) {
        event["measured"] = measured_of(*measured);
    }
    emit(std::move(event));
}

} // namespace lol::app
