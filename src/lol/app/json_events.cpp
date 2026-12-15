#include "lol/app/json_events.hpp"

#include <boost/json/array.hpp>
#include <boost/json/object.hpp>
#include <boost/json/serialize.hpp>
#include <boost/json/value.hpp>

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

// Scrubs every string inside a JSON value, object keys included (tool args can carry a pasted
// key anywhere, e.g. {"sk-…": true}). Two keys that scrub to the same text both survive: the
// later one gets a `#2`, `#3`, … suffix, so no value is dropped.
json::value scrubbed(const json::value& v, const JsonEvents::Scrub& scrub) {
    switch (v.kind()) {
    case json::kind::string:
        return json::value(scrub(v.get_string()));
    case json::kind::array: {
        json::array out;
        out.reserve(v.get_array().size());
        for (const auto& item : v.get_array()) {
            out.push_back(scrubbed(item, scrub));
        }
        return out;
    }
    case json::kind::object: {
        json::object out;
        for (const auto& [k, item] : v.get_object()) {
            const std::string base = scrub(k);
            std::string key = base;
            for (int n = 2; out.contains(key); ++n) {
                key = std::format("{}#{}", base, n);
            }
            out[key] = scrubbed(item, scrub);
        }
        return out;
    }
    case json::kind::null:
    case json::kind::bool_:
    case json::kind::int64:
    case json::kind::uint64:
    case json::kind::double_:
        return v;
    }
    return v;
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
    return scrub_(s);
}

void JsonEvents::emit(json::object&& event) {
    auto line = json::serialize(event);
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
            {"judge", clean(staff.judge)}}}});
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
          {"args", scrubbed(args, scrub_)}});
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
          {"prs", json::array{s.prs_merged, s.prs_planned}},
          {"progress", json::array{s.done_items, s.total_items}}});
}

void JsonEvents::judge(bool met, const std::vector<std::string>& gaps) {
    json::array list;
    for (const auto& g : gaps) {
        list.emplace_back(clean(g));
    }
    emit({{"t", "judge"}, {"verdict", met ? "met" : "not_met"}, {"gaps", std::move(list)}});
}

void JsonEvents::done(int exit, std::string_view report) {
    emit({{"t", "done"}, {"exit", exit}, {"report", clean(report)}});
}

} // namespace lol::app
