#include "lol/agent/staff.hpp"

#include <boost/json.hpp>

#include <algorithm>
#include <format>

namespace lol::agent {

namespace {

boost::json::object set_models_schema() {
    auto ref = boost::json::object{{"type", "string"}};
    return boost::json::object{
        {"type", "object"},
        {"properties",
         boost::json::object{
             {"roles",
              boost::json::object{
                  {"type", "object"},
                  {"properties",
                   boost::json::object{
                       {"main", ref},
                       {"worker", boost::json::object{{"type", "array"}, {"items", ref}}},
                       {"explore", ref},
                       {"judge", ref},
                       {"compact", ref},
                   }},
              }},
             {"scope",
              boost::json::object{{"type", "string"},
                                  {"enum", boost::json::array{"command", "session", "persist"}}}},
             {"only", ref},
         }},
    };
}

std::string short_name(std::string_view id) {
    auto slash = id.rfind('/');
    return std::string(slash == std::string_view::npos ? id : id.substr(slash + 1));
}

} // namespace

std::string Staff::line() const {
    std::vector<std::string> names{short_name(main)};
    for (const auto& w : worker) {
        auto n = short_name(w);
        if (std::ranges::find(names, n) == names.end()) {
            names.push_back(n);
        }
    }
    std::string out;
    for (const auto& n : names) {
        out += out.empty() ? n : " + " + n;
    }
    return out;
}

Staff auto_staff(const CatalogModel& main, std::span<const CatalogModel> catalog) {
    Staff s{main.id, {main.id}, main.id, main.id, main.id};
    const CatalogModel* cheap = nullptr;
    const CatalogModel* judge = nullptr;
    for (const auto& m : catalog) {
        if (m.profile != main.profile || !m.tool_calling) {
            continue;
        }
        if (m.context >= 128'000 && m.price_in &&
            (cheap == nullptr || !cheap->price_in || *m.price_in < *cheap->price_in)) {
            cheap = &m;
        }
        if (m.family != main.family &&
            (judge == nullptr || m.price_in.value_or(0) > judge->price_in.value_or(0))) {
            judge = &m;
        }
    }
    if (cheap != nullptr) {
        s.explore = cheap->id;
        s.compact = cheap->id;
    }
    if (judge != nullptr) {
        s.judge = judge->id;
    }
    return s;
}

StaffBoard::StaffBoard(Staff base, const ModelResolver& resolver, Persist persist)
    : resolver_(resolver), persist_(std::move(persist)), base_(std::move(base)) {
}

Staff StaffBoard::current() const {
    std::scoped_lock lock(mu_);
    return command_.value_or(base_);
}

std::vector<std::string> StaffBoard::models_for(std::string_view role) {
    std::scoped_lock lock(mu_);
    const auto& s = command_ ? *command_ : base_;
    if (role == "main") {
        return {s.main};
    }
    if (role == "explore") {
        return {s.explore};
    }
    if (role == "judge" || role == "review") {
        return {s.judge};
    }
    if (role == "compact") {
        return {s.compact};
    }
    // worker and custom roles: rotate, then fall back through the rest of the list.
    if (s.worker.empty()) {
        return {s.main};
    }
    auto first = next_worker_++ % s.worker.size();
    std::vector<std::string> out;
    for (std::size_t i = 0; i < s.worker.size(); ++i) {
        out.push_back(s.worker[(first + i) % s.worker.size()]);
    }
    return out;
}

void StaffBoard::end_command() {
    std::scoped_lock lock(mu_);
    command_.reset();
}

std::expected<std::string, std::string> StaffBoard::apply(const boost::json::object& args) {
    auto scope = std::string("command");
    if (const auto* s = args.if_contains("scope"); s != nullptr && s->is_string()) {
        scope = std::string(s->get_string());
    }
    if (scope != "command" && scope != "session" && scope != "persist") {
        return std::unexpected("scope must be command, session or persist");
    }
    std::vector<std::string> notes;
    auto resolve = [&](const boost::json::value& v) -> std::expected<std::string, std::string> {
        if (!v.is_string()) {
            return std::unexpected("a model ref must be a string");
        }
        auto ref = std::string_view(v.get_string());
        auto id = resolver_.resolve(ref);
        if (id) {
            notes.push_back(std::format("{} → {}", ref, *id));
        }
        return id;
    };

    // A command-scoped change edits what is in force now; a session or persisted one edits the
    // base, so a temporary command override never leaks into it (or into the saved config).
    Staff staff;
    {
        std::scoped_lock lock(mu_);
        staff = scope == "command" && command_ ? *command_ : base_;
    }
    if (const auto* only = args.if_contains("only"); only != nullptr && !only->is_null()) {
        auto id = resolve(*only);
        if (!id) {
            return std::unexpected(id.error());
        }
        staff = Staff{*id, {*id}, *id, *id, *id};
    }
    if (const auto* roles = args.if_contains("roles"); roles != nullptr && roles->is_object()) {
        for (const auto& [key, val] : roles->get_object()) {
            if (key == "worker") {
                std::vector<std::string> workers;
                const auto* list = val.if_array();
                if (list == nullptr) {
                    return std::unexpected("roles.worker must be a list of model refs");
                }
                for (const auto& w : *list) {
                    auto id = resolve(w);
                    if (!id) {
                        return std::unexpected(id.error());
                    }
                    workers.push_back(*id);
                }
                staff.worker = std::move(workers);
                continue;
            }
            auto id = resolve(val);
            if (!id) {
                return std::unexpected(id.error());
            }
            if (key == "main") {
                staff.main = *id;
            } else if (key == "explore") {
                staff.explore = *id;
            } else if (key == "judge") {
                staff.judge = *id;
            } else if (key == "compact") {
                staff.compact = *id;
            } else {
                return std::unexpected(std::format("unknown role {}; roles: main, worker, explore, "
                                                   "judge, compact",
                                                   std::string_view(key)));
            }
        }
    }
    if (scope == "persist") {
        if (auto saved = persist_(staff); !saved) {
            return std::unexpected("could not persist the staff: " + saved.error());
        }
    }
    {
        std::scoped_lock lock(mu_);
        if (scope == "command") {
            command_ = staff;
        } else {
            base_ = staff;
            command_.reset();
        }
    }
    std::string resolved;
    for (const auto& n : notes) {
        resolved += resolved.empty() ? n : "; " + n;
    }
    std::string workers;
    for (const auto& w : staff.worker) {
        workers += workers.empty() ? w : ", " + w;
    }
    return std::format("staff ({}): main {}, worker {}, explore {}, judge {}, compact {}{}{}",
                       scope,
                       staff.main,
                       workers,
                       staff.explore,
                       staff.judge,
                       staff.compact,
                       resolved.empty() ? "" : ". Resolved: ",
                       resolved);
}

LocalTool StaffBoard::tool() {
    LocalTool t;
    t.def.name = "set_models";
    t.def.description =
        "Change which model does which role, from the user's words. \"using/with X\" sets "
        "worker only; \"just/only X\" sets only; \"X orchestrates\"/\"main X\" sets main. Scope "
        "command (default) ends with this command; session until exit; persist only when the "
        "user says \"from now on\" or \"always\".";
    t.def.schema = set_models_schema();
    t.run = [this](const provider::ToolCall& call, const CallContext& /*ctx*/) {
        auto r = apply(call.args);
        return ready(r ? CallOutcome{provider::ToolResult{call.id, *r}}
                       : CallOutcome{provider::ToolResult{call.id, r.error(), true}});
    };
    return t;
}

} // namespace lol::agent
