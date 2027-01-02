#include "lol/app/unfinished.hpp"

#include "lol/agent/history.hpp"
#include "lol/agent/judge.hpp"
#include "lol/app/redact.hpp"
#include "lol/simd/utf8.hpp"
#include "lol/tools/todo_list.hpp"

#include <boost/json/parse.hpp>
#include <boost/json/serialize.hpp>
#include <boost/json/value_from.hpp>

#include <algorithm>
#include <array>
#include <chrono>
#include <cstdint>
#include <format>
#include <iterator>
#include <utility>
#include <variant>

namespace lol::app {

namespace json = boost::json;

namespace {

tools::TodoStatus status_of(std::string_view name) {
    if (name == "in_progress") {
        return tools::TodoStatus::in_progress;
    }
    if (name == "dropped") {
        return tools::TodoStatus::dropped;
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

// A path is bytes, JSON is UTF-8: what is not printable ASCII goes as %XX, and so does '%'.
std::string escaped(std::string_view path) {
    std::string out;
    for (const char c : path) {
        const auto byte = static_cast<unsigned char>(c);
        if (byte < 0x20 || byte >= 0x7f || c == '%') {
            out += std::format("%{:02x}", byte);
        } else {
            out += c;
        }
    }
    return out;
}

std::string unescaped(std::string_view text) {
    const auto digit = [text](std::size_t at) {
        return at < text.size() ? std::string_view("0123456789abcdef").find(text[at]) : text.npos;
    };
    std::string out;
    for (std::size_t i = 0; i < text.size(); ++i) {
        const auto high = text[i] == '%' ? digit(i + 1) : text.npos;
        const auto low = high == text.npos ? text.npos : digit(i + 2);
        if (low == text.npos) {
            out += text[i];
        } else {
            out += static_cast<char>(high * 16 + low);
            i += 2;
        }
    }
    return out;
}

json::object json_of(const guards::UserWork& work) {
    json::array files;
    for (const auto& file : work.files) {
        json::object o{{"path", escaped(file.path)}};
        if (file.hash) {
            o["hash"] = *file.hash;
        }
        if (file.untracked) {
            o["untracked"] = true;
        }
        files.push_back(std::move(o));
    }
    return {{"root", escaped(work.root.string())},
            {"as_of", work.as_of},
            {"files", std::move(files)},
            {"incomplete", work.incomplete}};
}

std::optional<guards::UserWork> user_work_at(const json::object& in) {
    const auto* v = in.if_contains("user_work");
    const auto* o = v != nullptr ? v->if_object() : nullptr;
    const auto* listed = o != nullptr ? o->if_contains("files") : nullptr;
    const auto* files = listed != nullptr ? listed->if_array() : nullptr;
    if (files == nullptr) {
        return std::nullopt;
    }
    guards::UserWork work{.root = unescaped(text_at(*o, "root")),
                          .files = {},
                          .incomplete = text_at(*o, "incomplete")};
    if (const auto* at = o->if_contains("as_of"); at != nullptr && at->is_int64()) {
        work.as_of = at->get_int64();
    }
    for (const auto& entry : *files) {
        const auto* file = entry.if_object();
        if (file == nullptr) {
            return std::nullopt;
        }
        guards::UserFile out{.path = unescaped(text_at(*file, "path")),
                             .hash = {},
                             .untracked = flag_at(*file, "untracked")};
        if (const auto* hash = file->if_contains("hash"); hash != nullptr && hash->is_number()) {
            // The parser reads what fits an int64 as one.
            out.hash = hash->is_uint64() ? hash->get_uint64()
                                         : static_cast<std::uint64_t>(hash->as_int64());
        }
        work.files.push_back(std::move(out));
    }
    return work;
}

json::object json_of(const SoFar& so_far) {
    json::array files;
    for (const auto& f : so_far.files) {
        files.push_back(
            json::object{{"path", escaped(f.path)}, {"added", f.added}, {"removed", f.removed}});
    }
    json::array checks;
    for (const auto& c : so_far.checks) {
        json::object check{{"command", c.command}, {"exit", c.exit}};
        if (!c.hidden_by.empty()) {
            check["hidden_by"] = c.hidden_by;
        }
        checks.push_back(std::move(check));
    }
    json::array prs;
    for (const auto& pr : so_far.other_prs) {
        prs.push_back(json::object{
            {"repo", pr.repo}, {"number", pr.number}, {"state", pr.state}, {"url", pr.url}});
    }
    json::object o{{"files", std::move(files)},
                   {"checks", std::move(checks)},
                   {"other_prs", std::move(prs)},
                   {"unknown", array_of(so_far.unknown)},
                   {"worked_ms", so_far.worked.count()},
                   {"subs_before", so_far.subs_before},
                   {"estimated", so_far.estimated},
                   {"older", so_far.older},
                   {"killed", so_far.killed}};
    if (so_far.data) {
        json::array data;
        for (const auto& f : so_far.data->files) {
            data.push_back(json::object{{"path", escaped(f.path)},
                                        {"size", static_cast<std::int64_t>(f.size)},
                                        {"inode", static_cast<std::int64_t>(f.inode)},
                                        {"written", f.written}});
        }
        json::array copies;
        for (const auto& c : so_far.copies) {
            copies.push_back(json::object{{"path", escaped(c.path)},
                                          {"copy", escaped(c.copy.string())},
                                          {"why_not", c.why_not}});
        }
        o["data"] = json::object{{"files", std::move(data)},
                                 {"whole", so_far.data->whole},
                                 {"copies", std::move(copies)}};
    }
    if (so_far.usage_after) {
        o["usage_after"] = *so_far.usage_after;
    }
    return o;
}

std::optional<std::int64_t> number_at(const json::object& o, std::string_view key) {
    const auto* v = o.if_contains(key);
    return v != nullptr && v->is_int64() ? std::optional{v->get_int64()} : std::nullopt;
}

SoFar so_far_at(const json::object& run) {
    const auto* v = run.if_contains("so_far");
    const auto* o = v != nullptr ? v->if_object() : nullptr;
    if (o == nullptr) {
        return {.older = true};
    }
    SoFar out{.unknown = list_at(*o, "unknown"),
              .worked = std::chrono::milliseconds{number_at(*o, "worked_ms").value_or(0)},
              .usage_after = number_at(*o, "usage_after"),
              .subs_before = number_at(*o, "subs_before").value_or(0),
              .estimated = flag_at(*o, "estimated"),
              .older = flag_at(*o, "older"),
              .killed = flag_at(*o, "killed")};
    const auto each_in = [](const json::object& in, std::string_view key, const auto& take) {
        if (const auto* list = in.if_contains(key); list != nullptr && list->is_array()) {
            for (const auto& entry : list->get_array()) {
                if (const auto* item = entry.if_object()) {
                    take(*item);
                }
            }
        }
    };
    const auto each = [&](std::string_view key, const auto& take) { each_in(*o, key, take); };
    const auto small = [](const json::object& item, std::string_view key) {
        return static_cast<int>(number_at(item, key).value_or(0));
    };
    each("files", [&](const json::object& f) {
        out.files.push_back({.path = unescaped(text_at(f, "path")),
                             .added = small(f, "added"),
                             .removed = small(f, "removed")});
    });
    each("checks", [&](const json::object& c) {
        out.checks.push_back({.command = text_at(c, "command"),
                              .exit = small(c, "exit"),
                              .hidden_by = text_at(c, "hidden_by")});
    });
    each("other_prs", [&](const json::object& pr) {
        out.other_prs.push_back({.repo = text_at(pr, "repo"),
                                 .number = small(pr, "number"),
                                 .state = text_at(pr, "state"),
                                 .url = text_at(pr, "url")});
    });
    if (const auto* data = o->if_contains("data"); data != nullptr && data->is_object()) {
        out.data = DataFiles{.whole = flag_at(data->get_object(), "whole")};
        each_in(data->get_object(), "files", [&out](const json::object& f) {
            const auto count = [&f](std::string_view key) {
                return static_cast<std::uint64_t>(number_at(f, key).value_or(0));
            };
            out.data->files.push_back({.path = unescaped(text_at(f, "path")),
                                       .size = count("size"),
                                       .inode = count("inode"),
                                       .written = number_at(f, "written").value_or(0)});
        });
        each_in(data->get_object(), "copies", [&out](const json::object& c) {
            out.copies.push_back({.path = unescaped(text_at(c, "path")),
                                  .copy = unescaped(text_at(c, "copy")),
                                  .why_not = text_at(c, "why_not")});
        });
    }
    return out;
}

} // namespace

std::string to_json(const WorkState& state) {
    json::object o;
    if (const auto& run = state.run) {
        json::array decided;
        for (const auto& d : run->decided) {
            decided.push_back(json::object{
                {"question", d.question}, {"answer", d.answer}, {"by_user", d.by_user}});
        }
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
                                {"paused", run->paused},
                                {"start_commit", run->start_commit},
                                {"started_at", run->started_at},
                                {"stop_commit", run->stop_commit},
                                {"decided", std::move(decided)},
                                {"so_far", json_of(run->so_far)}};
        if (run->user_work) {
            o["run"].as_object()["user_work"] = json_of(*run->user_work);
        }
        if (!run->prs.empty()) { // a run without PRs reads as it always did
            o["run"].as_object()["prs"] = agent::to_json(run->prs);
        }
        if (run->begun) { // so does one still in its start phase
            o["run"].as_object()["begun"] = true;
        }
        if (run->asked) {
            o["run"].as_object()["asked"] = true;
        }
        if (!run->report.empty()) {
            o["run"].as_object()["report"] = run->report;
        }
        if (run->as_message) {
            o["run"].as_object()["as_message"] = true;
        }
    } else if (state.user_work) {
        o["user_work"] = json_of(*state.user_work);
    }
    if (!state.message.empty()) {
        o["message"] = state.message;
    }
    json::array todo;
    for (const auto& item : state.todo) {
        json::object entry{{"text", item.text}, {"status", tools::name_of(item.status)}};
        // Only what is set: a record of a flat list reads as it always did.
        if (!item.pr.empty()) {
            entry["pr"] = item.pr;
        }
        if (!item.why.empty()) {
            entry["why"] = item.why;
        }
        if (!item.needs.empty()) {
            entry["needs"] = array_of(item.needs);
        }
        if (item.left_out) {
            entry["left_out"] = true;
        }
        todo.push_back(std::move(entry));
    }
    o["todo"] = std::move(todo);
    if (!state.under_way.empty()) {
        o["under_way"] = array_of(state.under_way);
    }
    if (!state.sent.model.empty()) {
        o["sent"] = to_json(state.sent);
    }
    if (state.estimated) {
        o["estimated"] = true;
    }
    if (state.last != LastReport{}) {
        o["last"] =
            json::object{{"report", state.last.report}, {"rows", array_of(state.last.rows)}};
    }
    if (!state.plan.empty()) {
        o["plan"] = state.plan;
    }
    if (const auto& [prs, told] = state.reviews; !prs.empty()) {
        json::object shown;
        for (const auto& [what, updated] : told) {
            shown[what] = updated;
        }
        o["reviews"] = json::object{{"prs", array_of(prs)}, {"told", std::move(shown)}};
    }
    // One bad byte (a pasted line, a file's name) and nothing of it would be read back.
    return simd::valid_utf8(json::serialize(o));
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
                                   .report = text_at(run, "report"),
                                   .model = text_at(run, "model"),
                                   .plan = plan_at(run),
                                   .judged = flag_at(run, "judged"),
                                   .as_message = flag_at(run, "as_message"),
                                   .paused = flag_at(run, "paused"),
                                   .user_work = user_work_at(run),
                                   .start_commit = text_at(run, "start_commit"),
                                   .stop_commit = text_at(run, "stop_commit")};
            if (const auto* prs = run.if_contains("prs"); prs != nullptr) {
                state.run->prs = agent::pr_entries_from(*prs);
            }
            if (const auto* at = run.if_contains("started_at"); at != nullptr && at->is_int64()) {
                state.run->started_at = at->get_int64();
            }
            state.run->begun = flag_at(run, "begun");
            state.run->asked = flag_at(run, "asked");
            state.run->so_far = so_far_at(run);
            if (const auto* list = run.if_contains("decided");
                list != nullptr && list->is_array()) {
                for (const auto& entry : list->get_array()) {
                    if (const auto* d = entry.if_object()) {
                        state.run->decided.push_back({.question = text_at(*d, "question"),
                                                      .answer = text_at(*d, "answer"),
                                                      .by_user = flag_at(*d, "by_user")});
                    }
                }
            }
        }
    }
    state.message = text_at(*o, "message");
    state.user_work = user_work_at(*o);
    state.estimated = flag_at(*o, "estimated");
    if (const auto* v = o->if_contains("last"); v != nullptr && v->is_object()) {
        state.last = {.report = text_at(v->get_object(), "report"),
                      .rows = list_at(v->get_object(), "rows")};
    }
    state.plan = text_at(*o, "plan");
    if (const auto* v = o->if_contains("reviews"); v != nullptr && v->is_object()) {
        const auto& reviews = v->get_object();
        state.reviews.prs = list_at(reviews, "prs");
        if (const auto* told = reviews.if_contains("told"); told != nullptr && told->is_object()) {
            for (const auto& [what, updated] : told->get_object()) {
                state.reviews.told.emplace_back(what, text_at(told->get_object(), what));
            }
        }
    }
    if (const auto* v = o->if_contains("todo"); v != nullptr && v->is_array()) {
        for (const auto& entry : v->get_array()) {
            if (const auto* item = entry.if_object()) {
                state.todo.push_back(tools::TodoItem{.text = text_at(*item, "text"),
                                                     .status = status_of(text_at(*item, "status")),
                                                     .pr = text_at(*item, "pr"),
                                                     .why = text_at(*item, "why"),
                                                     .needs = list_at(*item, "needs"),
                                                     .left_out = flag_at(*item, "left_out")});
            }
        }
    }
    state.under_way = list_at(*o, "under_way");
    if (const auto* v = o->if_contains("sent"); v != nullptr) {
        state.sent = sent_from(*v);
    }
    return state;
}

