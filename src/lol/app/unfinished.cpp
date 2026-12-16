#include "lol/app/unfinished.hpp"

#include <boost/json/parse.hpp>
#include <boost/json/serialize.hpp>
#include <boost/json/value_from.hpp>

#include <format>
#include <utility>

namespace lol::app {

namespace json = boost::json;

namespace {

tools::TodoStatus status_of(std::string_view name) {
    if (name == "in_progress") {
        return tools::TodoStatus::in_progress;
    }
    return name == "done" ? tools::TodoStatus::done : tools::TodoStatus::pending;
}

json::array array_of(const std::vector<std::string>& items) {
    // Parentheses: braces would make an array of the two iterators.
    return json::array(items.begin(), items.end());
}

std::string text_at(const json::object& o, std::string_view key) {
    const auto* v = o.if_contains(key);
    return v != nullptr && v->is_string() ? std::string{v->get_string()} : std::string{};
}

bool flag_at(const json::object& o, std::string_view key) {
    const auto* v = o.if_contains(key);
    return v != nullptr && v->is_bool() && v->get_bool();
}

std::vector<std::string> list_at(const json::object& o, std::string_view key) {
    std::vector<std::string> out;
    if (const auto* v = o.if_contains(key); v != nullptr && v->is_array()) {
        for (const auto& item : v->get_array()) {
            if (item.is_string()) {
                out.emplace_back(item.get_string());
            }
        }
    }
    return out;
}

std::vector<int> numbers_at(const json::object& o, std::string_view key) {
    std::vector<int> out;
    if (const auto* v = o.if_contains(key); v != nullptr && v->is_array()) {
        for (const auto& item : v->get_array()) {
            if (const auto n = item.try_to_number<int>(); n) {
                out.push_back(*n);
            }
        }
    }
    return out;
}

// A run stored by a lol that did not keep it: nobody knows how far its plan got.
PlanProgress plan_at(const json::object& run) {
    const auto* v = run.if_contains("plan");
    if (v == nullptr || !v->is_object()) {
        return {.handed_over = true};
    }
    const auto& plan = v->get_object();
    return {.dir = text_at(plan, "dir"),
            .open_prs = numbers_at(plan, "open_prs"),
            .merged_prs = numbers_at(plan, "merged_prs"),
            .landed = flag_at(plan, "landed"),
            .built = flag_at(plan, "built"),
            .handed_over = flag_at(plan, "handed_over")};
}

} // namespace

std::string_view name_of(tools::TodoStatus status) {
    switch (status) {
    case tools::TodoStatus::in_progress:
        return "in_progress";
    case tools::TodoStatus::done:
        return "done";
    case tools::TodoStatus::pending:
        break;
    }
    return "pending";
}

std::string to_json(const WorkState& state) {
    json::object o;
    if (const auto& run = state.run) {
        o["run"] = json::object{{"goal", run->goal},
                                {"done_when", array_of(run->done_when)},
                                {"gaps", array_of(run->gaps)},
                                {"model", run->model},
                                {"plan",
                                 {{"dir", run->plan.dir},
                                  {"open_prs", json::value_from(run->plan.open_prs)},
                                  {"merged_prs", json::value_from(run->plan.merged_prs)},
                                  {"landed", run->plan.landed},
                                  {"built", run->plan.built},
                                  {"handed_over", run->plan.handed_over}}},
                                {"judged", run->judged},
                                {"paused", run->paused}};
    }
    json::array todo;
    for (const auto& item : state.todo) {
        todo.push_back(json::object{{"text", item.text}, {"status", name_of(item.status)}});
    }
    o["todo"] = std::move(todo);
    return json::serialize(o);
}

WorkState work_state_from(std::string_view text) {
    WorkState state;
    boost::system::error_code ec;
    const auto parsed = json::parse(text, ec);
    const auto* o = ec ? nullptr : parsed.if_object();
    if (o == nullptr) {
        return state;
    }
    if (const auto* v = o->if_contains("run"); v != nullptr && v->is_object()) {
        const auto& run = v->get_object();
        if (auto goal = text_at(run, "goal"); !goal.empty()) {
            state.run = Unfinished{.goal = std::move(goal),
                                   .done_when = list_at(run, "done_when"),
                                   .gaps = list_at(run, "gaps"),
                                   .model = text_at(run, "model"),
                                   .plan = plan_at(run),
                                   .judged = flag_at(run, "judged"),
                                   .paused = flag_at(run, "paused")};
        }
    }
    if (const auto* v = o->if_contains("todo"); v != nullptr && v->is_array()) {
        for (const auto& entry : v->get_array()) {
            if (const auto* item = entry.if_object()) {
                state.todo.push_back(tools::TodoItem{
                    .text = text_at(*item, "text"), .status = status_of(text_at(*item, "status"))});
            }
        }
    }
    return state;
}

std::string after_stop(const Unfinished& run, std::string_view line) {
    return std::format("{} The goal stands; take this into account and continue:\n{}",
                       run.paused ? "Interrupted by the user."
                                  : "The run stopped before it was done.",
                       line);
}

std::string after_resume(const Unfinished& run, std::string_view line) {
    std::string out = std::format(
        "lol was closed before this run was done. The workspace may have moved since: check it "
        "(git status, the PR, status.yml) before you act, then continue until the goal is met.\n"
        "Goal:\n{}\n",
        run.goal);
    const auto add = [&out](std::string_view title, const std::vector<std::string>& items) {
        if (items.empty()) {
            return;
        }
        out += std::format("{}:\n", title);
        for (const auto& item : items) {
            out += std::format("- {}\n", item);
        }
    };
    add("Done-when", run.done_when);
    add("The judge's last gaps", run.gaps);
    if (!line.empty()) {
        out += std::format("The user adds:\n{}\n", line);
    }
    return out;
}

} // namespace lol::app
