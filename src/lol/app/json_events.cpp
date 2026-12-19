#include "lol/app/json_events.hpp"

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

// Bytes of the UTF-8 character `s` starts with; 0 when it starts with none (RFC 3629: no overlong
// form, no surrogate, nothing past U+10FFFF).
std::size_t character_at(std::string_view s) {
    const auto byte = [s](std::size_t i) {
        return i < s.size() ? static_cast<unsigned char>(s[i]) : 0U;
    };
    const auto lead = byte(0);
    if (lead < 0x80U) {
        return 1;
    }
    if (lead < 0xC2U || lead > 0xF4U) {
        return 0;
    }
    const std::size_t length = lead >= 0xF0U ? 4 : lead >= 0xE0U ? 3 : 2;
    const auto low = lead == 0xE0U ? 0xA0U : lead == 0xF0U ? 0x90U : 0x80U;
    const auto high = lead == 0xEDU ? 0x9FU : lead == 0xF4U ? 0x8FU : 0xBFU;
    if (byte(1) < low || byte(1) > high) {
        return 0;
    }
    for (std::size_t i = 2; i < length; ++i) {
        if ((byte(i) & 0xC0U) != 0x80U) {
            return 0;
        }
    }
    return length;
}

// A model or a command can send any bytes, and a line that is not UTF-8 is not JSON: what is no
// character becomes U+FFFD. Everything that is JSON in the line is ASCII, so it stays as it is.
std::string valid_utf8(std::string line) {
    std::size_t good = 0;
    while (good < line.size()) {
        const auto n = character_at(std::string_view{line}.substr(good));
        if (n == 0) {
            break;
        }
        good += n;
    }
    if (good == line.size()) {
        return line;
    }
    std::string out = line.substr(0, good);
    for (std::size_t i = good; i < line.size();) {
        const auto n = character_at(std::string_view{line}.substr(i));
        out += n == 0 ? std::string_view{"\xEF\xBF\xBD"} : std::string_view{line}.substr(i, n);
        i += std::max<std::size_t>(n, 1);
    }
    return out;
}

} // namespace

JsonEvents::JsonEvents(Write write, Scrub scrub)
    : write_(std::move(write)), scrub_(std::move(scrub)) {
}

JsonEvents::Write JsonEvents::to(std::FILE* stream) {
    return [stream](std::string_view line) {
        const bool whole = std::fwrite(line.data(), 1, line.size(), stream) == line.size();
        return std::fflush(stream) == 0 && whole;
    };
}

std::string JsonEvents::clean(std::string_view s) const {
    return valid_utf8(scrub_(s));
}

void JsonEvents::emit(json::object&& event) {
    auto line = valid_utf8(json::serialize(event));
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
    emit({{"t", "usage"},
          {"agent", clean(u.agent)},
          {"model", clean(u.model)},
          {"in", u.in},
          {"out", u.out},
          {"cache_read", u.cache_read},
          {"cost_usd", number_or_null(u.cost_usd)}});
}

void JsonEvents::status(const Status& s) {
    emit({{"t", "status"},
          {"tokens", s.tokens},
          {"tokens_subs", s.tokens_subs},
          {"cost_usd", number_or_null(s.cost_usd)},
          {"eta_s", number_or_null(s.eta_s)},
          {"prs", json::array{s.prs_merged, s.prs_opened}},
          {"progress", json::array{s.done_items, s.total_items}}});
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

void JsonEvents::park(std::chrono::system_clock::time_point until) {
    emit({{"t", "park"},
          {"until", std::format("{:%FT%TZ}", std::chrono::floor<std::chrono::seconds>(until))}});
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

void JsonEvents::restart(std::string_view agent) {
    emit({{"t", "restart"}, {"agent", clean(agent)}});
}

void JsonEvents::compact(std::string_view agent, std::int64_t before, std::int64_t after) {
    emit({{"t", "compact"}, {"agent", clean(agent)}, {"before", before}, {"after", after}});
}

void JsonEvents::notice(std::string_view text) {
    emit({{"t", "notice"}, {"text", clean(text)}});
}

void JsonEvents::ask(const std::vector<Question>& questions, std::string_view continue_with) {
    json::array list;
    for (const auto& q : questions) {
        json::object entry{{"q", clean(q.q)}, {"options", strings(q.options)}};
        if (!q.why.empty()) {
            entry["why"] = clean(q.why);
        }
        list.emplace_back(std::move(entry));
    }
    emit({{"t", "ask"}, {"questions", std::move(list)}, {"continue", clean(continue_with)}});
}

void JsonEvents::done(int exit, std::string_view report) {
    emit({{"t", "done"}, {"exit", exit}, {"report", clean(report)}});
}

} // namespace lol::app