namespace {

bool awaits_judge(const Unfinished& run) {
    return std::ranges::contains(run.gaps, agent::kNoJudge);
}

} // namespace

std::string call_line(const provider::ToolCall& call, const config::Scrubber& scrubber) {
    constexpr auto kChangeNothing = std::to_array<std::string_view>(
        {"read", "grep", "glob", "web", "skill", "todo", "done_when", "ask"});
    constexpr std::size_t kMost = 600; // bytes
    if (std::ranges::contains(kChangeNothing, call.name)) {
        return {};
    }
    // Scrubbed before it is JSON, where a tab or a line break in a key is two other characters, and
    // before the cut, as half a key is no longer one the scrubber knows.
    provider::Message of_call;
    of_call.parts.emplace_back(call);
    const auto safe = scrub_message(std::move(of_call), scrubber);
    const auto& shown = std::get<provider::ToolCall>(safe.parts.front());
    return agent::opening(std::format("{} {}", shown.name, json::serialize(shown.args)), kMost);
}

namespace {

// Of calls that a resume cannot know the end of; empty for none.
std::string cut_calls(std::span<const std::string> under_way) {
    if (under_way.empty()) {
        return {};
    }
    std::string out = "These calls were under way and their results are lost. Each may have run, "
                      "whole or in part: look at what it was to change before you send it again.\n";
    for (const auto& call : under_way) {
        out += std::format("- {}\n", call);
    }
    return out;
}

} // namespace

std::string cut_off_note(CutOff by, std::span<const std::string> under_way) {
    constexpr std::string_view kGoOn = "Go on with it only if the user's next message says so.";
    switch (by) {
    case CutOff::esc:
        return std::format("<lol-reminder>The user stopped you here (Esc). {}</lol-reminder>",
                           kGoOn);
    case CutOff::closed:
        return std::format(
            "<lol-reminder>lol was closed here, before you were done: what your last step did may "
            "be missing above, and its background commands and subagents ended with it.{}{} "
            "{}</lol-reminder>",
            under_way.empty() ? "" : "\n",
            cut_calls(under_way),
            kGoOn);
    case CutOff::failed:
        break;
    }
    return std::format("<lol-reminder>This was cut off here, before you were done. {}"
                       "</lol-reminder>",
                       kGoOn);
}

std::string after_stop(const Unfinished& run, std::string_view line) {
    if (run.asked) {
        return std::format("The user answers the questions you stopped to ask. The goal stands:\n"
                           "{}\nTheir answers:\n{}",
                           run.goal,
                           line);
    }
    return std::format("{} The goal stands; take this into account and continue:\n{}",
                       run.paused          ? "Interrupted by the user."
                       : awaits_judge(run) ? agent::kNoJudge
                                           : "The run stopped before it was done.",
                       line);
}

std::string after_resume(const Unfinished& run, std::string_view line, std::string_view rules) {
    std::string out{rules};
    out += rules.empty() ? "" : "\n\n";
    out += std::format(
        "lol was closed before this run was done. The workspace may have moved since: check it "
        "(git status, the PR, status.yml) before you act, then continue until the goal is met. "
        "Its background commands and subagents ended with it; their files, branches and "
        "worktrees are still there (`git worktree list`, `gh pr list`). Start again what is still "
        "needed.\n"
        "{}Goal:\n{}\n",
        cut_calls(run.under_way),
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
    if (awaits_judge(run)) { // the CommandLog went with the lol that kept it
        out += "What you ran before lol was closed counts for no judge now: run the checks again, "
               "then give the whole report.\n";
    }
    std::vector<std::string> decided;
    std::ranges::transform(run.decided, std::back_inserter(decided), agent::decision_line);
    add("Decided at its start", decided);
    if (!line.empty()) {
        out += std::format("{}:\n{}\n",
                           run.asked ? "The user answers the questions you stopped to ask"
                                     : "The user adds",
                           line);
    }
    return out;
}

} // namespace lol::app
